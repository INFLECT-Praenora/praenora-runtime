"""MemoryStores: praenora.array-store@0 in memory, for the test kit (praenora.sdk.testing).

The classes of _array_store.py run as they are on _MemoryNative, which stands for the functions of
the core's native module. It checks requests, names, regions and the states of a writer by the
rules of array-store-service.md, with the same codes, pointers and reasons, so that a module's
mistake shows in its tests. tests/python_sdk/test_array_store.py runs the checks of the providers
on it. numpy is imported when an array is created or read.
"""

import contextlib
import hashlib
import itertools
import json
import math
import os
import re
import threading
from types import SimpleNamespace

from . import Error, Status, _href, _runtime
from ._array_store import ARRAY_STORE, DTYPES, ArrayStore, _name_error

_MAX_DOCUMENT_SIZE = 16 << 20
_MAX_DEPTH = 128
_MAX_METADATA_SIZE = 16 << 20
_MAX_RANK = 32
_MAX_EXTENT = (1 << 63) - 1
_MAX_ARRAY_SIZE = 1 << 60
_MAX_CHUNK_SIZE = 128 << 20
_DEFAULT_CHUNK_SIZE = 8 << 20
_DEFAULT_BUFFER_SIZE = 8 << 30
_MAX_CHUNKS = 1 << 20
_COMPRESSIONS = {"gzip": 9, "none": None, "zstd": 22}  # each with its highest level

_SHA256 = re.compile("[0-9a-f]{64}")


class MemoryStores:
    """The array stores of a run, in memory, for the tests of modules that use
    praenora.array-store@0:

        stores = testing.MemoryStores()
        with stores.session().create("fields.zarr") as store:  # as a step before the module's
            store.write("concentration", field, ("time", "cell"))
            fields = store.commit()

        host = testing.FakeHost(services={"praenora.array-store@0": stores})
        driver = testing.ModuleDriver(Anomaly, step="analysis", host=host)
        driver.create()
        driver.initialize()
        output = driver.invoke({"fields": {"store": fields}})["outputs"]["summary"]["data"]

        with stores.session().open(output["store"]) as store:  # as a step after it
            anomaly = store.read("anomaly")

    One object holds the stores of all steps, as the work root of a run does; nothing is written
    to files. The module gets the ArrayStore, sessions, readers and writers of praenora.sdk, and
    its requests are checked as a provider checks them. What differs from a run:

    - open_path() finds the stores that the test names in paths, a dict from the path as the
      module gives it to the store's reference.
    - A digest changes with what the store holds, but is not the one that a provider computes from
      the store's files. Do not write it in a test as a constant.
    - The calls do not poll for cancellation (FakeHost's cancel_after). In a run each of them may
      raise Cancelled.
    - Every data type, compression and shards are taken; a provider may offer less (describe()).
    - The limit on the metadata of a store counts the requests for its arrays, which are a little
      smaller than its files.

    numpy is needed, as by every module that reads arrays."""

    def __init__(self):
        self.paths = {}
        self._published = {}  # by href
        self._lock = threading.Lock()

    @property
    def hrefs(self):
        """The hrefs of the stores that were published, "<step>/<name>", sorted."""
        with self._lock:
            return sorted(self._published)

    def session(self, step="inputs"):
        """An ArraySession of the step `step`, for the test itself: to publish the stores that the
        module reads, and to read those that it published."""
        root = os.path.abspath(os.sep)
        work_root = os.path.join(root, "work")
        directories = {"base": root, "work": os.path.join(work_root, step),
                       "work_root": work_root}
        return self._service().session(SimpleNamespace(document={"directories": directories}))

    def _service(self):
        return ArrayStore(_MemoryNative(self), None)

    def _find(self, href):
        with self._lock:
            return self._published.get(href)

    def _publish(self, href, store):
        """Whether the store was published: not when the href is taken."""
        with self._lock:
            return self._published.setdefault(href, store) is store


# What the stores are made of ----------------------------------------------------------------


