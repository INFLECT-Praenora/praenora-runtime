"""Tests of the in-memory stores of praenora.sdk's test kit, testing.MemoryStores. Unlike
test_sdk.py, they need numpy and xarray, so CMake runs them with the Python environment's
interpreter only (tests/python_sdk/CMakeLists.txt), as

    python -I -B test_array_store.py -v

The first class runs the checks that the providers of praenora.array-store@0 pass in the contract
tests (core_fixtures.arrays), so that a module meets the same service in its unit tests."""

import os
import sys
import unittest

sys.path.insert(0, os.environ["PRAENORA_SDK_PYTHON_DIR"])
sys.path.insert(0, os.environ["PRAENORA_PYTHON_CORE_FIXTURES_DIR"])

import numpy  # noqa: E402
from core_fixtures.arrays import Arrays  # noqa: E402
from praenora import sdk  # noqa: E402
from praenora.sdk import testing  # noqa: E402

ARRAY_STORE = "praenora.array-store"
KEY = "praenora.array-store@0"


def host_of(stores):
    return sdk.Host(testing.FakeHost(services={KEY: stores}))


class ArraysInMemory(Arrays):
    """The checks with in-memory stores, which have no files."""

    def __init__(self, stores):
        root = os.path.abspath(os.sep)
        work_root = os.path.join(root, "run", "work")
        self.memory = stores
        super().__init__({"step": "s", "directories": {
            "base": root, "work": os.path.join(work_root, "s"), "work_root": work_root}},
            host_of(stores))

    def stored(self):
        return [href.partition("/")[2] for href in self.memory.hrefs]

    def path_of(self, reference):
        self.memory.paths["fields.zarr"] = {"href": reference["href"]}
        return "fields.zarr"


class ServiceChecksTest(unittest.TestCase):
    """The checks of the providers."""


def add_checks():
    of_files = {"datasets_of_zarr_python", "fill_value_attributes", "arrays_that_cannot_be_read",
                "datasets_that_are_loaded"}
    of_native = {"one_of_each_call", "close_during_a_read", "cancelled", "leave_open", "misuse",
                 "nothing_is_kept", "buffer_protocol"}
    helpers = {"published", "raises", "work", "stored", "path_of", "collect", "dataset",
               "published_without_digest", "to_zarr", "native_session"}
    for name in vars(Arrays):
        if name[0] != "_" and name not in of_files | of_native | helpers:
            def check(self, name=name):
                getattr(ArraysInMemory(testing.MemoryStores()), name)(None)

            setattr(ServiceChecksTest, "test_" + name, check)


add_checks()


class Anomaly(sdk.Module):
    """The module of the module developer guide."""

    def __init__(self, context):
        super().__init__(context)
        self.stores = context.host.get_service(ARRAY_STORE, 0).session(context)

    def invoke(self, document):
        fields = document["inputs"]["fields"]["data"]
        with self.stores.open(fields["store"]) as source:
            field = source.read("concentration")
        with self.stores.create("mean-%d.zarr" % document["tick"]) as result:
            result.write("mean", field.mean(axis=0), ("cell",), {"units": "mM"})
            reference = result.commit()
        return {"outputs": {"summary": {"data": {"store": reference}}}}


