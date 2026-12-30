"""The runtime service praenora.array-store@0 for Python modules (array-store-service.md).

    class Anomaly(sdk.Module):
        def __init__(self, context):
            super().__init__(context)
            self.stores = context.host.get_service("praenora.array-store", 0).session(context)

        def invoke(self, document):
            fields = document["inputs"]["fields"]["data"]
            with self.stores.open(fields["store"]) as source:
                field = source.read("concentration")  # a numpy.ndarray
            with self.stores.create("mean-%d.zarr" % document["tick"]) as result:
                result.write("mean", field.mean(axis=0), ("cell",))
                reference = result.commit()
            return {"outputs": {"summary": {"data": {"store": reference}}}}

An ArrayStore gives sessions, a session opens and creates stores, a StoreReader reads arrays and a
StoreWriter writes them. The classes add no rule to the service's: they write its request
documents, read its results and raise its failures as sdk.Error, with its code, message and
details, or as sdk.Cancelled.

Sessions, readers and writers are closed by close(), at the end of a with statement, or when
nothing refers to them any more. Threads may share a session or a reader; the calls on one writer
take turns.

numpy is imported by the first array that is read or written, and xarray by the methods for
datasets, so that a module that does not use them, and praenora.sdk itself, need neither.
"""

import contextlib
import copy
import math
import operator
import re
import struct
import sys

from . import Error, Status, _runtime
from ._services import _document_argument, _document_result, _raise_failure, _Service

ARRAY_STORE = "praenora.array-store"

DTYPES = frozenset((
    "bool", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float16",
    "float32", "float64", "complex64", "complex128"))

# The kind of number of each format of the buffer protocol, without its byte order. Its size is the
# buffer's itemsize: a format's own differs between platforms.
_KINDS = {"?": "bool", "e": "float", "f": "float", "d": "float", "g": "float", "Zf": "complex",
          "Zd": "complex", "Zg": "complex", **dict.fromkeys("bhilqn", "int"),
          **dict.fromkeys("BHILQN", "uint")}
_OTHER_BYTE_ORDER = ">!" if sys.byteorder == "little" else "<"

_NAME = re.compile("[A-Za-z0-9_.-]*")
_DEVICE = re.compile("(con|prn|aux|nul|com[1-9]|lpt[1-9])([.].*)?")


def _name_error(name, what):
    """Why `name` cannot name `what`, "a store" or "an array", or None: the service's rule
    (array-store-service.md, "Names")."""
    lower = name.lower()
    if not name:
        return "it is empty"
    if len(name.encode("utf-8", "surrogatepass")) > 128:
        return "it is longer than 128 bytes"
    if not _NAME.fullmatch(name):
        return "it holds something other than ASCII letters, digits, '_', '-' and '.'"
    if name[0] == "." or name[-1] == ".":
        return "it starts or ends with '.'"
    if _DEVICE.fullmatch(lower):
        return "it is the name of a device on Windows"
    if lower.endswith(".__lock"):
        return "it ends with '.__lock', as the temporary files of an engine do"
    if what == "an array" and name.startswith("__"):
        return "it starts with '__', which Zarr reserves"
    if what == "an array" and lower == "zarr.json":
        return "it is the name of a store's metadata file"
    return None


def _dtype_name(dtype):
    """The name of a data type that is given by it or by what numpy.dtype() takes. The service
    refuses what numpy does not know, and None, which numpy takes for float64."""
    if dtype is None:
        return None
    import numpy

    try:
        return numpy.dtype(dtype).name
    except (TypeError, ValueError):
        return str(dtype)


