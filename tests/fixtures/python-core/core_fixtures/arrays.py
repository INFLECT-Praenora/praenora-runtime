"""Arrays: the checks of praenora.sdk's classes for praenora.array-store@0, run against each
provider of the service (tests/contract/python_array_store_test.cpp) and, but for those that look
at files, against the in-memory stores of the test kit (tests/python_sdk/test_array_store.py). The
object is made with a create document, as a module is, and opens its session in the constructor.
Each method is one check, which raises when it fails; what a check opens it may leave open, since
the test then expects that the end of the object closes everything."""

import array
import ctypes
import gc
import math
import os
import pickle
import sys
import threading
import time
import tracemalloc
import unittest
import weakref
from unittest import mock

import numpy
import pandas
import xarray

from praenora import sdk
from praenora.sdk import _runtime

DTYPES = ["bool", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64",
          "float16", "float32", "float64", "complex64", "complex128"]


def sample(dtype, shape):
    """An array of the shape whose elements differ from one another as far as dtype allows."""
    count = math.prod(shape)
    values = numpy.arange(count, dtype="int64")
    if dtype == "bool":
        values = values % 3 == 0
    elif dtype.startswith("complex"):
        values = values + 1j * (count - values)
    return values.astype(dtype).reshape(shape)


class Arrays:
    def __init__(self, document, host=None):
        self.context = sdk.CreateContext(host or sdk.Host(_runtime.backend()), document)
        self.service = self.context.host.get_service("praenora.array-store", 0)
        self.stores = self.service.session(self.context)
        self.test = unittest.TestCase()
        self.test.maxDiff = None

    # Helpers ------------------------------------------------------------------------------------

    def published(self, name, arrays, **options):
        """The reference of a new store with the arrays, a dict of (dimensions, values)."""
        with self.stores.create(name, **options) as store:
            for key, (dimensions, values) in arrays.items():
                store.write(key, values, dimensions)
            return store.commit()

    def raises(self, code, function, *arguments, **options):
        """The sdk.Error with the code that the call raises."""
        with self.test.assertRaises(sdk.Error) as caught:
            function(*arguments, **options)
        error = caught.exception
        self.test.assertEqual(error.code, code, error)
        return error

    def work(self, name=""):
        return os.path.join(self.context.document["directories"]["work"], name)

    def stored(self):
        """The names of the stores that were published."""
        return sorted(os.listdir(self.work()))

    def path_of(self, reference):
        """A path that names the store of the reference to open_path()."""
        return os.path.join(self.context.document["directories"]["work_root"], reference["href"])

    def collect(self, document):
        gc.collect()

    # Arrays -------------------------------------------------------------------------------------

    def every_data_type(self, document):
        """Every data type of the service, there and back, with its shape, order and values."""
        self.test.assertEqual(sorted(DTYPES), self.service.describe()["dtypes"])
        for dtype in DTYPES:
            values = sample(dtype, (5, 3))
            reference = self.published(dtype + ".zarr", {"a": (("x", "y"), values)})
            with self.stores.open(reference) as store:
                self.test.assertEqual(store.info["arrays"]["a"]["dtype"], dtype)
                self.test.assertEqual(store.info["arrays"]["a"]["dimensions"], ["x", "y"])
                back = store.read("a")
            self.test.assertIs(type(back), numpy.ndarray)
            self.test.assertEqual(back.dtype, numpy.dtype(dtype))
            self.test.assertEqual(back.dtype.char, numpy.dtype(dtype).char)  # not long long
            self.test.assertTrue(numpy.array_equal(back, values), dtype)

    def memory_of_a_read(self, document):
        """What read() returns is the module's own: C-contiguous, aligned to 64 bytes, writable,
        and there as long as it or a view of it is, whatever is closed."""
        reference = self.published("a.zarr", {"a": (("x", "y"), sample("float64", (6, 4)))})
        store = self.stores.open(reference)
        first, second, *more = [store.read("a") for _ in range(16)]
        column = first[:, 1]
        store.close()
        self.stores.close()
        self.test.assertTrue(first.flags.c_contiguous and first.flags.writeable)
        self.test.assertFalse(first.flags.owndata)
        self.test.assertEqual({each.ctypes.data % 64 for each in (first, second, *more)}, {0})
        first[2, 1] = -1.0
        del first
        gc.collect()
        self.test.assertEqual(column.tolist(), [1.0, 5.0, -1.0, 13.0, 17.0, 21.0])
        self.test.assertEqual(second[2, 1], 9.0)

    def every_layout(self, document):
        """Whatever the strides and the alignment of the values, the store holds their elements:
        its files, and so its digest, are the same."""
        values = sample("int32", (4, 6))
        wide = numpy.zeros((4, 12), "int32")
        wide[:, ::2] = values
        read_only = values.copy()
        read_only.flags.writeable = False
        records = numpy.zeros((4, 6), [("tag", "int8"), ("x", "int32")])
        records["x"] = values
        shifted = numpy.frombuffer(b"\0" + values.tobytes(), "int32", offset=1).reshape(4, 6)
        self.test.assertFalse(records["x"].flags.aligned or shifted.flags.aligned)
        layouts = {"fortran": numpy.asfortranarray(values), "strided": wide[:, ::2],
                   "negative": values[::-1, ::-1].copy()[::-1, ::-1], "read-only": read_only,
                   "memoryview": memoryview(values), "transposed": values.T.copy().T,
                   "field": records["x"], "shifted": shifted, "view": memoryview(shifted)}
        expected = self.published("plain.zarr", {"a": (None, values)})["directory_sha256"]
        for name, given in layouts.items():
            with self.test.subTest(name):
                reference = self.published(name + ".zarr", {"a": (None, given)})
                self.test.assertEqual(reference["directory_sha256"], expected)
        broadcast = numpy.broadcast_to(numpy.float64(2.5), (3, 2))
        reference = self.published("broadcast.zarr", {"a": (None, broadcast)})
        self.test.assertEqual(self.stores.open(reference).read("a").tolist(), [[2.5, 2.5]] * 3)
        dataset = xarray.Dataset({"a": (("x", "y"), records["x"])})
        reference = self.stores.publish_dataset("dataset.zarr", dataset)
        self.test.assertTrue(numpy.array_equal(self.stores.open(reference).read("a"), values))

    def odd_shapes(self, document):
        """Arrays without axes, without elements and with 32 axes."""
        for name, values in {"scalar": numpy.array(2.5), "number": numpy.float32(1.5),
                             "empty": numpy.zeros((0, 3)), "empty-inside": numpy.zeros((2, 0, 3)),
                             "many-axes": sample("int16", (2, 3) + (1,) * 30)}.items():
            back = self.stores.open(self.published(name + ".zarr", {"a": (None, values)})).read("a")
            self.test.assertEqual(back.shape, values.shape, name)
            self.test.assertEqual(back.dtype, values.dtype, name)
            self.test.assertTrue(numpy.array_equal(back, values), name)

    def values_without_numpy(self, document):
        """Values that are no ndarray: any object with the buffer protocol, or with __array__."""
        for name, values, dtype in (
                ("array", array.array("d", [1, 2, 3]), "float64"),
                ("int", array.array("i", [1, 2, 3]), "int32"),
                ("bytes", bytes([1, 2, 3]), "uint8"),
                ("ctypes", (ctypes.c_float * 3)(1, 2, 3), "float32"),
                ("long-long", (ctypes.c_longlong * 3)(1, 2, 3), "int64"),
                ("data-array", xarray.DataArray(numpy.array([1, 2, 3], "uint16")), "uint16")):
            back = self.stores.open(self.published(name + ".zarr", {"a": (None, values)})).read("a")
            self.test.assertEqual((back.dtype.name, back.tolist()), (dtype, [1, 2, 3]), name)

    def values_that_are_refused(self, document):
        """Values that no data type holds raise before the service sees them, and the store can
        still be written."""
        with self.stores.create("a.zarr") as store:
            swapped = numpy.arange(3.0).astype(numpy.dtype("float64").newbyteorder())
            error = self.raises(sdk.Status.INVALID_ARGUMENT, store.write, "a", swapped)
            self.test.assertIn("astype", error.message)
            for name, values in {
                    "text": numpy.array(["a", "b"]), "bytes": numpy.array([b"a", b"bc"]),
                    "times": numpy.array(["2026-01-01"], "datetime64[ns]"),
                    "objects": numpy.array([None, 1], dtype=object),
                    "records": numpy.zeros(2, dtype=[("x", "f8")]),
                    "characters": (ctypes.c_char * 2)()}.items():
                error = self.raises(sdk.Status.INVALID_ARGUMENT, store.write, "a", values)
                self.test.assertIn("'a'", error.message, name)
            if numpy.dtype("longdouble").itemsize != 8:
                self.raises(sdk.Status.INVALID_ARGUMENT, store.write, "a",
                            numpy.zeros(2, "longdouble"))
            # numpy would store the number under a mask, without a word.
            for mask in ([False, True], False):
                error = self.raises(sdk.Status.INVALID_ARGUMENT, store.write, "a",
                                    numpy.ma.masked_array([1.0, 999.0], mask))
                self.test.assertIn("filled", error.message)
            for values in ([1.0, 2.0], 1.0, "text", None):
                with self.test.assertRaises(TypeError) as caught:
                    store.write("a", values)
                self.test.assertIn("numpy.asarray", str(caught.exception))
            store.write("a", numpy.arange(3.0), ("x",))
            reference = store.commit()
        self.test.assertEqual(list(self.stores.open(reference).info["arrays"]), ["a"])

    # Stores -------------------------------------------------------------------------------------

    def regions(self, document):
        """An array that is created first and then written and read in parts; what was not written
        reads as the fill value."""
        whole = sample("float32", (10, 6))
        with self.stores.create("a.zarr", {"title": "é"}) as store:
            store.create_array("a", "float32", (12, 6), ("t", "x"), {"units": "mM"},
                               chunks=(5, 3), fill_value=-1.0)
            store.write_region("a", whole[:4])
            store.write_region("a", whole[4:], origin=(numpy.int64(4), 0))
            store.create_array("of-type", numpy.uint8, (2,), fill_value=numpy.uint8(7))
            store.create_array("of-array", whole.dtype, (2,))
            names = {"f8": "float64", "<f8": "float64", "double": "float64", "float": "float64",
                     "i4": "int32", "?": "bool", float: "float64", "complex64": "complex64"}
            for index, dtype in enumerate(names):
                store.create_array("of-name-%d" % index, dtype, (2,))
            reference = store.commit()
        with self.stores.open(reference) as store:
            entry = store.info["arrays"]["a"]
            self.test.assertEqual(store.info["attributes"], {"title": "é"})
            self.test.assertEqual((entry["shape"], entry["chunks"], entry["attributes"]),
                                  ([12, 6], [5, 3], {"units": "mM"}))
            back = store.read("a")
            self.test.assertTrue(numpy.array_equal(back[:10], whole))
            self.test.assertTrue((back[10:] == -1).all())
            part = store.read("a", origin=(3, 2), shape=(numpy.int32(4), 3))
            self.test.assertTrue(numpy.array_equal(part, whole[3:7, 2:5]))
            self.test.assertTrue(numpy.array_equal(store.read("a", (8, 0)), back[8:]))
            self.test.assertTrue(numpy.array_equal(store.read("a", shape=(1, 2)), whole[:1, :2]))
            for origin, shape in (((0.0, 0), None), (None, (1.5, 1))):
                with self.test.assertRaises(TypeError):
                    store.read("a", origin, shape)
            self.test.assertEqual(store.read("of-type").tolist(), [7, 7])
            self.test.assertTrue(numpy.isnan(store.read("of-array")).all())
            self.test.assertEqual([store.info["arrays"]["of-name-%d" % index]["dtype"]
                                   for index in range(len(names))], list(names.values()))
        for dtype in (None, "float80", "text", "datetime64[ns]", "f8,f8", "", object, 5):
            with self.stores.create("b.zarr") as store:
                error = self.raises(sdk.Status.INVALID_ARGUMENT, store.create_array, "a", dtype,
                                    (2,))
                self.test.assertEqual(error.details["pointer"], "/dtype", dtype)

    def large_arrays(self, document):
        """An array takes memory only for what was written to it, and a call no more of an array
        than the limits allow."""
        size = 1 << 40
        with self.stores.create("a.zarr") as store:
            store.create_array("a", "float64", (size,), fill_value=0.5)
            store.write_region("a", numpy.arange(3.0), (size - 3,))
            store.create_array("many", "int8", (1 << 21,), chunks=(1,))
            store.create_array("wide", "int8", (8, size), chunks=(3, 1))
            store.write_region("wide", numpy.zeros((0, size), "int8"), (5, 0))
            reference = store.commit()
        store = self.stores.open(reference)
        self.test.assertEqual(store.read("a", (size - 5,)).tolist(), [0.5, 0.5, 0.0, 1.0, 2.0])
        self.test.assertEqual(store.read("a", (12345678901,), (2,)).tolist(), [0.5, 0.5])
        error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, store.read, "a")
        self.test.assertEqual((error.details["limit"], error.details["size"]), ("buffer", 8 * size))
        error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, store.read, "many")
        self.test.assertEqual((error.details["limit"], error.details["size"],
                               error.details["maximum"]), ("chunks", 1 << 21, 1 << 20))
        # A region without elements touches no chunk.
        self.test.assertEqual(store.read("wide", (5, 0), (0, size)).shape, (0, size))
        with self.stores.create("b.zarr") as store:
            store.create_array("many", "int8", (1 << 21,), chunks=(1,))
            error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, store.write_region, "many",
                                numpy.zeros(1 << 21, "int8"))
            self.test.assertEqual(error.details["limit"], "chunks")
        with self.stores.create("b.zarr") as store:
            error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, store.create_array, "a", "float64",
                                (size,), chunks=(size,))
            self.test.assertEqual((error.details["limit"], error.details["size"]),
                                  ("chunk", 8 * size))
        # A size that is too large to be exact is left out.
        with self.stores.create("b.zarr") as store:
            error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, store.create_array, "a", "float64",
                                (1,), chunks=((1 << 63) - 1,))
            self.test.assertEqual(sorted(error.details), ["limit", "maximum", "service", "store"])

    def fill_values(self, document):
        """Fill values as Python writes them, the numbers that JSON has none of included."""
        for index, (dtype, value) in enumerate((
                ("bool", True), ("int64", -5), ("float64", 0.1), ("float64", math.nan),
                ("float32", math.inf), ("float16", -math.inf), ("float64", "Infinity"),
                ("complex128", complex(1.5, math.nan)), ("complex64", numpy.complex64(2 - 3j)),
                ("complex64", [1.0, "-Infinity"]))):
            with self.stores.create("%d.zarr" % index) as store:
                store.create_array("a", dtype, (2,), fill_value=value)
                reference = store.commit()
            back = self.stores.open(reference).read("a")
            if isinstance(value, list):
                value = complex(1.0, -math.inf)
            expected = numpy.full(2, float(value) if isinstance(value, str) else value, dtype)
            self.test.assertTrue(numpy.array_equal(back, expected, equal_nan=dtype != "bool"),
                                 (dtype, value, back))

    def storage_options(self, document):
        """chunks, shards and compression reach the service, from write() too."""
        offered = self.service.describe()
        values = sample("int64", (8, 8))
        for name in offered["compressions"]:
            with self.stores.create(name + ".zarr") as store:
                store.write("a", values, chunks=(4, 8), compression={"name": name})
                reference = store.commit()
            store = self.stores.open(reference)
            self.test.assertEqual(store.info["arrays"]["a"]["chunks"], [4, 8])
            self.test.assertTrue(numpy.array_equal(store.read("a"), values))
        with self.stores.create("shards.zarr") as store:
            if offered["sharding"]:
                store.write("a", values, chunks=(2, 4), shards=(4, 8))
                store = self.stores.open(store.commit())
                self.test.assertEqual(store.info["arrays"]["a"]["shards"], [4, 8])
                self.test.assertTrue(numpy.array_equal(store.read("a"), values))
            else:
                self.raises(sdk.Status.UNSUPPORTED, store.write, "a", values, chunks=(2, 4),
                            shards=(4, 8))

    def stores_by_reference_and_path(self, document):
        """open() takes what commit() returned, open_path() a path; a digest is checked, and a
        store without one opens without."""
        values = numpy.arange(4.0)
        reference = self.published("a.zarr", {"a": (("x",), values)})
        href = self.context.document["step"] + "/a.zarr"
        self.test.assertEqual(sorted(reference), ["directory_sha256", "href"])
        self.test.assertEqual(reference["href"], href)
        for opened in (self.stores.open(reference), self.stores.open({"href": href}),
                       self.stores.open_path(self.path_of(reference)),
                       self.stores.open_path(self.path_of(reference),
                                             reference["directory_sha256"])):
            self.test.assertTrue(numpy.array_equal(opened.read("a"), values))
        for opening in ((self.stores.open, {"href": href, "directory_sha256": "0" * 64}),
                        (self.stores.open_path, self.path_of(reference), "0" * 64)):
            error = self.raises(sdk.Status.DATA_INVALID, *opening)
            self.test.assertEqual(error.details["reason"], "digest")
        self.test.assertEqual(self.published("b.zarr", {"a": (None, values)}, digest=False),
                              {"href": self.context.document["step"] + "/b.zarr"})
        # None leaves the choice to the service, as for every other argument: it is a digest.
        self.test.assertEqual(self.published("c.zarr", {"a": (("x",), values)}, digest=None),
                              {**reference, "href": self.context.document["step"] + "/c.zarr"})
        dataset = xarray.Dataset({"a": ("x", values)})
        self.test.assertIn("directory_sha256",
                           self.stores.publish_dataset("d.zarr", dataset, digest=None))
        for digest in (0, 1, "no"):
            error = self.raises(sdk.Status.INVALID_ARGUMENT, self.stores.create, "e.zarr",
                                digest=digest)
            self.test.assertEqual(error.details["pointer"], "/digest")

    def errors_of_the_service(self, document):
        """A failure raises sdk.Error with the service's code, message and details."""
        reference = self.published("a.zarr", {"a": (("x",), numpy.arange(4.0))})
        error = self.raises(sdk.Status.NOT_FOUND, self.stores.open, {"href": "s/none.zarr"})
        self.test.assertEqual(error.details["service"], "praenora.array-store")
        store = self.stores.open(reference)
        self.test.assertEqual(self.raises(sdk.Status.NOT_FOUND, store.read, "b").details["array"],
                              "b")
        error = self.raises(sdk.Status.INVALID_ARGUMENT, store.read, "a", (0, 0))
        self.test.assertEqual(error.details["pointer"], "/origin")
        self.test.assertEqual(self.raises(sdk.Status.INVALID_STATE, self.stores.create,
                                          "a.zarr").details["reason"], "exists")
        error = self.raises(sdk.Status.INVALID_ARGUMENT, self.stores.create, "a/b")
        self.test.assertEqual(error.details["pointer"], "/name")
        error = self.raises(sdk.Status.INVALID_ARGUMENT, self.service.session, self.context,
                            concurrency=0)
        self.test.assertEqual(error.details["pointer"], "/options/concurrency")
        small = self.service.session(self.context, concurrency=1, max_buffer_bytes=8)
        error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, small.open(reference).read, "a")
        self.test.assertEqual(error.details["limit"], "buffer")
        # What JSON cannot hold is found before the call.
        error = self.raises(sdk.Status.INVALID_ARGUMENT, self.stores.create, "c.zarr",
                            {"x": math.nan})
        self.test.assertIn("not a JSON document", error.message)
        # A store whose call failed is not to be published.
        with self.stores.create("spoiled.zarr") as store:
            store.write("a", numpy.arange(3.0))
            self.raises(sdk.Status.INVALID_ARGUMENT, store.write_region, "a", numpy.arange(3))
            self.test.assertEqual(self.raises(sdk.Status.INVALID_STATE,
                                              store.commit).details["reason"], "spoiled")
        self.test.assertEqual(self.stored(), ["a.zarr"])

    def documents_that_are_refused(self, document):
        """What is wrong with a document, in the order of the service's checks, and what the
        details of the error name."""
        large = {"text": "x" * (17 << 20)}
        error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, self.stores.create, "a.zarr", large)
        self.test.assertEqual((error.details["limit"], error.details["maximum"]),
                              ("document", 16 << 20))
        deep = []
        for level in range(125):
            deep = [deep]
        self.stores.create("a.zarr", {"deep": deep}).close()  # 128 with the document
        for attributes in ({"deep": [deep]}, {"twice": {1: 0, "1": 0}}, {"large": 10 ** 400}):
            error = self.raises(sdk.Status.INVALID_ARGUMENT, self.stores.create, "a.zarr",
                                attributes)
            self.test.assertEqual(error.details, {"service": "praenora.array-store",
                                                  "pointer": ""})
        half = {"text": "x" * (9 << 20)}
        with self.stores.create("a.zarr", half) as store:
            error = self.raises(sdk.Status.RESOURCE_EXHAUSTED, store.create_array, "b", "int8", (),
                                None, half)
            self.test.assertEqual((error.details["limit"], error.details["maximum"],
                                   error.details["store"], error.details["array"]),
                                  ("metadata", 16 << 20, "a.zarr", "b"))
            self.test.assertGreater(error.details["size"], 18 << 20)
        # Integers beyond 64 bits are floating-point numbers, as in most JSON software.
        numbers = {"large": [2 ** 70, -2 ** 70, 2 ** 64], "exact": [2 ** 64 - 1, -2 ** 63]}
        with self.stores.create("a.zarr", numbers) as store:
            store.create_array("a", "int8", (3, 4))
            store.create_array("b", "int8", ())
            reference = store.commit()
        store = self.stores.open(reference)
        self.test.assertEqual(repr(store.info["attributes"]),
                              repr({"exact": numbers["exact"],
                                    "large": [float(value) for value in numbers["large"]]}))
        # The members of a request come before the array that it names, and the array before the
        # region: a request that is wrong in itself names no array.
        of_request = {"service": "praenora.array-store"}
        of_array = {**of_request, "store": reference["href"], "array": "a"}
        for details, pointer, name, origin, shape in (
                (of_request, "/origin/0", "none", (-1,), None),
                (of_request, "/shape/0", "none", None, (-1,)),
                (of_request, "/shape/0", "a", (0,), (-1,)),
                (of_array, "/origin", "a", (0,), (1,)),
                (of_array, "/origin/1", "a", (0, 5), (1,)),
                (of_array, "/shape", "a", (0, 4), (1,)),
                (of_array, "/shape/0", "a", (0, 4), (4, 1))):
            error = self.raises(sdk.Status.INVALID_ARGUMENT, store.read, name, origin, shape)
            self.test.assertEqual(error.details, {**details, "pointer": pointer}, (origin, shape))
        self.raises(sdk.Status.NOT_FOUND, store.read, "none", (0,) * 5)
        error = self.raises(sdk.Status.NOT_FOUND, store.read, "")
        self.test.assertEqual(sorted(error.details), ["service", "store"])
        for name, values, origin, expected in (
                ("none", numpy.zeros(2), (-1,), {"pointer": "/origin/0"}),
                ("a", numpy.zeros(2), (-1,), {"pointer": "/origin/0"}),
                ("a", numpy.zeros(2), (0,), {"array": "a", "reason": "view", "member": "dtype"}),
                ("a", numpy.zeros(2, "int8"), (0,), {"array": "a", "reason": "view",
                                                     "member": "rank"}),
                ("a", numpy.zeros((2, 9), "int8"), (0,), {"array": "a", "pointer": "/origin"})):
            with self.stores.create("b.zarr") as writer:
                writer.create_array("a", "int8", (3, 4))
                error = self.raises(sdk.Status.INVALID_ARGUMENT, writer.write_region, name, values,
                                    origin)
                self.test.assertEqual(error.details, {"service": "praenora.array-store",
                                                      "store": "b.zarr", **expected})
        with self.stores.create("b.zarr") as writer:
            writer.create_array("a", "int8", ())
            error = self.raises(sdk.Status.INVALID_ARGUMENT, writer.create_array, "A", "int8", ())
            self.test.assertEqual(error.details, {"service": "praenora.array-store",
                                                  "store": "b.zarr", "array": "A",
                                                  "pointer": "/name"})
        self.test.assertEqual(self.raises(
            sdk.Status.INVALID_ARGUMENT, self.stores.open,
            {"z": 1, "href": 3, "b": 2}).details["pointer"], "/b")

    def closed_objects(self, document):
        """A closed object says so; closing it twice does nothing; a store that is left without
        commit() is gone, also when an exception leaves it."""
        reference = self.published("a.zarr", {"a": (None, numpy.arange(3))})
        with self.stores.open(reference) as reader:
            pass
        reader.close()
        error = self.raises(sdk.Status.INVALID_STATE, reader.read, "a")
        self.test.assertEqual((error.message, error.details),
                              ("praenora.array-store: the reader is closed",
                               {"service": "praenora.array-store"}))
        writer = self.stores.create("b.zarr")
        writer.close()
        self.raises(sdk.Status.INVALID_STATE, writer.create_array, "a", "int8", ())
        self.raises(sdk.Status.INVALID_STATE, writer.write_region, "a", numpy.arange(3))
        self.raises(sdk.Status.INVALID_STATE, writer.commit)
        with self.test.assertRaises(ZeroDivisionError):
            with self.stores.create("c.zarr") as store:
                store.write("a", numpy.arange(3) // 1)
                raise ZeroDivisionError
        self.test.assertEqual(self.stored(), ["a.zarr"])
        reader = self.stores.open(reference)
        with self.service.session(self.context) as session:
            pass
        for call in ((session.open, reference), (session.open_path, "/"), (session.create, "d")):
            self.test.assertIn("the session is closed",
                               self.raises(sdk.Status.INVALID_STATE, *call).message)
        self.stores.close()
        self.test.assertEqual(reader.read("a").tolist(), [0, 1, 2])  # it outlives its session

    def not_picklable(self, document):
        reference = self.published("a.zarr", {"a": (None, numpy.arange(3))})
        for held in (self.service, self.stores, self.stores.open(reference),
                     self.stores.create("b.zarr")):
            with self.test.assertRaises(TypeError) as caught:
                pickle.dumps(held)
            self.test.assertIn("cannot be pickled", str(caught.exception))

    def threads(self, document):
        """Threads that a module starts share its session, and one reader."""
        values = sample("float64", (64, 256))
        reference = self.published("a.zarr", {"a": (None, values)})
        store = self.stores.open(reference)
        failures = []

        def work(index):
            try:
                for turn in range(5):
                    if not numpy.array_equal(store.read("a", (index, 0), (4, 256)),
                                             values[index:index + 4]):
                        failures.append("a read of thread %d" % index)
                self.published("%d.zarr" % index, {"a": (None, values[index])})
            except BaseException as error:  # reported to the test, not lost with the thread
                failures.append(repr(error))

        workers = [threading.Thread(target=work, args=(index,)) for index in range(8)]
        for worker in workers:
            worker.start()
        for worker in workers:
            worker.join()
        self.test.assertEqual(failures, [])
        self.test.assertEqual(len(self.stored()), 9)

    def threads_with_one_writer(self, document):
        """The calls of threads on one writer take turns."""
        values = sample("int64", (8, 40, 16))
        failures = []

        def work(index):
            try:
                for row in range(40):
                    store.write_region("a", values[index:index + 1, row:row + 1], (index, row, 0))
            except BaseException as error:  # reported to the test, not lost with the thread
                failures.append(repr(error))

        interval = sys.getswitchinterval()
        sys.setswitchinterval(1e-5)
        try:
            with self.stores.create("a.zarr") as store:
                store.create_array("a", "int64", values.shape, chunks=(8, 20, 16))
                workers = [threading.Thread(target=work, args=(index,)) for index in range(8)]
                for worker in workers:
                    worker.start()
                for worker in workers:
                    worker.join()
                self.test.assertEqual(failures, [])
                reference = store.commit()
        finally:
            sys.setswitchinterval(interval)
        self.test.assertTrue(numpy.array_equal(self.stores.open(reference).read("a"), values))

    # xarray -------------------------------------------------------------------------------------

    def dataset(self):
        """A dataset with what a store of numbers can hold: a time axis, a coordinate that is no
        dimension, missing values, packed integers, booleans, attributes of numpy's types."""
        packed = numpy.array([[0.5, numpy.nan, 1.5], [2.0, 2.5, 3.0]])
        dataset = xarray.Dataset(
            {
                "concentration": (("time", "cell"), sample("float32", (2, 3)),
                                  {"units": "mM", "range": numpy.array([0.0, 5.0]),
                                   "level": numpy.int32(3)}),
                "packed": (("time", "cell"), packed, {},
                           {"dtype": "int16", "scale_factor": 0.5, "_FillValue": -9999}),
                "gaps": (("cell",), numpy.array([1.0, numpy.nan, 3.0])),
                "alive": (("cell",), numpy.array([True, False, True])),
                "count": ((), numpy.int64(7)),
            },
            coords={
                "time": numpy.array(["2026-01-01T00:00", "2026-01-01T06:00"], "datetime64[ns]"),
                "cell": numpy.array([10, 20, 30]),
                "depth": (("cell",), numpy.array([0.1, 0.2, 0.3])),
                "run": 4,
            },
            attrs={"title": "é", "version": numpy.float64(1.5)})
        return dataset

    def datasets(self, document):
        """publish_dataset() and to_xarray() are the inverse of each other, and leave the dataset
        alone."""
        dataset = self.dataset()
        before = dataset.copy(deep=True)
        reference = self.stores.publish_dataset("a.zarr", dataset)
        xarray.testing.assert_identical(dataset, before)
        self.test.assertEqual(dataset["packed"].encoding, before["packed"].encoding)
        with self.stores.open(reference) as store:
            back = store.to_xarray()
            # The store holds the packed integers, times as numbers and native booleans.
            held = {name: entry["dtype"] for name, entry in store.info["arrays"].items()}
            self.test.assertEqual((held["packed"], held["alive"], held["time"]),
                                  ("int16", "bool", "int64"))
            some = store.to_xarray(["gaps", "cell"])
        with self.stores.open(self.stores.publish_dataset(
                "c.zarr", xarray.Dataset(attrs={"list": [1]}))) as listed:
            listed.to_xarray().attrs["list"].append(2)
            self.test.assertEqual(listed.info["attributes"], {"list": [1]})
        self.stores.close()
        expected = dataset.copy()
        expected["concentration"].attrs = {"units": "mM", "range": [0.0, 5.0], "level": 3}
        xarray.testing.assert_identical(back, expected)
        self.test.assertEqual({name: back[name].dtype for name in back.variables},
                              {name: dataset[name].dtype for name in dataset.variables})
        self.test.assertEqual(sorted(some.variables), ["cell", "gaps"])
        self.test.assertEqual(self.published_without_digest(dataset), ["href"])
        # A dataset is the module's own: changing it changes nothing that the reader holds.
        info = pickle.dumps(store.info)
        back["concentration"].attrs["range"].append(9.0)
        self.test.assertEqual(pickle.dumps(store.info), info)

    def missing_values(self, document):
        """The encodings of files with missing values. NaN, which JSON has not, marks what is
        missing anyway, so an encoding that says so is left out."""
        nan = numpy.float32("nan")
        values = numpy.array([1.0, numpy.nan, 3.0], "float32")
        for index, encoding in enumerate((
                {"missing_value": nan, "_FillValue": nan}, {"missing_value": nan},
                {"_FillValue": None}, {"missing_value": numpy.float32(-9), "_FillValue": -9.0},
                {"missing_value": -9.0, "dtype": "int16"})):
            dataset = xarray.Dataset({"a": xarray.Variable(("x",), values, {}, encoding)})
            reference = self.stores.publish_dataset("%d.zarr" % index, dataset)
            back = self.stores.open(reference).to_xarray()
            xarray.testing.assert_identical(back, dataset)
        plain = xarray.Dataset({"a": ("x", values, {"_FillValue": None})})
        reference = self.stores.publish_dataset("plain.zarr", plain)
        self.test.assertEqual(self.stores.open(reference).info["arrays"]["a"]["attributes"], {})
        for attributes in ({"_FillValue": nan}, {"missing_value": nan}):
            dataset = xarray.Dataset({"a": ("x", values, attributes)})
            reference = self.stores.publish_dataset("%s.zarr" % list(attributes)[0], dataset)
            xarray.testing.assert_equal(self.stores.open(reference).to_xarray(), dataset)
        infinite = xarray.Dataset({"a": ("x", values, {"missing_value": numpy.inf})})
        error = self.raises(sdk.Status.INVALID_ARGUMENT, self.stores.publish_dataset, "b.zarr",
                            infinite)
        self.test.assertIn("'missing_value'", error.message)

    def published_without_digest(self, dataset):
        with self.context.host.get_service("praenora.array-store", 0).session(
                self.context) as stores:
            return sorted(stores.publish_dataset("b.zarr", dataset, digest=False))

    def to_zarr(self, dataset, name):
        """Stores the dataset with xarray's Zarr backend, without compression, which not every
        provider reads."""
        dataset.to_zarr(self.work(name), zarr_format=3, consolidated=False,
                        encoding={key: {**variable.encoding, "compressors": ()}
                                  for key, variable in dataset.variables.items()})

    def datasets_of_zarr_python(self, document):
        """xarray's own Zarr backend reads what publish_dataset() stored, and to_xarray() what the
        backend stored; both store the same attributes."""
        dataset = self.dataset()
        self.stores.publish_dataset("ours.zarr", dataset)
        self.to_zarr(dataset, "theirs.zarr")
        ours = xarray.open_zarr(self.work("ours.zarr"), consolidated=False).load()
        theirs = xarray.open_zarr(self.work("theirs.zarr"), consolidated=False).load()
        xarray.testing.assert_identical(ours, theirs)
        with self.stores.open_path(self.work("theirs.zarr")) as store:
            xarray.testing.assert_identical(store.to_xarray(), theirs)
            info = store.info
        with self.stores.open_path(self.work("ours.zarr")) as store:
            self.test.assertEqual(store.info["attributes"], info["attributes"])
            for name, entry in info["arrays"].items():
                for member in ("attributes", "dimensions", "dtype", "shape"):
                    self.test.assertEqual(store.info["arrays"][name][member], entry[member],
                                          (name, member))

    def fill_value_attributes(self, document):
        """_FillValue of every kind of number survives, as xarray stores it."""
        for index, (dtype, fill) in enumerate((("float32", 1e20), ("float64", numpy.nan),
                                               ("int16", -1), ("uint8", 255),
                                               ("complex64", complex(1e10, 0)))):
            values = numpy.array([1, 2, 3]).astype(dtype)
            name = "%d.zarr" % index
            variable = xarray.Variable(("x",), values, {}, {"_FillValue": numpy.dtype(dtype).type(
                fill)})
            self.stores.publish_dataset(name, xarray.Dataset({"a": variable}))
            with self.stores.open_path(self.work(name)) as store:
                back = store.to_xarray()
                stored = store.info["arrays"]["a"]["attributes"]["_FillValue"]
            theirs = xarray.open_zarr(self.work(name), consolidated=False).load()
            xarray.testing.assert_identical(back, theirs)
            numpy.testing.assert_equal(back["a"].encoding["_FillValue"],
                                       theirs["a"].encoding["_FillValue"])
            self.test.assertIsInstance(stored, {"f": str, "c": list}.get(values.dtype.kind, int))

    def datasets_that_are_loaded(self, document):
        """A dataset that was opened from files is loaded one variable at a time, and is not in
        memory afterwards."""
        size, count = 2 << 20, 16
        self.to_zarr(xarray.Dataset({"v%d" % index: ("x", numpy.full(size // 8, float(index)))
                                     for index in range(count)}), "files.zarr")
        dataset = xarray.open_zarr(self.work("files.zarr"), consolidated=False, chunks=None)
        tracemalloc.start()
        try:
            reference = self.stores.publish_dataset("a.zarr", dataset)
            current, peak = tracemalloc.get_traced_memory()
        finally:
            tracemalloc.stop()
        # zarr-python itself takes several times the size of an array to read it.
        self.test.assertGreater(peak, size)
        self.test.assertLess(peak, count * size // 2)
        self.test.assertLess(current, size)
        self.test.assertEqual(self.stores.open(reference).read("v7")[-1], 7.0)

    def datasets_that_are_refused(self, document):
        """What a store cannot hold is an error that names it, and nothing is published."""
        numbers = numpy.arange(3.0)
        time = numpy.array(["a", "b", "c"])
        days = numpy.array(["2026-01-01", "2026-01-02", "2026-01-03"], "datetime64[ns]")
        # These are found before the first variable is stored; the others when their turn comes.
        early = {"'station'", "'limit'", "'note'", "3", "4", "5", "'kind'", "'gaps'", "'zone'",
                 "'placed'", "'air temperature'", "'missing_value'"}
        # pandas keeps strings in arrays of pyarrow, which not every environment holds, or else as
        # objects. xarray gives the latter as an array of objects, and only their values tell that
        # they are text.
        series = pandas.Series(["a", "b", "c"])
        objects = series.astype(pandas.StringDtype("python", numpy.nan))
        if series.dtype.storage == "pyarrow":
            early.add("'series'")
        create = sdk.ArraySession.create
        for expected, dataset in {
                "'station'": xarray.Dataset({"a": ("x", numbers)}, {"station": ("x", time)}),
                "'things'": xarray.Dataset({"things": ("x", numpy.array([1, {}, None], object))}),
                "'limit'": xarray.Dataset({"a": ("x", numbers, {"limit": numpy.nan})}),
                "'note'": xarray.Dataset({"a": ("x", numbers)}, attrs={"note": {1, 2}}),
                "'missing_value'": xarray.Dataset(attrs={"missing_value": numpy.nan}),
                "3": xarray.Dataset({3: ("x", numbers)}),
                "4": xarray.Dataset({"a": ((4,), numbers)}),
                "5": xarray.Dataset({"a": ("x", numbers, {5: 1})}),
                "'series'": xarray.Dataset({"series": ("x", series)}),
                "'objects'": xarray.Dataset({"objects": ("x", objects)}),
                "'kind'": xarray.Dataset({"kind": ("x", pandas.Categorical(["a", "b", "a"]))}),
                "'gaps'": xarray.Dataset({"gaps": ("x", pandas.array([1, None, 3], "Int64"))}),
                "'zone'": xarray.Dataset({"zone": ("x", pandas.date_range(
                    "2026-01-01", periods=3, tz="UTC"))}),
                "'z'": xarray.Dataset({"a": (("x", "y"), numpy.zeros((2, 2)))}).stack(
                    z=("x", "y")),
                "'when'": xarray.Dataset({"when": ("x", days, {"units": "days"})}),
                "'scaled'": xarray.Dataset({"scaled": xarray.Variable(
                    ("x",), numbers, {"scale_factor": 2.0}, {"scale_factor": 2.0})}),
                "'placed'": xarray.Dataset({"placed": xarray.Variable(
                    ("x",), numbers, {"coordinates": "b"}, {"coordinates": "b"})}),
                "'air temperature'": xarray.Dataset({"a": ("x", numbers),
                                                     "air temperature": ("x", numbers)}),
                }.items():
            with mock.patch.object(sdk.ArraySession, "create", autospec=True,
                                   side_effect=create) as created:
                error = self.raises(sdk.Status.INVALID_ARGUMENT, self.stores.publish_dataset,
                                    "a.zarr", dataset)
            self.test.assertIn(expected, error.message)
            self.test.assertEqual(created.called, expected not in early, expected)
            if expected in ("'station'", "'things'"):
                self.test.assertIn("leave it out", error.message)
        with self.test.assertRaises(TypeError):
            self.stores.publish_dataset("a.zarr", xarray.DataArray(numbers))
        self.test.assertEqual(self.stored(), [])
        # Another byte order is converted: files of other formats often have it.
        swapped = numbers.astype(numbers.dtype.newbyteorder())
        reference = self.stores.publish_dataset("a.zarr", xarray.Dataset({"a": ("x", swapped)}))
        self.test.assertEqual(self.stores.open(reference).read("a").tolist(), [0.0, 1.0, 2.0])

    def stores_that_are_no_dataset(self, document):
        """An array that to_xarray() cannot give is an error that names it, not left out."""
        reference = self.published("a.zarr", {"named": (("x",), numpy.arange(3)),
                                              "half": (("x", None), numpy.zeros((3, 2))),
                                              "bare": (None, numpy.arange(3))})
        store = self.stores.open(reference)
        for names, expected in ((None, "'bare'"), (["half"], "'half'")):
            error = self.raises(sdk.Status.DATA_INVALID, store.to_xarray, names)
            self.test.assertIn(expected, error.message)
            self.test.assertEqual(error.details, {"service": "praenora.array-store",
                                                  "array": expected.strip("'")})
        self.raises(sdk.Status.NOT_FOUND, store.to_xarray, ["other"])
        self.test.assertEqual(list(store.to_xarray(["named"]).variables), ["named"])
        self.test.assertEqual(list(store.to_xarray([]).variables), [])
        # A _FillValue that is none, a scale that is no number, units that are none, a time that no
        # date has, which shows when the values are decoded, and dates that are none of numpy's. For
        # the last three xarray takes cftime, which the environment does not hold, so that nothing
        # tells which of them are wrong.
        invalid, unsupported = sdk.Status.DATA_INVALID, sdk.Status.UNSUPPORTED
        for name, code, attributes in (
                ("c", invalid, {"_FillValue": "?"}), ("d", invalid, {"scale_factor": "large"}),
                ("e", unsupported, {"units": "days since then"}),
                ("f", unsupported, {"units": "days since 2026-01-01"}),
                ("g", unsupported, {"units": "days since 2026-01-01", "calendar": "noleap"})):
            with self.stores.create(name) as writer:
                writer.write("a", numpy.array([0, 1 << 62, 1]), ("x",), attributes)
                writer.write("b", numpy.arange(3), ("x",))
                store = self.stores.open(writer.commit())
            error = self.raises(code, store.to_xarray)
            self.test.assertIn("'a'", error.message)
            self.test.assertEqual("cftime" in error.message, code == unsupported)
            self.test.assertEqual(error.details, {"service": "praenora.array-store", "array": "a"})
            try:
                raise ImportError("the module's own, which it handles by calling the service")
            except ImportError:
                self.raises(code, store.to_xarray)
            self.test.assertEqual(list(store.to_xarray(["b"]).variables), ["b"])
        # Arrays that make no dataset together.
        reference = self.published("h", {"a": (("x",), numpy.arange(3)),
                                         "b": (("x",), numpy.arange(4))})
        error = self.raises(sdk.Status.DATA_INVALID, self.stores.open(reference).to_xarray)
        self.test.assertEqual(error.details, {"service": "praenora.array-store"})

    def arrays_that_cannot_be_read(self, document):
        """An array with a data type that the service does not read does not keep the others from
        being read."""
        dataset = xarray.Dataset({"a": ("x", numpy.arange(2.0))},
                                 {"station": ("x", numpy.array(["a", "b"], object))})
        self.to_zarr(dataset, "b.zarr")
        store = self.stores.open_path(self.work("b.zarr"))
        self.test.assertEqual(list(store.info["arrays"]["station"]), ["unreadable"])
        error = self.raises(sdk.Status.UNSUPPORTED, store.to_xarray)
        self.test.assertEqual(error.details["array"], "station")
        self.test.assertEqual(store.to_xarray(["a"])["a"].values.tolist(), [0.0, 1.0])

    # What the test watches from C++ -------------------------------------------------------------

    def one_of_each_call(self, document):
        """Calls every function of the service while another thread of the interpreter runs, which
        shows that the interpreter's lock is free during each."""
        running = True

        def tick():
            while running:
                self.service.describe()

        ticker = threading.Thread(target=tick)
        ticker.start()
        try:
            with self.service.session(self.context) as stores:
                with stores.create("a.zarr") as writer:
                    writer.create_array("a", "float64", (3,))
                    writer.write_region("a", numpy.arange(3.0))
                    reference = writer.commit()
                with stores.open(reference) as store:
                    store.read("a")
                stores.open_path(self.work("a.zarr")).close()
        finally:
            running = False
            ticker.join()

    def close_during_a_read(self, document):
        """Closes the reader on another thread while the read runs, which the test shows by the
        file `reading` in the base directory."""
        store = self.stores.open(self.published("a.zarr", {"a": (None, numpy.arange(3.0))}))
        reading = os.path.join(self.context.document["directories"]["base"], "reading")
        done = threading.Event()

        def close():
            deadline = time.monotonic() + 20
            while not os.path.exists(reading) and time.monotonic() < deadline:
                time.sleep(0.001)
            store.close()
            while not done.is_set():
                self.service.describe()  # which tells the test that this thread runs

        closer = threading.Thread(target=close)
        closer.start()
        try:
            values = store.read("a")
        finally:
            done.set()
            closer.join()
        self.test.assertEqual(values.tolist(), [0.0, 1.0, 2.0])
        self.raises(sdk.Status.INVALID_STATE, store.read, "a")

    def cancelled(self, document):
        """Each call that the host cancels raises sdk.Cancelled."""
        calls = {"open": lambda: self.stores.open({"href": "s/a.zarr"}),
                 "open_path": lambda: self.stores.open_path("a.zarr"),
                 "create": lambda: self.stores.create("a.zarr"),
                 "session": lambda: self.service.session(self.context)}
        for name, call in calls.items():
            with self.test.assertRaises(sdk.Cancelled, msg=name):
                call()

    def leave_open(self, document):
        """Leaves one of each kind of object to the end of this object."""
        self.reference = self.published("a.zarr", {"a": (None, numpy.arange(3.0))})
        self.reader = self.stores.open(self.reference)
        self.writer = self.stores.create("b.zarr")
        self.values = self.reader.read("a")

    def native_session(self):
        """The native module, the table and a native session."""
        native = _runtime.native()
        table = native.get_service("praenora.array-store", 0)[1]
        session = native.array_store_open_session(
            table, _runtime.dump_document(self.context.document).encode(), b"{}")[1]
        return native, table, session

    def nothing_is_kept(self, document):
        """A write keeps nothing of the values, and an object that is gone nothing of its type."""
        native, _, session = self.native_session()
        values = numpy.arange(3.0)
        kept = weakref.ref(values)
        reference = self.published("a.zarr", {"a": (None, values)})
        del values
        self.test.assertIsNone(kept())
        name = _runtime.dump_document(reference).encode()
        reader = native.array_store_open_store(session, name)[1]
        buffer = native.array_store_read(reader, b'{"array":"a"}')[1]
        counts = sys.getrefcount(type(reader)), sys.getrefcount(type(buffer))
        for _ in range(50):
            native.array_store_open_store(session, name)
            native.array_store_read(reader, b'{"array":"a"}')
        self.test.assertEqual((sys.getrefcount(type(reader)), sys.getrefcount(type(buffer))),
                              counts)

    def buffer_protocol(self, document):
        """What a buffer answers to each kind of request, seen from C."""
        class Buffer(ctypes.Structure):
            _fields_ = [("buf", ctypes.c_void_p), ("obj", ctypes.py_object),
                        ("len", ctypes.c_ssize_t), ("itemsize", ctypes.c_ssize_t),
                        ("readonly", ctypes.c_int), ("ndim", ctypes.c_int),
                        ("format", ctypes.c_char_p), ("shape", ctypes.POINTER(ctypes.c_ssize_t)),
                        ("strides", ctypes.POINTER(ctypes.c_ssize_t)),
                        ("suboffsets", ctypes.c_void_p), ("internal", ctypes.c_void_p)]

        python = ctypes.pythonapi
        python.PyObject_GetBuffer.argtypes = [ctypes.py_object, ctypes.POINTER(Buffer),
                                              ctypes.c_int]
        python.PyBuffer_Release.argtypes = [ctypes.POINTER(Buffer)]
        python.PyBuffer_Release.restype = None

        def ask(elements, flags):
            view = Buffer()
            python.PyObject_GetBuffer(elements, view, flags)
            try:
                return (view.len, view.itemsize, view.readonly, view.ndim, view.format,
                        view.shape[:view.ndim] if view.shape else None,
                        view.strides[:view.ndim] if view.strides else None)
            finally:
                python.PyBuffer_Release(view)

        simple, shaped, strided, form = 0, 0x8, 0x18, 0x4
        c, fortran, either = 0x38, 0x58, 0x98
        native, _, session = self.native_session()
        reference = self.published("a.zarr", {
            "matrix": (None, sample("int16", (2, 3))), "row": (None, sample("int16", (1, 3))),
            "number": (None, numpy.array(2.5))})
        reader = native.array_store_open_store(
            session, _runtime.dump_document(reference).encode())[1]
        matrix, row, number = (native.array_store_read(
            reader, _runtime.dump_document({"array": name}).encode())[1]
            for name in ("matrix", "row", "number"))
        self.test.assertEqual(ask(matrix, simple), (12, 2, 0, 2, None, None, None))
        self.test.assertEqual(ask(matrix, shaped), (12, 2, 0, 2, None, [2, 3], None))
        for flags in (strided, c, either):
            self.test.assertEqual(ask(matrix, flags | form), (12, 2, 0, 2, b"h", [2, 3], [6, 2]))
        with self.test.assertRaises(BufferError):
            ask(matrix, fortran)
        self.test.assertEqual(ask(row, fortran), (6, 2, 0, 2, None, [1, 3], [6, 2]))
        self.test.assertEqual(ask(number, strided | form), (8, 8, 0, 0, b"d", None, None))

    def misuse(self, document):
        """The native functions refuse arguments that praenora.sdk never gives them."""
        native, table, session = self.native_session()
        writer = native.array_store_create_store(session, b'{"name":"a.zarr"}')[1]
        for refused, call in (
                (TypeError, lambda: native.array_store_describe(session)),
                (TypeError, lambda: native.array_store_open_session(session, b"", b"")),
                (TypeError, lambda: native.array_store_open_store(writer, b"{}")),
                (TypeError, lambda: native.array_store_open_path(table, b"{}")),
                (TypeError, lambda: native.array_store_read(session, b"{}")),
                (TypeError, lambda: native.array_store_create_store(writer, b"{}")),
                (TypeError, lambda: native.array_store_create_store(session, "{}")),
                (TypeError, lambda: native.array_store_create_array(session, b"{}")),
                (TypeError, lambda: native.array_store_write(session, b"{}", "int8", b"")),
                (TypeError, lambda: native.array_store_write(writer, b"{}", "int8", 3)),
                (TypeError, lambda: native.array_store_commit(session)),
                (TypeError, lambda: native.array_store_close(table)),
                (TypeError, type(session)),
                (ValueError, lambda: native.array_store_write(writer, b"{}", "text", b"")),
                (ValueError, lambda: native.array_store_write(writer, b"{}", "int16", b"ab"))):
            with self.test.assertRaises(refused):
                call()
        # An object of another kind is named by its kind.
        with self.test.assertRaisesRegex(TypeError, "needs a session .*, not a writer$"):
            native.array_store_create_store(writer, b"{}")
        with self.test.assertRaisesRegex(TypeError, "needs a reader .*, not bytes$"):
            native.array_store_read(b"", b"{}")