class _Array:
    """An array of a store: its entry in the info and the chunks that were written to, by their
    index, each a numpy.ndarray. As in the files, what was never written takes no memory."""

    def __init__(self, entry, compression, fill_value, element):
        self.entry = entry
        self.compression = compression
        self.fill_value = fill_value  # as JSON
        self.element = element  # the same, a numpy scalar
        self.chunks = {}

    def read(self, origin, shape):
        elements = _new_buffer(shape, self.element.dtype)
        elements[...] = self.element
        for index, inside, outside in _pieces(origin, shape, self.entry["chunks"]):
            if index in self.chunks:
                elements[outside] = self.chunks[index][inside]
        return elements

    def write(self, origin, values):
        import numpy

        for index, inside, outside in _pieces(origin, values.shape, self.entry["chunks"]):
            if index not in self.chunks:
                self.chunks[index] = numpy.full(self.entry["chunks"], self.element,
                                                self.element.dtype)
            self.chunks[index][inside] = values[outside]

    def digest(self, sha256):
        """Adds the elements: a chunk that holds the fill value alone counts as never written."""
        for index in sorted(self.chunks):
            chunk = self.chunks[index]
            if chunk.tobytes() != self.element.tobytes() * chunk.size:
                sha256.update(_written(index))
                sha256.update(chunk)


class _Store:
    """What a published store holds."""

    def __init__(self, attributes):
        self.attributes = attributes
        self.arrays = {}

    def info(self):
        return {"arrays": {name: array.entry for name, array in self.arrays.items()},
                "attributes": self.attributes}

    def digest(self):
        sha256 = hashlib.sha256()
        for name in sorted(self.arrays):
            array = self.arrays[name]
            sha256.update(_written([name, array.compression, array.fill_value]))
            array.digest(sha256)
        sha256.update(_written(self.info()))
        return sha256.hexdigest()


class _Session:
    kind = "session"

    def __init__(self, prefix, max_buffer_bytes):
        self.prefix = prefix
        self.max_buffer_bytes = max_buffer_bytes
        self.closed = False


class _Reader:
    kind = "reader"

    def __init__(self, name, store, max_buffer_bytes):
        self.name = name
        self.store = store
        self.max_buffer_bytes = max_buffer_bytes
        self.closed = False


class _Writer:
    kind = "writer"

    def __init__(self, name, href, digest, attributes):
        self.name = name
        self.href = href
        self.digest = digest
        self.store = _Store(attributes)
        self.metadata_size = 0
        self.state = "open"
        self.lock = threading.Lock()
        self.closed = False

    @contextlib.contextmanager
    def turn(self):
        """The turn of a call, which leaves the writer spoiled when it raises."""
        with self.lock:
            if self.state != "open":
                raise _failure(Status.INVALID_STATE,
                               "an earlier call on the writer failed, so its store cannot be used"
                               if self.state == "spoiled" else
                               "the store was committed, so it does not change any more",
                               reason=self.state)
            self.state = "spoiled"
            yield
            if self.state == "spoiled":
                self.state = "open"

    def count_metadata(self, size):
        self.metadata_size += size
        if self.metadata_size > _MAX_METADATA_SIZE:
            raise _exhausted("metadata", self.metadata_size, _MAX_METADATA_SIZE,
                             "the store's metadata files would hold more than 16 MiB")


# Errors and documents -----------------------------------------------------------------------


def _failure(code, message, **details):
    return Error(code, "%s: %s" % (ARRAY_STORE, message), {"service": ARRAY_STORE, **details})


def _invalid(pointer, message):
    return _failure(Status.INVALID_ARGUMENT, message, pointer=pointer)


def _exhausted(limit, size, maximum, message):
    details = {"limit": limit, "maximum": maximum}
    if size <= _MAX_EXTENT:  # what a provider counts to
        details["size"] = size
    return _failure(Status.RESOURCE_EXHAUSTED, message, **details)