def _elements(values, name):
    """The values for the array `name` as (memoryview, data type): of any object with the buffer
    protocol, such as a numpy.ndarray, or with __array__, such as an xarray.DataArray. The service
    takes aligned elements only, so others, such as a field of a packed record, are copied."""
    import numpy

    if isinstance(values, numpy.ma.MaskedArray):
        raise Error(Status.INVALID_ARGUMENT, "the values for the array %r are a masked array, and "
                    "a store keeps no mask: pass values.filled(fill_value)" % name)
    try:
        try:
            view = memoryview(values)
        except TypeError:
            if not hasattr(values, "__array__"):
                raise TypeError("the values for the array %r must be an array, not %s: pass "
                                "numpy.asarray(values)" % (name, type(values).__name__)) from None
            view = memoryview(numpy.asarray(values))
    except ValueError as error:  # of numpy, for the types that the buffer protocol lacks
        raise Error(Status.INVALID_ARGUMENT, "the values for the array %r cannot be stored: %s"
                    % (name, error)) from error
    order, item = ((view.format[0], view.format[1:]) if view.format[0] in "@=<>!"
                   else ("@", view.format))
    kind = _KINDS.get(item)
    dtype = kind if kind == "bool" else "%s%d" % (kind, 8 * view.itemsize)
    if dtype not in DTYPES:
        raise Error(Status.INVALID_ARGUMENT, "the values for the array %r have the format %r of "
                    "%d bytes, which no data type of %s has"
                    % (name, view.format, view.itemsize, ARRAY_STORE))
    if order in _OTHER_BYTE_ORDER:
        raise Error(Status.INVALID_ARGUMENT, "the values for the array %r are in the other byte "
                    "order: pass values.astype(values.dtype.newbyteorder('='))" % name)
    elements = numpy.asarray(view)
    return view if elements.flags.aligned else memoryview(elements.copy()), dtype


def _extents(values):
    """A shape or an origin as a list of int; None stays None."""
    return None if values is None else [operator.index(value) for value in values]


def _fill_value(value):
    """A fill value as the service's documents write it: a number as JSON has it, one that is
    none as its name, a complex number as a pair. Anything else is the service's to judge."""
    if hasattr(value, "tolist"):  # of numpy
        value = value.tolist()
    if isinstance(value, complex):
        return [_fill_value(value.real), _fill_value(value.imag)]
    if isinstance(value, float) and not math.isfinite(value):
        return "NaN" if math.isnan(value) else "Infinity" if value > 0 else "-Infinity"
    return value


def _request(**members):
    """The members that are not None."""
    return {name: value for name, value in members.items() if value is not None}


class _Handle:
    """What sessions, readers and writers share: the native module and the native object, which
    closes the provider's own when it is closed or freed."""

    def __init__(self, native, handle):
        self._native = native
        self._handle = handle

    def _call(self, function, *arguments):
        """Calls the function of the service on this object: what it returned, a list. A failure is
        raised."""
        return _call(self._native, function, self._handle, *arguments)

    def close(self):
        """Closes the object. Calls on it that other threads began still end; later ones raise
        Error(Status.INVALID_STATE). Closing it again does nothing."""
        self._native.array_store_close(self._handle)

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        self.close()

    def __reduce__(self):
        raise TypeError("a %s cannot be pickled: it belongs to this process"
                        % type(self).__name__)


def _call(native, function, *arguments):
    status, *results, error = getattr(native, "array_store_" + function)(*arguments)
    if status != Status.OK:
        _raise_failure("%s.%s" % (ARRAY_STORE, function), status, error)
    return results


def _argument(value, function):
    return _document_argument(value, "the request of %s.%s" % (ARRAY_STORE, function))


class ArrayStore(_Service):
    """The service praenora.array-store@0 (array-store-service.md), from Host.get_service. native
    is the core's native module and capsule the table it found."""

    def describe(self):
        """The service's description: {"service", "version", "engine", "dtypes", "codecs",
        "compressions", "sharding"}."""
        return self._describe(self._native.array_store_describe, ARRAY_STORE + ".describe")

    def session(self, context, concurrency=None, max_buffer_bytes=None):
        """The ArraySession of a module instance, from the CreateContext that its constructor got:
        open it there, once, and keep it. concurrency is the number of threads that its calls
        share, max_buffer_bytes the size of the largest array that one read may return; None
        leaves the choice to the service. Neither changes a value or a byte."""
        create = _document_argument(context.document, "the create document")
        options = _argument(_request(concurrency=concurrency, max_buffer_bytes=max_buffer_bytes),
                            "open_session")
        session, = _call(self._native, "open_session", self._capsule, create, options)
        return ArraySession(self._native, session)