class MemoryStoresTest(unittest.TestCase):
    def setUp(self):
        self.stores = testing.MemoryStores()
        self.session = self.stores.session()

    def assert_error(self, code, call, *arguments, **options):
        with self.assertRaises(sdk.Error) as caught:
            call(*arguments, **options)
        error = caught.exception
        self.assertEqual(error.code, code, error)
        self.assertEqual(error.details["service"], ARRAY_STORE)
        return error

    def assert_pointer(self, pointer, call, *arguments, **options):
        error = self.assert_error(sdk.Status.INVALID_ARGUMENT, call, *arguments, **options)
        self.assertEqual(error.details.get("pointer"), pointer, error)

    def published(self, name="a.zarr", **options):
        with self.session.create(name, **options) as store:
            store.write("a", numpy.arange(6.0).reshape(2, 3))
            return store.commit()

    # What a module's tests do -------------------------------------------------------------------

    def test_a_module(self):
        """The test gives the module a store and reads the one that it published."""
        field = numpy.array([[1.0, 2.0], [3.0, 6.0]])
        with self.session.create("fields.zarr") as store:
            store.write("concentration", field, ("time", "cell"))
            fields = store.commit()
        self.assertEqual(fields["href"], "inputs/fields.zarr")
        host = testing.FakeHost(services={KEY: self.stores})
        driver = testing.ModuleDriver(Anomaly, step="analysis", host=host)
        driver.create()
        driver.initialize()
        for tick in range(2):
            output = driver.invoke({"fields": {"store": fields}}, tick)["outputs"]["summary"]
            reference = output["data"]["store"]
            self.assertEqual(reference["href"], "analysis/mean-%d.zarr" % tick)
            with self.session.open(reference) as store:
                self.assertEqual(store.read("mean").tolist(), [2.0, 4.0])
                self.assertEqual(store.info["arrays"]["mean"]["attributes"], {"units": "mM"})
        self.assertEqual(self.stores.hrefs,
                         ["analysis/mean-0.zarr", "analysis/mean-1.zarr", "inputs/fields.zarr"])
        self.assertEqual(os.listdir(driver.directories["work"]), [])
        # The same tick again: the name of its store is taken, as in a run.
        error = self.assert_error(sdk.Status.INVALID_STATE, driver.invoke,
                                  {"fields": {"store": fields}}, 1)
        self.assertEqual(error.details["reason"], "exists")

    def test_the_service_of_a_fake_host(self):
        host = host_of(self.stores)
        self.assertIsInstance(host.get_service(ARRAY_STORE, 0), sdk.ArrayStore)
        self.assertIsNone(host.get_service("praenora.sim-core", 0))
        self.assertIsNone(sdk.Host(testing.FakeHost()).get_service(ARRAY_STORE, 0))
        for other in ({}, object(), testing.MemoryStores):
            with self.assertRaises(TypeError) as caught:
                testing.FakeHost(services={KEY: other})
            self.assertIn("MemoryStores", str(caught.exception))

    def test_describe(self):
        description = host_of(self.stores).get_service(ARRAY_STORE, 0).describe()
        self.assertEqual(description["service"], ARRAY_STORE)
        self.assertEqual(description["version"], {"major": 0, "minor": 0})
        self.assertEqual(description["engine"]["name"], "memory")
        self.assertEqual(description["compressions"], ["gzip", "none", "zstd"])
        self.assertIs(description["sharding"], True)

    def test_paths(self):
        """open_path() finds what the test put in paths, by the path as the module gives it."""
        reference = self.published()
        self.assert_error(sdk.Status.NOT_FOUND, self.session.open_path, "data/a.zarr")
        self.stores.paths["data/a.zarr"] = reference
        with self.session.open_path("data/a.zarr", reference["directory_sha256"]) as store:
            self.assertEqual(store.read("a").shape, (2, 3))
        self.assertEqual(self.assert_error(sdk.Status.DATA_INVALID, self.session.open_path,
                                           "data/a.zarr", "0" * 64).details["reason"], "digest")
        self.assert_pointer("/path", self.session.open_path, "")
        self.assert_pointer("/path", self.session.open_path, "a\0b")
        self.assert_pointer("/path", self.session.open_path, 5)
        self.assert_pointer("/directory_sha256", self.session.open_path, "a", "00")

    # What the stores hold -----------------------------------------------------------------------

    def test_stores_do_not_share_memory(self):
        """What a module does with its arrays later changes no store."""
        values = numpy.arange(3.0)
        with self.session.create("a.zarr", {"x": [1]}) as store:
            store.write("a", values)
            values[:] = 0
            reference = store.commit()
        with self.session.open(reference) as store:
            store.read("a")[:] = -1
            store.info["attributes"]["x"].append(2)
            self.assertEqual(store.read("a").tolist(), [0.0, 1.0, 2.0])
        self.assertEqual(self.session.open(reference).info["attributes"], {"x": [1]})

    def test_the_digest(self):
        """The digest changes with what a store holds, and only with it."""
        def digest(name, dtype="float64", dimensions=("x",), attributes=None, group=None,
                   **options):
            with self.session.create(name, group) as store:
                store.write("a", numpy.arange(4).astype(dtype), dimensions, attributes, **options)
                return store.commit()["directory_sha256"]

        same = [digest("a"), digest("b"), digest("c", chunks=(4,)),
                digest("p", compression={"name": "zstd"}),
                digest("q", compression={"name": "zstd", "level": 1})]
        self.assertEqual(len(set(same)), 1)
        self.assertRegex(same[0], "^[0-9a-f]{64}$")
        others = [digest("d", "float32"), digest("e", dimensions=("y",)), digest("f", chunks=(2,)),
                  digest("g", attributes={"units": "mM"}), digest("h", group={"title": "t"}),
                  digest("i", compression={"name": "none"}), digest("j", chunks=(2,), shards=(4,)),
                  digest("k", fill_value=1.0)]
        self.assertEqual(len({*same, *others}), 9)
        with self.session.create("l") as store:
            store.create_array("a", "float64", (4,), ("x",))
            store.write_region("a", numpy.arange(2, 4.0), (2,))
            store.write_region("a", numpy.arange(2.0))
            self.assertEqual(store.commit()["directory_sha256"], same[0])
        with self.session.create("m") as store:
            store.write("a", numpy.array([0.0, 1.0, 2.0, 4.0]), ("x",))
            self.assertNotEqual(store.commit()["directory_sha256"], same[0])
        # The place of a chunk counts, the order in which the chunks were written does not.
        placed = []
        for name, writes in (("r", (0, 2)), ("s", (2, 0)), ("t", (0,)), ("u", (2,))):
            with self.session.create(name) as store:
                store.create_array("a", "float64", (4,), chunks=(2,))
                for first in writes:
                    store.write_region("a", numpy.array([1.0, 2.0]), (first,))
                placed.append(store.commit()["directory_sha256"])
        self.assertEqual(placed[0], placed[1])
        self.assertEqual(len(set(placed)), 3)
        # A provider keeps no file of a chunk that holds the fill value alone, whether that was
        # written or not, and does not see in which order arrays were made.
        fills = set()
        for name, arrays, written in (("n", "abc", False), ("o", "cba", True)):
            with self.session.create(name) as store:
                for array in arrays:
                    store.create_array(array, "float64", (4,), chunks=(2,))
                    if written:
                        store.write_region(array, numpy.full(4, numpy.nan))
                store.write_region("b", numpy.ones(1))
                fills.add(store.commit()["directory_sha256"])
        self.assertEqual(len(fills), 1)

    def test_info(self):
        """The info of a store is that of the service, the defaults of chunks included."""
        with self.session.create("a.zarr") as store:
            store.create_array("z", "float64", (3000, 1000), (None, None))
            store.create_array("b", "int8", (0, 3), ("x", None), {"n": 1}, chunks=(2, 1),
                               shards=(4, 3))
            store.create_array("odd", "float64", (3001, 1000))
            reference = store.commit()
        info = self.session.open(reference).info
        self.assertEqual(info, {"attributes": {}, "arrays": {
            "b": {"attributes": {"n": 1}, "chunks": [2, 1], "dimensions": ["x", None],
                  "dtype": "int8", "shape": [0, 3], "shards": [4, 3]},
            "odd": {"attributes": {}, "chunks": [751, 1000], "dimensions": None,
                    "dtype": "float64", "shape": [3001, 1000], "shards": None},
            "z": {"attributes": {}, "chunks": [750, 1000], "dimensions": None,
                  "dtype": "float64", "shape": [3000, 1000], "shards": None}}})
        self.assertEqual(list(info["arrays"]), ["b", "odd", "z"])

    # What is refused ----------------------------------------------------------------------------

    def test_references(self):
        self.published()
        for href in ("", "/inputs/a.zarr", "../a.zarr", "inputs/../inputs/a.zarr", "data:,a",
                     "inputs/.a.zarr", 3):
            self.assert_pointer("/href", self.session.open, {"href": href})
        self.assert_pointer("/href", self.session.open, {})
        self.assert_pointer("/path", self.session.open, {"href": "inputs/a.zarr", "path": "/a"})
        self.assert_pointer("", self.session.open, "inputs/a.zarr")
        for digest in ("0" * 63, "A" * 64, None):
            self.assert_pointer("/directory_sha256", self.session.open,
                                {"href": "inputs/a.zarr", "directory_sha256": digest})
        error = self.assert_error(sdk.Status.NOT_FOUND, self.session.open,
                                  {"href": "inputs/b.zarr"})
        self.assertEqual(error.details["store"], "inputs/b.zarr")
        error = self.assert_error(sdk.Status.DATA_INVALID, self.session.open,
                                  {"href": "inputs/a.zarr", "directory_sha256": "0" * 64})
        self.assertEqual((error.details["reason"], error.details["expected_sha256"]),
                         ("digest", "0" * 64))

    def test_names(self):
        for name in ("", "a/b", ".a", "a.", "a b", "é", "x" * 129, "nul", "COM1.zarr",
                     "a.__LOCK", 3):
            self.assert_pointer("/name", self.session.create, name)
        for name in ("__a", "Zarr.json", "a/b"):
            with self.session.create("b.zarr") as store:
                self.assert_pointer("/name", store.create_array, name, "int8", ())
        with self.session.create("b.zarr") as store:
            store.create_array("a", "int8", ())
            self.assert_pointer("/name", store.create_array, "A", "int8", ())
        for name in ("__a", "zarr.json", "com0", "nul-1"):
            self.session.create(name).close()

    def test_arrays_that_are_refused(self):
        big = 1 << 40
        for pointer, arguments, options in (
                ("/dtype", ("float80", (2,)), {}),
                ("/shape", ("int8", (1,) * 33), {}),
                ("/shape", ("int64", (big, big)), {}),
                ("/shape", ("int8", (0, (1 << 60) + 1)), {}),
                ("/shape/1", ("int8", (2, -1)), {}),
                ("/dimensions", ("int8", (2,), ("x", "y")), {}),
                ("/dimensions/0", ("int8", (2,), (3,)), {}),
                ("/attributes", ("int8", (2,), None, [1]), {}),
                ("/chunks", ("int8", (2,)), {"chunks": (1, 1)}),
                ("/chunks", ("int8", (2,)), {"chunks": ()}),
                ("/chunks/0", ("int8", (2,)), {"chunks": (0,)}),
                ("/shards/0", ("int8", (2,)), {"chunks": (2,), "shards": (0,)}),
                ("/shards", ("int8", (2,)), {"shards": (2,)}),
                ("/shards/0", ("int8", (2,)), {"chunks": (2,), "shards": (3,)}),
                ("/shards", ("int8", (1,) * 32), {"chunks": (1,) * 32, "shards": (1,) * 32}),
                ("/compression", ("int8", (2,)), {"compression": "zstd"}),
                ("/compression/name", ("int8", (2,)), {"compression": {}}),
                ("/compression/name", ("int8", (2,)), {"compression": {"name": "lz4"}}),
                ("/compression/level", ("int8", (2,)), {"compression": {"name": "none",
                                                                        "level": 1}}),
                ("/compression/level", ("int8", (2,)), {"compression": {"name": "gzip",
                                                                        "level": 10}}),
                ("/compression/level", ("int8", (2,)), {"compression": {"name": "zstd",
                                                                        "level": 23}}),
                ("/compression/speed", ("int8", (2,)), {"compression": {"name": "zstd",
                                                                        "speed": 1}}),
                ("/fill_value", ("int8", (2,)), {"fill_value": 128}),
                ("/fill_value", ("int8", (2,)), {"fill_value": 1.0}),
                ("/fill_value", ("int8", (2,)), {"fill_value": True}),
                ("/fill_value", ("uint8", (2,)), {"fill_value": -1}),
                ("/fill_value", ("bool", (2,)), {"fill_value": 1}),
                ("/fill_value", ("float32", (2,)), {"fill_value": 1e39}),
                ("/fill_value", ("float32", (2,)), {"fill_value": 2 ** 200}),
                ("/fill_value", ("uint64", (2,)), {"fill_value": 2 ** 64}),
                ("/fill_value", ("float64", (2,)), {"fill_value": "nan"}),
                ("/fill_value", ("float64", (2,)), {"fill_value": True}),
                ("/fill_value", ("complex64", (2,)), {"fill_value": 1.0})):
            with self.subTest(pointer, arguments=arguments, options=options):
                with self.session.create("a.zarr") as store:
                    self.assert_pointer(pointer, store.create_array, "a", *arguments, **options)
        for options in ({}, {"chunks": (1,), "shards": (1 << 28,)}):
            with self.session.create("a.zarr") as store:
                chunks = {"chunks": (1 << 28,), **options}
                error = self.assert_error(sdk.Status.RESOURCE_EXHAUSTED, store.create_array, "a",
                                          "int8", (1 << 28,), **chunks)
                self.assertEqual(error.details["limit"], "chunk")
        self.assertEqual(self.stores.hrefs, [])

    def test_the_limits(self):
        """What lies at a limit of the service is taken, and what is one beyond is not."""
        exhausted, invalid = sdk.Status.RESOURCE_EXHAUSTED, sdk.Status.INVALID_ARGUMENT
        chunk, many, size = 128 << 20, 1 << 20, 1 << 60
        for code, at, beyond in (
                (exhausted, {"shape": (1,), "chunks": (chunk,)},
                 {"shape": (1,), "chunks": (chunk + 1,)}),
                (exhausted, {"shape": (1,), "chunks": (chunk // 2,), "shards": (chunk,)},
                 {"shape": (1,), "chunks": (chunk // 2,), "shards": (chunk // 2 * 3,)}),
                (exhausted, {"shape": (1,), "chunks": (1,), "shards": (many,)},
                 {"shape": (1,), "chunks": (1,), "shards": (many + 1,)}),
                (invalid, {"shape": (size,)}, {"shape": (size + 1,)}),
                (invalid, {"shape": (1,) * 32}, {"shape": (1,) * 33})):
            with self.session.create("a.zarr") as store:
                store.create_array("a", "int8", **at)
                self.assert_error(code, store.create_array, "b", "int8", **beyond)
        with self.session.create("a.zarr") as store:
            store.create_array("a", "int8", (many + 1,), chunks=(1,), fill_value=1)
            store.write_region("a", numpy.zeros(2, "int8"), (many - 1,))
            reference = store.commit()
        with self.session.open(reference) as store:
            self.assertEqual(store.read("a", shape=(many,)).sum(), many - 1)
            self.assert_error(exhausted, store.read, "a")
        self.assertEqual(self.stores.session("s").create("n" * 128).commit()["href"],
                         "s/" + "n" * 128)

    def test_what_memory_does_not_hold(self):
        """An allocation that fails is the error of a provider."""
        service = host_of(self.stores).get_service(ARRAY_STORE, 0)
        root = os.path.abspath(os.sep)
        session = service.session(sdk.CreateContext(host_of(self.stores), {"directories": {
            "base": root, "work": os.path.join(root, "work", "s"),
            "work_root": os.path.join(root, "work")}}), max_buffer_bytes=1 << 62)
        with session.create("a.zarr") as store:
            store.create_array("a", "float64", (1 << 44,), chunks=(1 << 24,))
            reference = store.commit()
        error = self.assert_error(sdk.Status.RESOURCE_EXHAUSTED, session.open(reference).read, "a")
        self.assertNotIn("limit", error.details)

    def test_regions_that_are_refused(self):
        reference = self.published()
        with self.session.open(reference) as store:
            for pointer, origin, shape in (
                    ("/origin", (0,), None), ("/origin/1", (0, 4), None),
                    ("/origin/0", (-1, 0), None), ("/shape", None, (1,)),
                    ("/shape/1", (0, 1), (1, 3))):
                self.assert_pointer(pointer, store.read, "a", origin, shape)
            self.assertEqual(store.read("a", (2, 3)).shape, (0, 0))
            error = self.assert_error(sdk.Status.NOT_FOUND, store.read, "b")
            self.assertEqual((error.details["store"], error.details["array"]),
                             ("inputs/a.zarr", "b"))
        for reason, name, values, origin in (
                ("dtype", "a", numpy.zeros((2, 3), "float32"), None),
                ("rank", "a", numpy.zeros(3), None),
                (None, "a", numpy.zeros((2, 3)), (0, 1)),
                (None, "a", numpy.zeros((2, 4)), None)):
            with self.session.create("b.zarr") as store:
                store.create_array("a", "float64", (2, 3))
                error = self.assert_error(sdk.Status.INVALID_ARGUMENT, store.write_region, name,
                                          values, origin)
                self.assertEqual(error.details.get("member"), reason)
                self.assertEqual(error.details.get("pointer"), None if reason else "/origin")
                self.assertEqual(error.details["array"], "a")
        with self.session.create("b.zarr") as store:
            self.assert_error(sdk.Status.NOT_FOUND, store.write_region, "a", numpy.zeros(2))

    def test_states_of_a_writer(self):
        """A failed call spoils the store, a committed one takes nothing more, and a name is taken
        by the first that publishes it."""
        with self.session.create("a.zarr") as first, self.session.create("a.zarr") as second:
            first.write("a", numpy.arange(3.0))
            first.commit()
            error = self.assert_error(sdk.Status.INVALID_STATE, first.write, "b",
                                      numpy.arange(3.0))
            self.assertEqual(error.details["reason"], "committed")
            error = self.assert_error(sdk.Status.INVALID_STATE, second.commit)
            self.assertEqual(error.details["reason"], "exists")
            error = self.assert_error(sdk.Status.INVALID_STATE, second.commit)
            self.assertEqual(error.details["reason"], "spoiled")
        error = self.assert_error(sdk.Status.INVALID_STATE, self.session.create, "a.zarr")
        self.assertEqual((error.details["reason"], error.details["store"]), ("exists", "a.zarr"))
        # Another step has names of its own.
        self.stores.session("other").create("a.zarr").commit()
        self.assertEqual(self.stores.hrefs, ["inputs/a.zarr", "other/a.zarr"])

    def test_sessions(self):
        service = host_of(self.stores).get_service(ARRAY_STORE, 0)

        def session(directories, **options):
            document = {"directories": directories}
            return service.session(sdk.CreateContext(host_of(self.stores), document), **options)

        root = os.path.abspath(os.sep)
        good = {"base": root, "work": os.path.join(root, "work", "a", "b"),
                "work_root": os.path.join(root, "work")}
        self.assertEqual(session(good).create("s").commit()["href"], "a/b/s")
        for pointer, change in (("/directories/base", {"base": "x"}),
                                ("/directories/work_root", {"work_root": 3}),
                                ("/directories/work", {"work": good["work_root"]}),
                                ("/directories/work", {"work": root})):
            self.assert_pointer(pointer, session, {**good, **change})
        self.assert_pointer("/directories", session, 3)
        self.assert_pointer("/directories/work", session, {"base": root})
        for name, value in (("concurrency", 257), ("concurrency", 1.0), ("concurrency", True),
                            ("max_buffer_bytes", 0)):
            self.assert_pointer("/options/" + name, session, good, **{name: value})
        with session(good, max_buffer_bytes=16) as small, small.create("two") as store:
            store.write("a", numpy.arange(3.0))
            reader = small.open(store.commit())
            self.assertEqual(reader.read("a", shape=(2,)).tolist(), [0.0, 1.0])
            error = self.assert_error(sdk.Status.RESOURCE_EXHAUSTED, reader.read, "a")
            self.assertEqual((error.details["limit"], error.details["size"],
                              error.details["maximum"]), ("buffer", 24, 16))


if __name__ == "__main__":
    unittest.main()