@contextlib.contextmanager
def _about(**names):
    """Adds the names of the store and the array, where it has one, to the details of a failure."""
    names = {name: value for name, value in names.items() if value}
    try:
        yield
    except MemoryError:
        raise _failure(Status.RESOURCE_EXHAUSTED, "out of memory", **names) from None
    except Error as error:
        error.details.update(names)
        raise


def _written(value):
    return json.dumps(value, sort_keys=True).encode("ascii")


def _members(pairs):
    members = dict(pairs)
    if len(members) != len(pairs):
        raise ValueError("a member is given twice")
    return members


def _json_integer(text):
    """An integer of JSON, which is a floating-point number where 64 bits do not hold it."""
    value = int(text)
    return value if -(1 << 63) <= value < 1 << 64 else float(value)


def _document(data, known, root=""):
    """The JSON object `data` (bytes; empty for one without members) with no member but the known
    ones."""
    if len(data) > _MAX_DOCUMENT_SIZE:
        raise _exhausted("document", len(data), _MAX_DOCUMENT_SIZE,
                         "the document is larger than 16 MiB")
    try:
        document = json.loads(data.decode("utf-8") or "{}", object_pairs_hook=_members,
                              parse_int=_json_integer, parse_constant=_runtime._refuse_constant)
        containers = [[document]]
        for _ in range(1 + _MAX_DEPTH):
            containers = [value for container in containers for value in
                          (container.values() if isinstance(container, dict) else container)
                          if isinstance(value, (dict, list))]
        if containers:
            raise ValueError("it is nested more than %d deep" % _MAX_DEPTH)
    except (ValueError, OverflowError, RecursionError) as error:
        raise _invalid(root, "the document is refused: %s" % error) from error
    return _object(document, known, root)


def _object(value, known, pointer):
    if not isinstance(value, dict):
        raise _invalid(pointer, "%s is not an object" % (pointer or "the document"))
    for name in sorted(value, key=str.encode):
        if known is not None and name not in known:
            raise _invalid("%s/%s" % (pointer, name.replace("~", "~0").replace("/", "~1")),
                           "%s has the unknown member %r" % (pointer or "the document", name))
    return value


def _string(document, name, root=""):
    """The member `name`, which must be there, a string."""
    pointer = "%s/%s" % (root, name)
    if name not in document:
        raise _invalid(pointer, pointer + " is missing")
    if not isinstance(document[name], str):
        raise _invalid(pointer, pointer + " is not a string")
    return document[name]


def _integer(value, pointer, least, most):
    if isinstance(value, bool) or not isinstance(value, int) or not least <= value <= most:
        raise _invalid(pointer, "%s is not an integer from %d to %d" % (pointer, least, most))
    return value


def _extents(document, name, least=0):
    """The member `name`, a list of integers; None without it."""
    if name not in document:
        return None
    pointer = "/" + name
    values = document[name]
    if not isinstance(values, list):
        raise _invalid(pointer, pointer + " is not an array of integers")
    if len(values) > _MAX_RANK:
        raise _invalid(pointer, "%s has more than %d entries" % (pointer, _MAX_RANK))
    for axis, value in enumerate(values):
        _integer(value, "%s/%d" % (pointer, axis), least, _MAX_EXTENT)
    return values


def _of_rank(values, pointer, rank):
    if len(values) != rank:
        raise _invalid(pointer, "%s does not have one entry for each of the %d axes"
                       % (pointer, rank))
    return values


def _attributes(document):
    return _object(document.get("attributes", {}), None, "/attributes")


def _name(document, what):
    """The member "name", a name that `what`, a store or an array, may have."""
    name = _string(document, "name")
    error = _name_error(name, what)
    if error is not None:
        raise _invalid("/name", "/name cannot name %s: %s" % (what, error))
    return name


def _sha256(document):
    if "directory_sha256" not in document:
        return None
    if not _SHA256.fullmatch(_string(document, "directory_sha256")):
        raise _invalid("/directory_sha256",
                       "/directory_sha256 is not 64 lowercase hexadecimal digits")
    return document["directory_sha256"]