class ArraySession(_Handle):
    """A module instance's access to stores: those of its own step, which it creates, and those of
    others, which it reads. From ArrayStore.session."""

    def open(self, reference):
        """Opens the store that a store reference {"href", "directory_sha256"} names, as a message
        brings it: a StoreReader. The store's files are checked against directory_sha256, which
        reads all of them; without that member they are not."""
        return self._open("open_store", reference)

    def open_path(self, path, directory_sha256=None):
        """Opens a store that the module's *parameters* name, by its path (a str), absolute or
        relative to the create document's "base": a StoreReader. Never pass it a path that came in
        a message: that is what open() is for."""
        return self._open("open_path", _request(path=path, directory_sha256=directory_sha256))

    def _open(self, function, request):
        reader, info = self._call(function, _argument(request, function))
        return StoreReader(self._native, reader,
                           _document_result(info, "the info of %s.%s" % (ARRAY_STORE, function)))

    def create(self, name, attributes=None, digest=True):
        """Starts the store `name` in the step's work directory: a StoreWriter. The name is one
        path segment that no store of the step has, so a module that publishes a store in each tick
        puts the tick in it. attributes is a dict of JSON values.

        With digest, commit() reads all files of the store once more and puts their SHA-256 in the
        reference, and each step that opens the store by that reference checks it. That makes a
        difference between two runs show in their messages, and costs time that grows with the
        store (array-store-service.md, "The digest"). Only False leaves it out."""
        request = _request(name=name, attributes=attributes, digest=digest)
        writer, = self._call("create_store", _argument(request, "create_store"))
        return StoreWriter(self._native, writer)

    def publish_dataset(self, name, dataset, digest=True):
        """Stores an xarray.Dataset as the store `name` and publishes it: its reference, as from
        StoreWriter.commit(). name and digest are those of create().

        Each variable becomes an array, encoded by the CF conventions as xarray's own Zarr backend
        does it: times as numbers with units, packed values and missing ones by the variable's
        encoding, coordinates by the attribute "coordinates". So StoreReader.to_xarray(), and
        xarray.open_zarr(path, consolidated=False), give the dataset back. Of the encoding, what
        says how to store an array (chunks, compressors and so on) is not used: write the arrays
        with a StoreWriter to choose that. The dataset is not changed. One that was opened from
        files is loaded one variable at a time.

        A variable whose values are not numbers, such as text, or whose name no array may have,
        and an attribute that JSON cannot hold raise Error(Status.INVALID_ARGUMENT), which names
        it, and nothing is published."""
        import xarray

        if not isinstance(dataset, xarray.Dataset):
            raise TypeError("publish_dataset() needs an xarray.Dataset, not %s"
                            % type(dataset).__name__)
        variables, attributes = _variables(dataset)
        with self.create(name, attributes, digest) as store:
            for key in list(variables):
                _store_variable(store, key, variables.pop(key))
            return store.commit()


class StoreReader(_Handle):
    """An open store, from ArraySession.open() or open_path(). info tells what it holds:
    {"arrays": {name: {"dtype", "shape", "dimensions", "chunks", "shards", "attributes"}},
    "attributes"}; the entry of an array that the service cannot read is {"unreadable": why}."""

    def __init__(self, native, handle, info):
        super().__init__(native, handle)
        self.info = info

    def read(self, name, origin=None, shape=None):
        """Reads the array `name`: all of it, or the region of `shape` elements that starts at
        `origin` (by default at the first element, up to the end). Returns a numpy.ndarray over the
        memory that the service read into, without a copy: the module's own to change, which stays
        when the reader and the session are closed."""
        import numpy

        request = _request(array=name, origin=_extents(origin), shape=_extents(shape))
        buffer, = self._call("read", _argument(request, "read"))
        return numpy.asarray(buffer)

    def to_xarray(self, names=None):
        """The arrays as an xarray.Dataset in memory, decoded by the CF conventions as
        xarray.open_zarr does it: all arrays, or those of `names`. One that cannot be read, or
        that has an axis without a name, raises an Error that names it; choose the others by
        `names`."""
        import xarray
        from xarray import conventions

        arrays = self.info["arrays"]
        names = list(arrays) if names is None else list(names)
        for name in names:
            if "dimensions" not in arrays.get(name, {}):
                self.read(name)  # which fails, and says why
            if None in (arrays[name]["dimensions"] or [None] * len(arrays[name]["shape"])):
                raise Error(Status.DATA_INVALID, "the array %r has an axis without a name, which "
                            "a variable of an xarray.Dataset needs" % name,
                            {"service": ARRAY_STORE, "array": name})
        variables = {}
        for name in names:
            with _decoding("the array %r" % name, array=name):
                variables[name] = xarray.Variable(
                    arrays[name]["dimensions"] or (), self.read(name),
                    _decoded_attributes(arrays[name]))
                conventions.decode_cf_variable(name, variables[name])  # for the array's name
        with _decoding("the store"):
            dataset = xarray.decode_cf(
                xarray.Dataset(variables, attrs=copy.deepcopy(self.info["attributes"])))
        for name, variable in dataset.variables.items():
            with _decoding("the array %r" % name, array=name):
                variable.load()
        return dataset


class StoreWriter(_Handle):
    """A new store, from ArraySession.create(). commit() publishes it; one that is closed without
    is removed. After a call that failed in the service, only close() is left to do."""

    def write(self, name, values, dimensions=None, attributes=None, *, chunks=None, shards=None,
              compression=None, fill_value=None):
        """Adds the array `name` with the values, a numpy.ndarray or any other object with the
        buffer protocol or __array__, whatever its strides. The data type is that of the values:
        nothing is converted. A masked array is refused, since a store keeps no mask: fill it
        (values.filled()). dimensions names the axes, a sequence of str; xarray opens a store
        only when every axis has a name. attributes is a dict of JSON values. The rest is as for
        create_array()."""
        view, dtype = _elements(values, name)
        self.create_array(name, dtype, view.shape, dimensions, attributes, chunks=chunks,
                          shards=shards, compression=compression, fill_value=fill_value)
        self._write(name, None, view, dtype)

    def create_array(self, name, dtype, shape, dimensions=None, attributes=None, *, chunks=None,
                     shards=None, compression=None, fill_value=None):
        """Adds an array without values, for write_region() to fill. dtype is the name of a data
        type, or anything that numpy.dtype() takes. chunks is the shape of a chunk, shards that of
        the files that hold several, compression a dict such as {"name": "zstd", "level": 3}, and
        fill_value what an element reads as that was never written. None leaves each to the
        service (array-store-service.md, "create_store, create_array and write")."""
        request = _request(name=name, dtype=_dtype_name(dtype), shape=_extents(shape),
                           dimensions=dimensions, attributes=attributes, chunks=_extents(chunks),
                           shards=_extents(shards), compression=compression,
                           fill_value=_fill_value(fill_value))
        self._call("create_array", _argument(request, "create_array"))

    def write_region(self, name, values, origin=None):
        """Writes the values, as for write(), to the region of the array `name` that starts at
        `origin`, by default at the first element. Their data type must be the array's. Regions
        that begin and end at chunks are the fastest."""
        self._write(name, origin, *_elements(values, name))

    def _write(self, name, origin, view, dtype):
        request = _request(array=name, origin=_extents(origin))
        self._call("write", _argument(request, "write"), dtype, view)

    def commit(self):
        """Publishes the store and returns its reference {"href", "directory_sha256"}, which the
        module sends to the steps that read the store."""
        reference, = self._call("commit")
        return _document_result(reference, "the reference of %s.commit" % ARRAY_STORE)


# Datasets -----------------------------------------------------------------------------------


# What xarray raises for a variable that it cannot encode or decode; ImportError without cftime,
# which it takes for the dates that numpy does not have.
_NOT_CODED = (TypeError, ValueError, ArithmeticError, AttributeError, NotImplementedError,
              ImportError, struct.error)


def _refused(holder, why):
    return Error(Status.INVALID_ARGUMENT, "%s cannot be stored: %s" % (holder, why))