def _href_error(href):
    """Why href cannot name a store below the work root, or None."""
    error = _href._form_error(href)
    if error is None and href.startswith("data:"):
        error = "a data: URI"
    if error is None and (href[0] == "." or "/." in href):
        error = "a segment that starts with '.'"
    return error


# Arrays -------------------------------------------------------------------------------------


def _span(shape, item):
    """The bytes of an array of the shape, an extent of 0 counting as 1."""
    return math.prod(max(extent, 1) for extent in shape) * item


def _default_chunks(shape, item):
    chunks = [max(extent, 1) for extent in shape]
    for axis in range(len(chunks)):
        while _span(chunks, item) > _DEFAULT_CHUNK_SIZE and chunks[axis] > 1:
            chunks[axis] = (chunks[axis] + 1) // 2
    return chunks


def _dimensions(document, rank):
    if "dimensions" not in document:
        return None
    names = document["dimensions"]
    if not isinstance(names, list) or len(names) != rank:
        raise _invalid("/dimensions", "/dimensions is not an array with one entry for each of "
                       "the %d axes" % rank)
    for axis, name in enumerate(names):
        if not (name is None or isinstance(name, str)):
            raise _invalid("/dimensions/%d" % axis,
                           "/dimensions/%d is neither a string nor null" % axis)
    return None if names == [None] * rank else names


def _shards(document, chunks):
    if "shards" not in document:
        return None
    if "chunks" not in document:
        raise _invalid("/shards", "/shards needs /chunks, of which it is a multiple")
    if len(chunks) == _MAX_RANK:
        raise _invalid("/shards", "/shards needs an array with fewer than %d axes" % _MAX_RANK)
    shards = _of_rank(_extents(document, "shards", 1), "/shards", len(chunks))
    for axis, (shard, chunk) in enumerate(zip(shards, chunks)):
        if shard % chunk:
            raise _invalid("/shards/%d" % axis,
                           "/shards/%d is not a multiple of /chunks/%d" % (axis, axis))
    return shards


def _compression(document):
    if "compression" not in document:
        return {"name": "zstd", "level": 1}
    pointer = "/compression"
    compression = _object(document["compression"], ("name", "level"), pointer)
    name = _string(compression, "name", pointer)
    if name not in _COMPRESSIONS:
        raise _invalid(pointer + "/name",
                       "/compression/name is none of 'gzip', 'none' and 'zstd'")
    if name == "none":
        return _object(compression, ("name",), pointer)
    return {"name": name, "level": _integer(compression.get("level", 1), pointer + "/level", 1,
                                            _COMPRESSIONS[name])}


def _number(dtype, value):
    """A JSON value as an element of the numpy.dtype of a real number, or None when it is none."""
    import numpy

    if dtype.kind == "b":
        return value if isinstance(value, bool) else None
    if dtype.kind == "f" and value in ("NaN", "Infinity", "-Infinity"):
        return dtype.type(value)
    if isinstance(value, bool) or not isinstance(value, int if dtype.kind in "iu"
                                                 else (int, float)):
        return None
    if dtype.kind in "iu":
        limits = numpy.iinfo(dtype)
        return dtype.type(value) if limits.min <= value <= limits.max else None
    with numpy.errstate(over="ignore"):
        element = dtype.type(value)
    return element if numpy.isfinite(element) else None


def _fill_element(document, dtype):
    """The member "fill_value", or the default of the data type, as it is and as a numpy scalar."""
    complex_type = dtype.kind == "c"
    part = dtype.type(0).real.dtype
    default = {"b": False, "i": 0, "u": 0, "f": "NaN", "c": ["NaN", "NaN"]}[dtype.kind]
    value = document.get("fill_value", default)
    parts = [_number(part, entry) for entry in (value if complex_type and isinstance(value, list)
                                                else [value])]
    if len(parts) != (2 if complex_type else 1) or None in parts:
        raise _invalid("/fill_value", "/fill_value is not a value of the type %s" % dtype.name)
    return value, dtype.type(complex(*parts) if complex_type else parts[0])


def _check_limits(chunks, shards, item):
    for grid, what in ((chunks, "a chunk"), (shards, "a shard")):
        if grid is not None and _span(grid, item) > _MAX_CHUNK_SIZE:
            raise _exhausted("chunk", _span(grid, item), _MAX_CHUNK_SIZE,
                             what + " holds more than 128 MiB")
    if shards is not None:
        _check_chunks([0] * len(shards), shards, chunks, "a shard holds too many chunks")


def _check_chunks(origin, shape, chunks, message):
    count = 0 if 0 in shape else math.prod(
        (first + extent - 1) // chunk - first // chunk + 1
        for first, extent, chunk in zip(origin, shape, chunks))
    if count > _MAX_CHUNKS:
        raise _exhausted("chunks", count, _MAX_CHUNKS, message)


def _new_array(document):
    """The _Array that the document of create_array describes."""
    import numpy

    dtype = _string(document, "dtype")
    if dtype not in DTYPES:
        raise _invalid("/dtype", "/dtype is not the name of a data type of the service")
    if "shape" not in document:
        raise _invalid("/shape", "/shape is missing")
    dtype = numpy.dtype(dtype)
    shape = _extents(document, "shape")
    if _span(shape, dtype.itemsize) > _MAX_ARRAY_SIZE:
        raise _invalid("/shape", "/shape spans more than 2^60 bytes")
    dimensions = _dimensions(document, len(shape))
    attributes = _attributes(document)
    chunks = _extents(document, "chunks", 1)
    chunks = (_default_chunks(shape, dtype.itemsize) if chunks is None
              else _of_rank(chunks, "/chunks", len(shape)))
    shards = _shards(document, chunks)
    compression = _compression(document)
    fill_value, element = _fill_element(document, dtype)
    _check_limits(chunks, shards, dtype.itemsize)
    entry = {"attributes": attributes, "chunks": chunks, "dimensions": dimensions,
             "dtype": dtype.name, "shape": shape, "shards": shards}
    return _Array(entry, compression, fill_value, element)


def _origin(origin, extents):
    return [0] * len(extents) if origin is None else _of_rank(origin, "/origin", len(extents))


def _region_to_read(origin, shape, extents):
    """The region of an array that a request names, as (origin, shape)."""
    origin = _origin(origin, extents)
    for axis, (first, extent) in enumerate(zip(origin, extents)):
        if first > extent:
            raise _invalid("/origin/%d" % axis, "/origin/%d lies outside the array, whose extent "
                           "is %d" % (axis, extent))
    if shape is None:
        return origin, [extent - first for first, extent in zip(origin, extents)]
    _of_rank(shape, "/shape", len(extents))
    for axis, (first, count, extent) in enumerate(zip(origin, shape, extents)):
        if first + count > extent:
            raise _invalid("/shape/%d" % axis, "/shape/%d leads beyond the array, whose extent is "
                           "%d" % (axis, extent))
    return origin, shape


def _region_to_write(origin, shape, extents):
    origin = _origin(origin, extents)
    for axis, (first, count, extent) in enumerate(zip(origin, shape, extents)):
        if first + count > extent:
            raise _invalid("/origin", "the view's region leads beyond the array on axis %d, whose "
                           "extent is %d" % (axis, extent))
    return origin, shape