def _variables(dataset):
    """The dataset as (variables, attributes): a dict of the variables, which are not encoded yet
    but for the names of their coordinates, and the attributes of the store. What can be told of a
    variable without loading it is checked here, before the first is stored."""
    import numpy
    from xarray import conventions

    try:
        variables, attributes = conventions.encode_dataset_coordinates(dataset)
    except _NOT_CODED as error:
        raise _refused("the dataset", _runtime.exception_text(error)) from error
    for name, variable in variables.items():
        holder = "the variable %r" % (name,)
        for text in (name, *variable.dims):
            if not isinstance(text, str):
                raise _refused(holder, "the name %r is not a str" % (text,))
        error = _name_error(name, "an array")
        if error is not None:
            raise _refused(holder, "its name cannot name an array: " + error)
        if not isinstance(variable.dtype, numpy.dtype) or variable.dtype.kind in "SUVT":
            raise _no_numbers(holder, variable.dtype)
        # The other attributes depend on how the variable is encoded.
        _encoded_attributes({key: value for key, value in variable.attrs.items()
                             if key not in ("_FillValue", "missing_value")}, holder)
    return variables, _encoded_attributes(attributes, "the dataset")


def _no_numbers(holder, dtype):
    return _refused(holder, "it holds %s, not numbers; leave it out (Dataset.drop_vars) or number "
                    "its values" % dtype)


def _store_variable(store, name, variable):
    """Encodes the variable `name` of a dataset and writes it to the StoreWriter."""
    from xarray import conventions

    holder = "the variable %r" % name
    try:
        variable = conventions.encode_cf_variable(variable, name=name,
                                                  coders=conventions.ZARR_CODERS)
    except _NOT_CODED as error:
        raise _refused(holder, _runtime.exception_text(error)) from error
    if variable.dtype.name not in DTYPES:
        raise _no_numbers(holder, variable.dtype)
    values = variable.values
    store.write(name, values.astype(values.dtype.newbyteorder("="), copy=False), variable.dims,
                _encoded_attributes(variable.attrs, holder, variable.dtype))


def _encoded_attributes(attributes, holder, dtype=None):
    """The attributes of an xarray object as JSON values; dtype is that of an encoded variable."""
    encoded = {}
    for name, value in attributes.items():
        try:
            if not isinstance(name, str):
                raise TypeError("its name is not a str")
            if name == "_FillValue" and dtype is not None:
                if value is None:
                    continue
                value = _fill_value_coder().encode(value, dtype)
            elif hasattr(value, "tolist"):  # of numpy
                value = value.tolist()
            if (name == "missing_value" and dtype is not None and isinstance(value, float)
                    and math.isnan(value)):
                continue  # NaN, which JSON has not, is a missing value without being called one
            _runtime.dump_document(value)
        except (TypeError, ValueError, RecursionError) as error:
            raise _refused("the attribute %r of %s" % (name, holder),
                           _runtime.exception_text(error)) from error
        encoded[name] = value
    return encoded


def _misses_a_package(error, handled):
    """Whether an ImportError led to the error. `handled` is the exception that the caller of the
    SDK was handling already, None without one: it and what led to it say nothing of the error."""
    seen = []
    while error is not None and error is not handled and error not in seen:
        if isinstance(error, ImportError):
            return True
        seen.append(error)
        error = error.__cause__ or (None if error.__suppress_context__ else error.__context__)
    return False


@contextlib.contextmanager
def _decoding(what, **details):
    """Makes an error of xarray one that names `what` was being decoded."""
    handled = sys.exc_info()[1]
    try:
        yield
    except _NOT_CODED as error:
        code, problem = Status.DATA_INVALID, "does not hold what xarray stores"
        if _misses_a_package(error, handled):  # with it the data might be decoded
            code, problem = Status.UNSUPPORTED, "needs a package that is not installed, or is wrong"
        raise Error(code, "%s %s: %s" % (what, problem, _runtime.exception_text(error)),
                    {"service": ARRAY_STORE, **details}) from error


def _decoded_attributes(entry):
    """The attributes of the array whose info entry is given, as xarray decodes them."""
    attributes = copy.deepcopy(entry["attributes"])
    if "_FillValue" in attributes:
        attributes["_FillValue"] = _fill_value_coder().decode(attributes["_FillValue"],
                                                              entry["dtype"])
    return attributes


def _fill_value_coder():
    """How xarray's Zarr backend keeps _FillValue in a JSON attribute: not as a plain number, since
    it is most often NaN."""
    from xarray.backends.zarr import FillValueCoder

    return FillValueCoder