def _pieces(origin, shape, chunks):
    """The parts of the chunks that the region touches: the index of each chunk, and the part's
    slices in the chunk and in the region."""
    if 0 in shape:
        return
    axes = []
    for first, count, chunk in zip(origin, shape, chunks):
        axis = []
        for index in range(first // chunk, (first + count - 1) // chunk + 1):
            start, stop = max(first, index * chunk), min(first + count, (index + 1) * chunk)
            axis.append((index, slice(start - index * chunk, stop - index * chunk),
                         slice(start - first, stop - first)))
        axes.append(axis)
    for piece in itertools.product(*axes):
        yield tuple(tuple(part[k] for part in piece) for k in range(3))


def _new_buffer(shape, dtype):
    """An array in memory of its own, at an address that is a multiple of 64."""
    import numpy

    size = math.prod(shape) * dtype.itemsize
    memory = numpy.empty(size + 64, "uint8")
    first = -memory.ctypes.data % 64
    return memory[first:first + size].view(dtype).reshape(shape)


# The native functions -----------------------------------------------------------------------


def _open(handle):
    """The session, reader or writer, which must not be closed."""
    if handle.closed:
        raise _failure(Status.INVALID_STATE, "the %s is closed" % handle.kind)
    return handle


class _MemoryNative:
    """The functions of praenora.sdk._native for the service (native_array_store.cpp). Each
    returns (status, results..., error); a failure is raised here, which gives the caller of
    praenora.sdk's classes the same sdk.Error."""

    def __init__(self, stores):
        self._stores = stores

    def array_store_describe(self, capsule):
        return Status.OK, _written({
            "service": ARRAY_STORE, "version": {"major": 0, "minor": 0},
            "engine": {"name": "memory", "version": "0"}, "dtypes": sorted(DTYPES),
            "codecs": ["bytes"], "compressions": sorted(_COMPRESSIONS), "sharding": True})

    def array_store_open_session(self, capsule, create, options):
        document = _document(create, None)
        directories = _object(document.get("directories"), None, "/directories")
        paths = {}
        for name in ("base", "work", "work_root"):
            paths[name] = _string(directories, name, "/directories")
            if "\0" in paths[name] or not os.path.isabs(paths[name]):
                raise _invalid("/directories/" + name,
                               "/directories/%s is not an absolute path" % name)
        try:
            prefix = os.path.relpath(paths["work"], paths["work_root"]).replace(os.sep, "/")
        except ValueError:  # on Windows, another drive
            prefix = ".."
        if _href_error(prefix) is not None:
            raise _invalid("/directories/work", "/directories/work is not a directory below "
                           "/directories/work_root that an href can name")
        options = _document(options, ("concurrency", "max_buffer_bytes"), "/options")
        _integer(options.get("concurrency", 8), "/options/concurrency", 1, 256)
        most = _integer(options.get("max_buffer_bytes", _DEFAULT_BUFFER_SIZE),
                        "/options/max_buffer_bytes", 1, _MAX_EXTENT)
        return Status.OK, _Session(prefix, most), b""

    def array_store_open_store(self, session, reference):
        _open(session)
        document = _document(reference, ("href", "directory_sha256"))
        href = _string(document, "href")
        error = _href_error(href)
        if error is not None:
            raise _invalid("/href", "/href does not name a store below the work root: " + error)
        return self._open_reader(session, href, href, _sha256(document), "")

    def array_store_open_path(self, session, path):
        _open(session)
        document = _document(path, ("path", "directory_sha256"))
        path = _string(document, "path")
        if not path or "\0" in path:
            raise _invalid("/path", "/path is empty or holds a U+0000")
        sha256 = _sha256(document)
        reference = self._stores.paths.get(path, {"href": None})
        return self._open_reader(session, path, reference["href"], sha256,
                                 " (name it in MemoryStores.paths)")

    def _open_reader(self, session, name, href, sha256, hint):
        with _about(store=name):
            store = self._stores._find(href)
            if store is None:
                raise _failure(Status.NOT_FOUND, "there is no store '%s'%s" % (name, hint))
            actual = None if sha256 is None else store.digest()
            if actual != sha256:
                raise _failure(Status.DATA_INVALID, "the store's files are not those of its "
                               "reference: the digest differs", reason="digest",
                               expected_sha256=sha256, actual_sha256=actual)
        reader = _Reader(name, store, session.max_buffer_bytes)
        return Status.OK, reader, _written(store.info()), b""

    def array_store_read(self, reader, request):
        _open(reader)
        document = _document(request, ("array", "origin", "shape"))
        name = _string(document, "array")
        origin, shape = _extents(document, "origin"), _extents(document, "shape")
        with _about(store=reader.name, array=name):
            if name not in reader.store.arrays:
                raise _failure(Status.NOT_FOUND, "the store has no array '%s'" % name)
            array = reader.store.arrays[name]
            origin, shape = _region_to_read(origin, shape, array.entry["shape"])
            size = math.prod(shape) * array.element.itemsize
            if size > reader.max_buffer_bytes:
                raise _exhausted("buffer", size, reader.max_buffer_bytes, "the region is larger "
                                 "than the session's max_buffer_bytes: read it in parts")
            _check_chunks(origin, shape, array.entry["chunks"],
                          "the region touches too many chunks for one call: take it in parts")
            return Status.OK, array.read(origin, shape), b""

    def array_store_create_store(self, session, store):
        _open(session)
        document = _document(store, ("name", "attributes", "digest"))
        name = _name(document, "a store")
        attributes = _attributes(document)
        digest = document.get("digest", True)
        if not isinstance(digest, bool):
            raise _invalid("/digest", "/digest is neither true nor false")
        writer = _Writer(name, "%s/%s" % (session.prefix, name), digest, attributes)
        if self._stores._find(writer.href) is not None:
            raise _exists(name)
        with _about(store=name):
            writer.count_metadata(len(store))
        return Status.OK, writer, b""

    def array_store_create_array(self, writer, array):
        _open(writer)
        with _about(store=writer.name), writer.turn():
            document = _document(array, ("name", "dtype", "shape", "dimensions", "attributes",
                                         "chunks", "shards", "compression", "fill_value"))
            name = _name(document, "an array")
            created = _new_array(document)
            with _about(array=name):
                if name.lower() in (other.lower() for other in writer.store.arrays):
                    raise _invalid("/name", "the store has an array '%s' already, or one whose "
                                   "name differs only in the case of letters" % name)
                writer.count_metadata(len(array))
            writer.store.arrays[name] = created
        return Status.OK, b""

    def array_store_write(self, writer, request, dtype, values):
        import numpy

        _open(writer)
        with _about(store=writer.name), writer.turn():
            document = _document(request, ("array", "origin"))
            name = _string(document, "array")
            origin = _extents(document, "origin")
            with _about(array=name):
                if name not in writer.store.arrays:
                    raise _failure(Status.NOT_FOUND, "the writer created no array '%s'" % name)
                array = writer.store.arrays[name]
                extents = array.entry["shape"]
                if dtype != array.entry["dtype"]:
                    raise _failure(Status.INVALID_ARGUMENT, "the view holds %s, the array %s"
                                   % (dtype, array.entry["dtype"]), reason="view", member="dtype")
                if values.ndim != len(extents):
                    raise _failure(Status.INVALID_ARGUMENT, "the view has %d axes, the array %d"
                                   % (values.ndim, len(extents)), reason="view", member="rank")
                origin, shape = _region_to_write(origin, values.shape, extents)
                _check_chunks(origin, shape, array.entry["chunks"],
                              "the region touches too many chunks for one call: take it in parts")
                array.write(origin, numpy.asarray(values))
        return Status.OK, b""

    def array_store_commit(self, writer):
        _open(writer)
        with _about(store=writer.name), writer.turn():
            reference = {"href": writer.href}
            if writer.digest:
                reference["directory_sha256"] = writer.store.digest()
            if not self._stores._publish(writer.href, writer.store):
                raise _exists(writer.name)
            writer.state = "committed"
        return Status.OK, _written(reference), b""

    def array_store_close(self, handle):
        handle.closed = True


def _exists(name):
    return _failure(Status.INVALID_STATE, "a store '%s' exists already in the step's work "
                    "directory" % name, reason="exists", store=name)
