"""Tests of praenora.sdk, the pure-Python package of Python modules.

The package is imported from the directory that PRAENORA_SDK_PYTHON_DIR names (the interpreter runs
isolated, which ignores PYTHONPATH), and status.h is read from PRAENORA_STATUS_HEADER.
"""

import gc
import hashlib
import json
import multiprocessing
import os
import pathlib
import pickle
import re
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.environ["PRAENORA_SDK_PYTHON_DIR"])

from praenora import sdk  # noqa: E402
from praenora.sdk import _adapter, _href, _runtime, testing  # noqa: E402


class Gain(sdk.Module):
    """A module of the tests: scales the inputs by a parameter."""

    created = []

    def __init__(self, context):
        super().__init__(context)
        self.gain = context.document["parameters"]["gain"]
        self.seed = None
        self.finalized = False
        Gain.created.append(self)

    def initialize(self, document):
        self.seed = document["run"]["seed"]

    def invoke(self, document):
        host = self.context.host
        host.log(sdk.LogLevel.INFO, "invoked")
        return {"outputs": {"y": self.gain * document["inputs"]["x"]["data"]}, "seed": self.seed,
                "document": document}

    def finalize(self):
        self.finalized = True

    @classmethod
    def self_test(cls, host):
        return {"passed": True, "checks": []}


class NeedsParameters(sdk.Module):
    """A module whose constructor cannot run without a create document."""

    def __init__(self, context):
        super().__init__(context)
        self.value = context.document["parameters"]["required"]

    @classmethod
    def self_test(cls, host):
        host.log(sdk.LogLevel.INFO, "self test")
        return {"passed": True, "checks": [{"name": "host", "passed": True}]}


class Poller(sdk.Module):
    def invoke(self, document):
        polls = 0
        while not self.context.host.cancel_requested():
            polls += 1
            if polls > 100:
                raise AssertionError("cancellation never arrived")
        raise sdk.Cancelled()


class ParameterError(sdk.Error):
    """An error class of a module: another constructor signature and an extra attribute."""

    def __init__(self, name):
        super().__init__(sdk.Status.INVALID_ARGUMENT, "bad parameter " + name, {"name": name})
        self.name = name


def raise_parameter_error(name):
    raise ParameterError(name)


def raise_cancelled(_):
    raise sdk.Cancelled("stop", {"why": 1})


class NotAModule:
    def __init__(self, context):
        pass


class Opaque:
    """A value that JSON cannot hold, as numpy's integers and arrays cannot be held either."""


class Returns(sdk.Module):
    """A module of the tests whose invoke returns the value that the parameter "make" names, and
    whose diagnostics returns None."""

    VALUES = {
        "opaque": lambda: Opaque(),
        "nan": lambda: float("nan"),
        "tuple": lambda: (1, 2),
        "large": lambda: "x" * (17 << 20),
    }

    def invoke(self, document):
        make = self.context.document["parameters"]["make"]
        return {"outputs": {"y": {"data": self.VALUES[make]()}}}

    def diagnostics(self):
        return None


class AdapterTest(unittest.TestCase):
    def test_create_and_invoke(self):
        create = {"parameters": {"gain": 3}, "step": "s"}
        adapter = _adapter.create({"class": __name__ + ":Gain", "create": create})
        adapter.initialize({"run": {"seed": 7}})
        document = {"inputs": {"x": {"data": 2}}}
        result = adapter.invoke(document)
        self.assertEqual(result["outputs"], {"y": 6})
        self.assertEqual(result["seed"], 7)
        self.assertEqual(adapter.diagnostics(), {})
        self.assertEqual(adapter.self_test(None), {"passed": True, "checks": []})
        self.assertIsNone(adapter.finalize())
        self.assertTrue(Gain.created[-1].finalized)

    def test_class_not_a_module_refused(self):
        with self.assertRaises(TypeError) as caught:
            _adapter.create({"class": __name__ + ":NotAModule", "create": {}})
        self.assertIn("NotAModule", str(caught.exception))

    def test_class_missing_refused(self):
        with self.assertRaises(AttributeError):
            _adapter.create({"class": __name__ + ":Absent", "create": {}})
        with self.assertRaises(ValueError):
            _adapter.create({"class": "no-colon", "create": {}})

    def test_class_only_adapter_serves_self_test(self):
        for args in ({"class": __name__ + ":NeedsParameters"},
                     {"class": __name__ + ":NeedsParameters", "create": None}):
            adapter = _adapter.create(args)
            result = adapter.self_test(None)
            self.assertEqual(result["passed"], True)
            with self.assertRaises(sdk.Error) as caught:
                adapter.invoke({})
            self.assertEqual(caught.exception.code, sdk.Status.INVALID_STATE)
        # The same class refuses to be constructed without parameters.
        with self.assertRaises(KeyError):
            _adapter.create({"class": __name__ + ":NeedsParameters", "create": {}})

    def test_class_method_is_the_runtimes_entry(self):
        # The runtime creates the adapter through the class: Class._praenora_adapter(args).
        create = {"parameters": {"gain": 5}, "step": "s"}
        adapter = Gain._praenora_adapter({"create": create})
        self.assertIsInstance(adapter, _adapter.Adapter)
        adapter.initialize({"run": {"seed": 3}})
        self.assertEqual(adapter.invoke({"inputs": {"x": {"data": 2}}})["outputs"], {"y": 10})
        self.assertIs(Gain.created[-1].context.document, create)
        # Without a create document (null, absent, or no arguments at all) it is class-only.
        for args in ({"create": None}, {}, None):
            adapter = NeedsParameters._praenora_adapter(args)
            self.assertEqual(adapter.self_test(None)["passed"], True)
            with self.assertRaises(sdk.Error) as caught:
                adapter.invoke({})
            self.assertEqual(caught.exception.code, sdk.Status.INVALID_STATE)
        # A class that does not derive from Module has no such entry.
        self.assertFalse(hasattr(NotAModule, "_praenora_adapter"))

    def test_self_test_needs_a_class_method(self):
        adapter = _adapter.create({"class": __name__ + ":Poller", "create": {}})
        with self.assertRaises(sdk.Error) as caught:
            adapter.self_test(None)
        self.assertEqual(caught.exception.code, sdk.Status.UNSUPPORTED)


class TestingTest(unittest.TestCase):
    def test_driver_runs_module(self):
        driver = testing.ModuleDriver(Gain, {"gain": 4}, step="est", seed=11)
        driver.create()
        driver.initialize()
        result = driver.invoke({"x": 5}, tick=2)
        self.assertEqual(result["outputs"]["y"], 20)
        self.assertEqual(result["seed"], 11)
        # The documents have the shape of protocol.md.
        invocation = result["document"]
        self.assertEqual(invocation["tick"], 2)
        self.assertEqual(invocation["logical_time"], 3.0)
        self.assertEqual(invocation["step"], "est")
        envelope = invocation["inputs"]["x"]
        self.assertEqual(envelope["data"], 5)
        self.assertEqual(envelope["source"], "inputs.x")
        self.assertEqual(envelope["tick"], 2)
        for field in ("pmp_version", "id", "type", "type_version", "logical_time"):
            self.assertIn(field, envelope)
        create = driver.module.context.document
        for field in ("pmp_version", "step", "capability", "module", "parameters", "directories"):
            self.assertIn(field, create)
        self.assertEqual(driver.initialize_document["time"],
                         {"unit": "1", "start": 0.0, "period": 1.0})
        self.assertEqual(driver.initialize_document["run"]["seed"], 11)
        self.assertIn("pmp_version", driver.initialize_document)
        driver.finalize()
        self.assertTrue(driver.module.finalized)
        self.assertIn((sdk.LogLevel.INFO, "invoked"), driver.host.logs)

    def test_cancel_after(self):
        host = testing.FakeHost(cancel_after=3)
        self.assertEqual([host.cancel_requested() for _ in range(5)],
                         [False, False, False, True, True])
        driver = testing.ModuleDriver(Poller, {}, host=host)
        driver.create()
        driver.initialize()
        with self.assertRaises(sdk.Cancelled) as caught:
            driver.invoke({})
        self.assertEqual(caught.exception.code, sdk.Status.CANCELLED)

    def test_fake_host_logs_and_levels(self):
        host = testing.FakeHost()
        host.log(sdk.LogLevel.WARN, "careful")
        self.assertEqual(host.logs, [(sdk.LogLevel.WARN, "careful")])
        self.assertTrue(host.log_enabled(sdk.LogLevel.TRACE))
        self.assertFalse(host.cancel_requested())

    def test_testing_needs_no_runtime(self):
        self.assertIsNone(_runtime.native())
        self.assertEqual(type(_runtime.backend()).__name__, "_NullBackend")
        self.assertIsNone(_runtime.current_host())

    def test_driver_creates_through_the_runtimes_entry(self):
        # The runtime creates a module with the class method Module._praenora_adapter: a class
        # that does not derive from Module fails in the kit as in the runtime.
        with self.assertRaises(AttributeError) as caught:
            testing.ModuleDriver(NotAModule).create()
        self.assertIn("_praenora_adapter", str(caught.exception))
        driver = testing.ModuleDriver(Gain, {"gain": 2})
        self.assertIsNone(driver.module)
        module = driver.create()
        self.assertIsInstance(module, Gain)
        self.assertIs(driver.module, module)
        self.assertIsInstance(driver.adapter, _adapter.Adapter)

    def test_results_are_written_as_json(self):
        # What the runtime cannot write as JSON fails as it fails there: INVALID_ARGUMENT, with
        # the runtime's message; above 16 MiB, RESOURCE_EXHAUSTED.
        for make, raised in (("opaque", "TypeError: "), ("nan", "ValueError: ")):
            driver = testing.ModuleDriver(Returns, {"make": make})
            driver.create()
            driver.initialize()
            with self.assertRaises(sdk.Error) as caught:
                driver.invoke({})
            self.assertEqual(caught.exception.code, sdk.Status.INVALID_ARGUMENT, make)
            self.assertTrue(str(caught.exception).startswith(
                "the result of invoke is not a JSON document: " + raised), caught.exception)
        driver = testing.ModuleDriver(Returns, {"make": "large"})
        driver.create()
        with self.assertRaises(sdk.Error) as caught:
            driver.invoke({})
        self.assertEqual(caught.exception.code, sdk.Status.RESOURCE_EXHAUSTED)
        self.assertIn("16 MiB", str(caught.exception))
        # What JSON holds differently comes back as the runtime reads it: a tuple as a list.
        driver = testing.ModuleDriver(Returns, {"make": "tuple"})
        driver.create()
        self.assertEqual(driver.invoke({}), {"outputs": {"y": {"data": [1, 2]}}})

    def test_documents_are_written_as_json(self):
        # The module reads what the runtime would send: the documents written as JSON and read
        # back (a tuple becomes a list); a value that JSON cannot hold is refused.
        driver = testing.ModuleDriver(Gain, {"gain": 1})
        driver.create()
        driver.initialize()
        result = driver.invoke({"x": (1, 2)})
        self.assertEqual(result["document"]["inputs"]["x"]["data"], [1, 2])
        with self.assertRaises(TypeError):
            driver.invoke({"x": Opaque()})
        with self.assertRaises(TypeError):
            testing.ModuleDriver(Gain, {"gain": Opaque()}).create()

    def test_diagnostics_and_self_test(self):
        driver = testing.ModuleDriver(Returns, {"make": "tuple"})
        driver.create()
        self.assertEqual(driver.diagnostics(), {})  # None, as the runtime reports it
        # The self test runs as the runtime runs it: the class method self_test(host) of a
        # class-only adapter, which constructs no instance; its records go to the kit's host.
        driver = testing.ModuleDriver(NeedsParameters)
        report = driver.self_test()
        self.assertEqual(report, {"passed": True, "checks": [{"name": "host", "passed": True}]})
        self.assertIsNone(driver.module)
        self.assertIn((sdk.LogLevel.INFO, "self test"), driver.logs)
        with self.assertRaises(sdk.Error) as caught:
            testing.ModuleDriver(Poller).self_test()
        self.assertEqual(caught.exception.code, sdk.Status.UNSUPPORTED)


class KeepsDirectories(sdk.Module):
    """A module of the tests that keeps the directories of its create document."""

    def __init__(self, context):
        super().__init__(context)
        self.directories = context.document["directories"]


class DriverDirectoriesTest(unittest.TestCase):
    def test_create_document_has_directories(self):
        driver = testing.ModuleDriver(KeepsDirectories, step="a")
        module = driver.create()
        directories = module.directories
        self.assertEqual(set(directories), {"base", "work", "work_root"})
        self.assertEqual(directories["base"], os.getcwd())
        self.assertEqual(directories["work"], os.path.join(directories["work_root"], "a"))
        self.assertTrue(os.path.isabs(directories["work_root"]))
        self.assertTrue(os.path.isdir(directories["work"]))
        self.assertEqual(directories, driver.directories)
        self.assertEqual(driver.create_document()["directories"], directories)

    def test_directories_before_create_agree_with_the_create_document(self):
        driver = testing.ModuleDriver(KeepsDirectories)
        directories = driver.directories
        self.assertEqual(driver.create_document()["directories"], directories)
        self.assertEqual(driver.create().directories, directories)
        self.assertEqual(directories["work"], os.path.join(directories["work_root"], "s"))

    def test_the_work_root_lasts_as_long_as_the_driver(self):
        driver = testing.ModuleDriver(KeepsDirectories)
        work_root = driver.create().directories["work_root"]
        self.assertTrue(os.path.basename(work_root).startswith("praenora-driver-"))
        self.assertTrue(os.path.isdir(work_root))
        driver.create()
        self.assertTrue(os.path.isdir(work_root))
        self.assertEqual(driver.directories["work_root"], work_root)
        del driver
        gc.collect()
        self.assertFalse(os.path.exists(work_root))

    def test_given_directories_are_used(self):
        parent = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, parent, True)
        work_root = os.path.join(parent, "missing")
        given = {"base": "/b", "work": os.path.join(work_root, "s"), "work_root": work_root}
        driver = testing.ModuleDriver(KeepsDirectories, directories=given)
        self.assertEqual(driver.create().directories, given)
        self.assertEqual(driver.directories, given)
        self.assertFalse(os.path.exists(work_root))


class RuntimeHooksTest(unittest.TestCase):
    def test_enter_and_exit_call_nest(self):
        first, second = testing.FakeHost(), testing.FakeHost()
        _runtime.enter_call(first)
        _runtime.enter_call(second)
        self.assertIs(_runtime.current_host(), second)
        _runtime.exit_call()
        self.assertIs(_runtime.current_host(), first)
        _runtime.exit_call()
        self.assertIsNone(_runtime.current_host())


class FakeNative:
    """Stands for the core's native module: keeps the records it is given."""

    def __init__(self):
        self.records = []

    def log(self, level, message):
        self.records.append((level, message))

    def log_enabled(self, level):
        return level >= sdk.LogLevel.DEBUG

    def cancel_requested(self):
        return False


class CoreHooksTest(unittest.TestCase):
    """The parts of praenora.sdk._runtime that the core installs, run with a fake native module
    and without replacing this process's own streams."""

    def setUp(self):
        self.native = FakeNative()
        self.saved = _runtime._native
        _runtime._native = self.native

    def tearDown(self):
        _runtime._native = self.saved

    def test_documents_are_compact_json_without_nan(self):
        self.assertEqual(_runtime.dump_document({"a": [1, 2.5], "t": "caf\u00e9"}),
                         '{"a":[1,2.5],"t":"caf\u00e9"}')
        for value in (float("nan"), float("inf"), [float("-inf")]):
            with self.assertRaises(ValueError):
                _runtime.dump_document(value)
        with self.assertRaises(TypeError):
            _runtime.dump_document({1, 2})
        self.assertEqual(_runtime.load_document('{"x":[1,null]}'), {"x": [1, None]})
        for text in ("NaN", "[Infinity]", '{"x":-Infinity}'):
            with self.assertRaises(ValueError):
                _runtime.load_document(text)

    def test_stream_writes_one_record_per_line(self):
        stream = _runtime._RecordStream(sdk.LogLevel.WARN, "<stderr>")
        self.assertEqual(stream.write("first\nsec"), 9)
        self.assertEqual(self.native.records, [(3, "first")])
        stream.write("ond\n\nthird")
        self.assertEqual(self.native.records, [(3, "first"), (3, "second"), (3, "")])
        stream.flush()
        self.assertEqual(self.native.records[-1], (3, "third"))
        stream.flush()
        self.assertEqual(len(self.native.records), 4, "nothing left to flush")
        self.assertEqual(stream.encoding, "utf-8")
        self.assertTrue(stream.writable())
        self.assertFalse(stream.isatty())
        with self.assertRaises(TypeError):
            stream.write(b"bytes")

    def test_stream_buffer_decodes_with_replacement(self):
        stream = _runtime._RecordStream(sdk.LogLevel.INFO, "<stdout>")
        stream.buffer.write(b"caf\xc3")  # the first byte of a two-byte sequence ...
        stream.buffer.write(b"\xa9 \xff\n")  # ... its second, and a byte that is never UTF-8
        self.assertEqual(self.native.records, [(2, "caf\u00e9 \ufffd")])

    def test_each_thread_has_its_own_line(self):
        import threading

        stream = _runtime._RecordStream(sdk.LogLevel.INFO, "<stdout>")
        stream.write("main ")
        thread = threading.Thread(target=lambda: (stream.write("other"), stream.flush()))
        thread.start()
        thread.join()
        stream.write("line\n")
        self.assertEqual(self.native.records, [(2, "other"), (2, "main line")])

    def test_handler_maps_levels_and_names_the_logger(self):
        import logging

        handler = _runtime._RecordHandler()
        logger = logging.getLogger("core.hooks.test")
        for levelno, level in ((5, 0), (logging.DEBUG, 1), (logging.INFO, 2),
                               (logging.WARNING, 3), (logging.ERROR, 4), (logging.CRITICAL, 5),
                               (99, 5)):
            record = logger.makeRecord(logger.name, levelno, __file__, 1, "at %d", (levelno,),
                                       None)
            handler.handle(record)
        self.assertEqual(self.native.records,
                         [(1, "core.hooks.test: at 10"), (2, "core.hooks.test: at 20"),
                          (3, "core.hooks.test: at 30"), (4, "core.hooks.test: at 40"),
                          (5, "core.hooks.test: at 50"), (5, "core.hooks.test: at 99")],
                         "level 5 maps to TRACE, which the fake native does not keep")

    def test_exit_call_ends_the_threads_unfinished_lines(self):
        stream = _runtime._RecordStream(sdk.LogLevel.INFO, "<stdout>")
        saved = _runtime._streams
        _runtime._streams = (stream,)
        try:
            _runtime.enter_call(testing.FakeHost())
            stream.write("no line feed")
            _runtime.exit_call()
        finally:
            _runtime._streams = saved
        self.assertEqual(self.native.records, [(2, "no line feed")])

    def test_a_partial_byte_sequence_ends_with_its_call(self):
        stream = _runtime._RecordStream(sdk.LogLevel.INFO, "<stdout>")
        saved = _runtime._streams
        _runtime._streams = (stream,)
        try:
            _runtime.enter_call(testing.FakeHost())
            try:
                stream.buffer.write(b"first call \xc3")  # a sequence the call never ends
                # A flush makes a record of the complete text and keeps the unfinished
                # sequence, which the next bytes may complete.
                stream.buffer.flush()
                after_flush = list(self.native.records)
            finally:
                _runtime.exit_call()
            _runtime.enter_call(testing.FakeHost())
            try:
                stream.buffer.write(b"second call\n")
            finally:
                _runtime.exit_call()
        finally:
            _runtime._streams = saved
        self.assertEqual(after_flush, [(2, "first call ")])
        # The end of the call ends the sequence; the next call's record is clean.
        self.assertEqual(self.native.records,
                         [(2, "first call "), (2, "\ufffd"), (2, "second call")])

    def test_configure_children_refuses_a_missing_child_main(self):
        import importlib.util

        main = sys.modules["__main__"]
        saved_spec = getattr(main, "__spec__", None)
        saved_find_spec = importlib.util.find_spec
        importlib.util.find_spec = lambda name, package=None: None
        try:
            with self.assertRaises(RuntimeError) as raised:
                _runtime.configure_children()
        finally:
            importlib.util.find_spec = saved_find_spec
            main.__spec__ = saved_spec
        self.assertIn("praenora.sdk._child_main", str(raised.exception))


SIM_CORE = "praenora.sim-core"
MODEL_CONVERSION = "praenora.model-conversion"


class FakeServiceNative(FakeNative):
    """Stands for the core's native module with its service functions: records each call and
    returns what the test set in lookup and results."""

    def __init__(self):
        super().__init__()
        self.calls = []
        self.lookup = (3, "capsule")
        self.results = {
            "sim_core_describe": (0, b'{"service":"praenora.sim-core"}'),
            "sim_core_simulate": (0, b'{"results":{}}', b""),
            "model_conversion_describe": (0, b'{"service":"praenora.model-conversion"}'),
            "model_conversion_convert": (0, b"text", b'{"warnings":[]}', b""),
        }

    def get_service(self, name, major):
        self.calls.append(("get_service", name, major))
        return self.lookup

    def _call(self, function, *arguments):
        self.calls.append((function,) + arguments)
        return self.results[function]

    def sim_core_describe(self, capsule):
        return self._call("sim_core_describe", capsule)

    def sim_core_simulate(self, capsule, request, model):
        return self._call("sim_core_simulate", capsule, request, model)

    def model_conversion_describe(self, capsule):
        return self._call("model_conversion_describe", capsule)

    def model_conversion_convert(self, capsule, options, source):
        return self._call("model_conversion_convert", capsule, options, source)


class ServicesTest(unittest.TestCase):
    """Host.get_service, SimCore and ModelConversion inside the core, with a fake native
    module."""

    def setUp(self):
        self.native = FakeServiceNative()
        self.saved = _runtime._native
        _runtime._native = self.native
        self.host = sdk.Host(_runtime.backend())

    def tearDown(self):
        _runtime._native = self.saved

    def assert_error(self, code, call, *arguments):
        with self.assertRaises(sdk.Error) as caught:
            call(*arguments)
        self.assertEqual(caught.exception.code, code)
        return caught.exception

    def sim_core(self):
        return self.host.get_service(SIM_CORE, 0)

    def model_conversion(self):
        return self.host.get_service(MODEL_CONVERSION, 0)

    def test_exported(self):
        self.assertIn("SimCore", sdk.__all__)
        self.assertIn("ModelConversion", sdk.__all__)
        for name in ("ArraySession", "ArrayStore", "StoreReader", "StoreWriter"):
            self.assertIn(name, sdk.__all__)

    def test_unsupported_pairs(self):
        for name, major in (("praenora.python", 0), ("praenora.simulation", 0), (SIM_CORE, 1),
                            ("x", 0)):
            error = self.assert_error(sdk.Status.UNSUPPORTED, self.host.get_service, name, major)
            self.assertIn("%s@%d" % (name, major), error.message)
            self.assertIn("praenora.sim-core@0", error.message)
            self.assertIn("praenora.model-conversion@0", error.message)
            self.assertIn("praenora.array-store@0", error.message)
        self.assertEqual(self.native.calls, [])

    def test_argument_types(self):
        with self.assertRaises(TypeError):
            self.host.get_service(SIM_CORE.encode(), 0)
        for major in (True, 0.0, "0", None):
            with self.assertRaises(TypeError):
                self.host.get_service(SIM_CORE, major)
        with self.assertRaises(ValueError):
            self.host.get_service(SIM_CORE, -1)
        self.assertEqual(self.native.calls, [])

    def test_kinds(self):
        self.native.lookup = (0, None)
        error = self.assert_error(sdk.Status.INVALID_STATE, self.sim_core)
        self.assertIn(SIM_CORE, error.message)
        self.assertIn("no call with a module host runs on this thread", error.message)
        self.native.lookup = (1, None)
        self.assertIsNone(self.sim_core())
        self.native.lookup = (2, "the table's abi_major is 1")
        error = self.assert_error(sdk.Status.UNSUPPORTED, self.model_conversion)
        self.assertIn("the table's abi_major is 1", error.message)
        self.native.lookup = (3, "capsule")
        self.assertIsInstance(self.sim_core(), sdk.SimCore)
        self.assertIsInstance(self.model_conversion(), sdk.ModelConversion)
        self.assertEqual(self.native.calls, [("get_service", SIM_CORE, 0)] * 2
                         + [("get_service", MODEL_CONVERSION, 0), ("get_service", SIM_CORE, 0),
                            ("get_service", MODEL_CONVERSION, 0)])

    def test_simulate_encoding(self):
        sim_core = self.sim_core()
        request = {"model": {"kind": "sbml"}}
        for model, sent in (("\u00e9", "\u00e9".encode()), (b"\xff", b"\xff"), (None, b""),
                            (bytearray(b"ab"), b"ab"), (memoryview(b"cd"), b"cd")):
            self.assertEqual(sim_core.simulate(request, model), {"results": {}})
            call = self.native.calls[-1]
            self.assertEqual(call, ("sim_core_simulate", "capsule",
                                    b'{"model":{"kind":"sbml"}}', sent))
            self.assertIs(type(call[3]), bytes)
        self.assertEqual(sim_core.simulate({"t": "caf\u00e9"})["results"], {})
        self.assertEqual(self.native.calls[-1][2:], ('{"t":"caf\u00e9"}'.encode(), b""))
        self.assertEqual(sim_core.describe(), {"service": SIM_CORE})
        self.assertEqual(self.native.calls[-1], ("sim_core_describe", "capsule"))

    def test_errors(self):
        sim_core = self.sim_core()
        document = b'{"code":12,"message":"m","details":{"service":"praenora.sim-core"}}'
        self.native.results["sim_core_simulate"] = (12, b"", document)
        error = self.assert_error(sdk.Status.DATA_INVALID, sim_core.simulate, {})
        self.assertIs(type(error), sdk.Error)
        self.assertEqual((error.message, error.details), ("m", {"service": SIM_CORE}))
        # The returned status is the code, whatever the document says.
        self.native.results["sim_core_simulate"] = (5, b"", document)
        self.assertEqual(self.assert_error(sdk.Status.UNSUPPORTED, sim_core.simulate, {}).message,
                         "m")
        self.native.results["sim_core_simulate"] = (
            7, b"", b'{"code":7,"message":"stopped","details":{"service":"praenora.sim-core"}}')
        with self.assertRaises(sdk.Cancelled) as caught:
            sim_core.simulate({})
        self.assertEqual((caught.exception.code, caught.exception.message),
                         (sdk.Status.CANCELLED, "stopped"))
        self.assertEqual(caught.exception.details, {"service": SIM_CORE})
        # Details that are not an object are dropped.
        self.native.results["sim_core_simulate"] = (
            12, b"", b'{"code":12,"message":"m","details":[1]}')
        self.assertIsNone(self.assert_error(12, sim_core.simulate, {}).details)
        for unreadable in (b"not json", b"", b"\xff", b"[1]", b'{"details":{"a":1}}'):
            self.native.results["sim_core_simulate"] = (9, b"", unreadable)
            error = self.assert_error(sdk.Status.IO_ERROR, sim_core.simulate, {})
            self.assertIn("praenora.sim-core.simulate", error.message)
            self.assertIn("9", error.message)
            if unreadable != b'{"details":{"a":1}}':
                self.assertIsNone(error.details)
        # describe has no error document.
        self.native.results["sim_core_describe"] = (10, b"")
        error = self.assert_error(sdk.Status.INTERNAL, sim_core.describe)
        self.assertIn("praenora.sim-core.describe", error.message)
        conversion = self.model_conversion()
        self.native.results["model_conversion_convert"] = (
            12, b"", b"", b'{"code":12,"message":"bad source","details":{"line":3}}')
        error = self.assert_error(sdk.Status.DATA_INVALID, conversion.convert, {}, "x")
        self.assertEqual((error.message, error.details), ("bad source", {"line": 3}))
        self.native.results["model_conversion_describe"] = (6, b"")
        error = self.assert_error(sdk.Status.RESOURCE_EXHAUSTED, conversion.describe)
        self.assertIn("praenora.model-conversion.describe", error.message)

    def test_bad_arguments(self):
        sim_core = self.sim_core()
        for request in ({"x": float("nan")}, {"x": {1, 2}}, {"x": "\ud800"}, {"x": Opaque()}):
            self.assert_error(sdk.Status.INVALID_ARGUMENT, sim_core.simulate, request)
        error = self.assert_error(sdk.Status.INVALID_ARGUMENT, sim_core.simulate, {}, "\ud800")
        self.assertIn("model", error.message)
        for model in (5, {"kind": "sbml"}):
            with self.assertRaises(TypeError):
                sim_core.simulate({}, model)
        conversion = self.model_conversion()
        self.assert_error(sdk.Status.INVALID_ARGUMENT, conversion.convert, {"x": float("inf")},
                          "")
        error = self.assert_error(sdk.Status.INVALID_ARGUMENT, conversion.convert, {}, "\udfff")
        self.assertIn("source", error.message)
        with self.assertRaises(TypeError):
            conversion.convert({}, None)
        self.assertEqual([call[0] for call in self.native.calls], ["get_service"] * 2)

    def test_bad_results(self):
        sim_core = self.sim_core()
        self.native.results["sim_core_simulate"] = (0, b"{", b"")
        error = self.assert_error(sdk.Status.INTERNAL, sim_core.simulate, {})
        self.assertIn("praenora.sim-core.simulate", error.message)
        self.native.results["sim_core_describe"] = (0, b"\xff")
        self.assert_error(sdk.Status.INTERNAL, sim_core.describe)
        self.native.results["sim_core_simulate"] = (0, b'{"x":NaN}', b"")
        self.assert_error(sdk.Status.INTERNAL, sim_core.simulate, {})
        conversion = self.model_conversion()
        self.native.results["model_conversion_convert"] = (0, b"\xff", b"{}", b"")
        error = self.assert_error(sdk.Status.INTERNAL, conversion.convert, {}, "")
        self.assertIn("praenora.model-conversion.convert", error.message)
        self.native.results["model_conversion_convert"] = (0, b"text", b"[", b"")
        self.assert_error(sdk.Status.INTERNAL, conversion.convert, {}, "")

    def test_convert(self):
        conversion = self.model_conversion()
        options = {"from": "sbml", "to": "antimony"}
        self.assertEqual(conversion.convert(options, "<sbml/>"), ("text", {"warnings": []}))
        self.assertEqual(self.native.calls[-1],
                         ("model_conversion_convert", "capsule",
                          b'{"from":"sbml","to":"antimony"}', b"<sbml/>"))
        self.native.results["model_conversion_convert"] = (
            0, "caf\u00e9".encode(), b'{"warnings":["w"]}', b"")
        self.assertEqual(conversion.convert(options, b"\xff"),
                         ("caf\u00e9", {"warnings": ["w"]}))
        self.assertEqual(self.native.calls[-1][3], b"\xff")
        self.assertEqual(conversion.describe(), {"service": MODEL_CONVERSION})

    def test_not_picklable(self):
        for service in (self.sim_core(), self.model_conversion()):
            with self.assertRaises(TypeError):
                pickle.dumps(service)


class NullBackendServicesTest(unittest.TestCase):
    def test_null_backend_has_none(self):
        self.assertIsNone(_runtime.native())
        host = sdk.Host(_runtime.backend())
        self.assertIsNone(host.get_service(SIM_CORE, 0))
        self.assertIsNone(host.get_service(MODEL_CONVERSION, 0))
        with self.assertRaises(sdk.Error) as caught:
            host.get_service("praenora.simulation", 0)
        self.assertEqual(caught.exception.code, sdk.Status.UNSUPPORTED)


class FakeSimCore:
    """A fake of praenora.sim-core@0 for the test kit: keeps what it is given."""

    def __init__(self):
        self.calls = []
        self.error = None

    def describe(self):
        return {"service": SIM_CORE, "model_kinds": ("sbml",)}

    def simulate(self, request, model=None):
        self.calls.append((request, model))
        if self.error is not None:
            raise self.error
        return {"results": {"t": (0.0, 1.0)}}


class FakeModelConversion:
    def describe(self):
        return {"service": MODEL_CONVERSION}

    def convert(self, options, source):
        return "converted " + source.decode(), {"warnings": (), "options": options}


class UsesSimCore(sdk.Module):
    """A module of the tests that gets the service once and calls it in invoke."""

    def __init__(self, context):
        super().__init__(context)
        self.sim_core = context.host.get_service(SIM_CORE, 0)
        self.conversion = context.host.get_service(MODEL_CONVERSION, 0)

    def invoke(self, document):
        result = self.sim_core.simulate({"duration": document["inputs"]["d"]["data"]}, "model")
        return {"outputs": {"y": {"data": result["results"]}},
                "conversion": self.conversion is None}


class FakeHostServicesTest(unittest.TestCase):
    def test_fake_services(self):
        fake = FakeSimCore()
        host = testing.FakeHost(services={"praenora.sim-core@0": fake})
        sim_core = sdk.Host(host).get_service(SIM_CORE, 0)
        self.assertIsInstance(sim_core, sdk.SimCore)
        result = sim_core.simulate({"times": (1, 2)}, "\u00e9")
        self.assertEqual(result, {"results": {"t": [0.0, 1.0]}})
        self.assertEqual(fake.calls, [({"times": [1, 2]}, "\u00e9".encode())])
        sim_core.simulate({})
        self.assertEqual(fake.calls[-1], ({}, b""))
        self.assertEqual(sim_core.describe(), {"service": SIM_CORE, "model_kinds": ["sbml"]})
        # The fake's errors pass through as they are.
        for error in (sdk.Error(sdk.Status.DATA_INVALID, "bad", {"service": SIM_CORE}),
                      sdk.Cancelled()):
            fake.error = error
            with self.assertRaises(sdk.Error) as caught:
                sim_core.simulate({})
            self.assertIs(caught.exception, error)
        fake.error = None
        # A request that JSON cannot hold fails as in a run, before the fake is called.
        calls = len(fake.calls)
        with self.assertRaises(sdk.Error) as caught:
            sim_core.simulate({"x": {1, 2}})
        self.assertEqual(caught.exception.code, sdk.Status.INVALID_ARGUMENT)
        self.assertEqual(len(fake.calls), calls)
        # A key the host lacks: None, as for a service without a provider.
        self.assertIsNone(sdk.Host(host).get_service(MODEL_CONVERSION, 0))
        with self.assertRaises(TypeError):
            pickle.dumps(sim_core)

    def test_fake_conversion_and_results(self):
        host = testing.FakeHost(services={"praenora.model-conversion@0": FakeModelConversion()})
        conversion = sdk.Host(host).get_service(MODEL_CONVERSION, 0)
        self.assertIsInstance(conversion, sdk.ModelConversion)
        self.assertEqual(conversion.convert({"to": ("antimony",)}, "x"),
                         ("converted x", {"warnings": [], "options": {"to": ["antimony"]}}))
        self.assertEqual(conversion.describe(), {"service": MODEL_CONVERSION})
        self.assertIsNone(sdk.Host(host).get_service(SIM_CORE, 0))

        class BadResult(FakeSimCore):
            def simulate(self, request, model=None):
                return {"x": float("nan")}

        sim_core = sdk.Host(testing.FakeHost(services={"praenora.sim-core@0": BadResult()}))
        with self.assertRaises(sdk.Error) as caught:
            sim_core.get_service(SIM_CORE, 0).simulate({})
        self.assertEqual(caught.exception.code, sdk.Status.INTERNAL)

    def test_keys_are_the_services(self):
        self.assertIsNone(sdk.Host(testing.FakeHost()).get_service(SIM_CORE, 0))
        for key in ("praenora.simulation@0", "praenora.sim-core@1", "praenora.sim-core"):
            with self.assertRaises(ValueError):
                testing.FakeHost(services={key: FakeSimCore()})

    def test_driver_hands_the_services_to_the_module(self):
        fake = FakeSimCore()
        host = testing.FakeHost(services={"praenora.sim-core@0": fake})
        driver = testing.ModuleDriver(UsesSimCore, host=host)
        driver.create()
        driver.initialize()
        result = driver.invoke({"d": 2.0})
        self.assertEqual(result["outputs"]["y"]["data"], {"t": [0.0, 1.0]})
        self.assertTrue(result["conversion"])
        self.assertEqual(fake.calls, [({"duration": 2.0}, b"model")])


HREF_CASES = os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, "fixtures",
                          "hrefs", "cases.json")
ZEROS = "0" * 64


def digest(data):
    return hashlib.sha256(data).hexdigest()


def path_of(characters, character="a"):
    """A relative path of that many code points: segments of 99 characters and a "/"."""
    text = ((character * 99 + "/") * (characters // 100 + 1))[:characters]
    assert not text.endswith("/")
    return text


class HrefTest(unittest.TestCase):
    """praenora.sdk.read_href over the cases that the C++ helper (praenora/sdk/href.hpp) is tested
    against too, tests/fixtures/hrefs/cases.json, and what is Python's own."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="praenora-href-")
        self.addCleanup(directory.cleanup)
        self.scratch = directory.name
        self.work_root = os.path.join(self.scratch, "work")
        os.mkdir(self.work_root)

    def write(self, relative, data, root=None):
        path = os.path.join(root or self.work_root, *relative.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as file:
            file.write(data)
        return path

    def assert_status(self, status, *args, **kwargs):
        with self.assertRaises(sdk.Error) as caught:
            sdk.read_href(*args, **kwargs)
        self.assertEqual(caught.exception.code, status, caught.exception.message)
        self.assertTrue(caught.exception.message.startswith("read_href: "),
                        caught.exception.message)
        return caught.exception

    def test_exported(self):
        self.assertIn("read_href", sdk.__all__)

    def test_shared_cases(self):
        with open(HREF_CASES, encoding="utf-8") as file:
            cases = json.load(file)["cases"]
        self.assertTrue(cases)
        for case in cases:
            with self.subTest(case["name"]), tempfile.TemporaryDirectory() as scratch:
                work_root = os.path.join(scratch, "work")
                os.mkdir(work_root)
                for relative, text in case.get("files", {}).items():
                    self.write(relative, text.encode("utf-8"), work_root)
                expect = case["expect"]
                sha256 = case.get("sha256")
                if sha256 is None:
                    sha256 = digest(expect["text"].encode("utf-8")) if "text" in expect else ZEROS
                arguments = (case["href"], sha256, work_root)
                if "max_bytes" in case:
                    arguments += (case["max_bytes"],)
                if "text" in expect:
                    try:
                        data = sdk.read_href(*arguments)
                    except sdk.Error as error:
                        self.fail("%s: %s" % (error.code.name, error.message))
                    self.assertEqual(data, expect["text"].encode("utf-8"))
                else:
                    error = self.assert_status(sdk.Status[expect["status"]], *arguments)
                    self.assertIsNone(error.details)

    def test_max_bytes_is_64_mib(self):
        self.assertEqual(_href.MAX_BYTES, 67108864)
        # A sparse file one byte beyond the default limit, refused by its size before a read.
        with open(self.write("a/big.bin", b""), "r+b") as file:
            file.truncate(67108865)
        error = self.assert_status(sdk.Status.RESOURCE_EXHAUSTED, "a/big.bin", ZEROS,
                                   self.work_root)
        self.assertIn("67108865 bytes, more than the limit of 67108864", error.message)

    def test_returns_bytes(self):
        self.write("a/m.xml", b"<sbml/>")
        for href in ("a/m.xml", "data:;base64,PHNibWwvPg==", "data:,%3Csbml/%3E", "data:,<sbml/>"):
            with self.subTest(href):
                data = sdk.read_href(href, digest(b"<sbml/>"), self.work_root)
                self.assertIs(type(data), bytes)
                self.assertEqual(data, b"<sbml/>")

    def test_work_root_path_like(self):
        self.write("a/m.xml", b"<sbml/>")
        self.assertEqual(sdk.read_href("a/m.xml", digest(b"<sbml/>"),
                                       pathlib.Path(self.work_root)), b"<sbml/>")

    @unittest.skipUnless(hasattr(os, "symlink") and os.name != "nt",
                         "symbolic links need a privilege on Windows")
    def test_symlink_followed(self):
        outside = self.write("store/m.xml", b"<sbml/>", self.scratch)
        os.makedirs(os.path.join(self.work_root, "a"))
        os.symlink(outside, os.path.join(self.work_root, "a", "link.xml"))
        self.assertEqual(sdk.read_href("a/link.xml", digest(b"<sbml/>"), self.work_root),
                         b"<sbml/>")
        os.symlink(os.path.join(self.scratch, "none.xml"),
                   os.path.join(self.work_root, "a", "dangling.xml"))
        self.assert_status(sdk.Status.NOT_FOUND, "a/dangling.xml", ZEROS, self.work_root)

    def test_file_size_limit_is_inclusive(self):
        self.write("a/m.bin", b"m" * 1024)
        self.assertEqual(len(sdk.read_href("a/m.bin", digest(b"m" * 1024), self.work_root, 1024)),
                         1024)
        error = self.assert_status(sdk.Status.RESOURCE_EXHAUSTED, "a/m.bin", digest(b"m" * 1024),
                                   self.work_root, 1023)
        self.assertEqual(error.message,
                         "read_href: 1024 bytes, more than the limit of 1023: 'a/m.bin'")

    def test_a_file_on_the_path_is_not_found(self):
        self.write("a/m.xml", b"x")
        self.assert_status(sdk.Status.NOT_FOUND, "a/m.xml/n.xml", ZEROS, self.work_root)

    def test_message_names_the_href(self):
        error = self.assert_status(sdk.Status.NOT_FOUND, "a/none.xml", ZEROS, self.work_root)
        self.assertEqual(error.message, "read_href: no such file: 'a/none.xml'")
        error = self.assert_status(sdk.Status.DATA_INVALID, "data:,x", ZEROS, self.work_root)
        self.assertEqual(error.message, "read_href: the SHA-256 of its bytes is %s, not the sha256 "
                         "%s: 'data:,x'" % (digest(b"x"), ZEROS))
        error = self.assert_status(sdk.Status.INVALID_ARGUMENT, "../m.xml", ZEROS, self.work_root)
        self.assertEqual(error.message, "read_href: not a relative path or a data: URI (a segment "
                         "'.' or '..'): '../m.xml'")

    def test_message_shortens_long_href(self):
        # "data:," and 57 "x" are 63 bytes, so the two bytes of the "\u00e4" are the 64th and the
        # 65th: the first 64 bytes would cut it, and the message shows the 63 before it, as the
        # C++ helper does.
        shown = "data:," + "x" * 57
        href = shown + "\u00e4" + "y" * 50
        error = self.assert_status(sdk.Status.DATA_INVALID, href, ZEROS, self.work_root)
        self.assertTrue(error.message.endswith(" '" + shown + "...'"), error.message)
        self.assertNotIn("\u00e4", error.message)
        self.assertNotIn("yy", error.message)
        # 64 bytes are shown whole; 65 bytes, though fewer characters, are shortened.
        whole = "data:," + "\u00e4" * 29
        self.assertEqual(len(whole.encode("utf-8")), 64)
        error = self.assert_status(sdk.Status.DATA_INVALID, whole, ZEROS, self.work_root)
        self.assertTrue(error.message.endswith(" '" + whole + "'"), error.message)
        error = self.assert_status(sdk.Status.DATA_INVALID, whole + "z", ZEROS, self.work_root)
        self.assertTrue(error.message.endswith(" '" + whole + "...'"), error.message)
        error = self.assert_status(sdk.Status.DATA_INVALID, "data:,x" + "\u00e4" * 29, ZEROS,
                                   self.work_root)
        self.assertTrue(error.message.endswith(" 'data:,x" + "\u00e4" * 28 + "...'"),
                        error.message)

    def test_message_shows_control_characters_as_question_marks(self):
        # U+0000 to U+001F and U+007F are shown as "?", one byte each, as the C++ helper shows
        # them. An href with a line break is of neither form.
        cases = [
            ("data:,a\x00b\nc\x1fd\x7fe", sdk.Status.INVALID_ARGUMENT, "'data:,a?b?c?d?e'"),
            ("a/b\x00c", sdk.Status.INVALID_ARGUMENT, "'a/b?c'"),
            # The 64th byte is a line feed: shown as "?" within the first 64 bytes.
            ("data:," + "x" * 57 + "\n" + "y" * 50, sdk.Status.INVALID_ARGUMENT,
             "'data:," + "x" * 57 + "?...'"),
        ]
        for href, status, shown in cases:
            with self.subTest(href=href[:16]):
                error = self.assert_status(status, href, ZEROS, self.work_root)
                self.assertTrue(error.message.endswith(" " + shown), error.message)

    def test_segment_length_in_utf8_bytes(self):
        self.assertIsNone(_href._form_error("a/" + "a" * 255))
        self.assertIsNone(_href._form_error("\u00e4" * 127 + "a"))
        self.assertEqual(_href._form_error("a/" + "a" * 256), "a segment longer than 255 bytes")
        self.assertEqual(_href._form_error("\u00e4" * 128), "a segment longer than 255 bytes")

    def test_path_length_in_code_points(self):
        for character in ("a", "\u00e4"):
            with self.subTest(character):
                self.assertIsNone(_href._form_error(path_of(4096, character)))
                self.assertEqual(_href._form_error(path_of(4097, character)),
                                 "a path longer than 4096 characters")

    def test_data_media_length_in_utf8_bytes(self):
        self.assertIsNone(_href._form_error("data:" + "\u00e4" * 128 + ",x"))
        self.assertEqual(_href._form_error("data:" + "\u00e4" * 128 + "x,x"),
                         "the media type and parameters of a data: URI are longer than 256 bytes")

    def test_lone_surrogate_refused(self):
        for href in ("a/\ud800.xml", "data:,\udc80", "data:\ud800,x", "data:;base64,\udc80AAA"):
            with self.subTest(href):
                self.assert_status(sdk.Status.INVALID_ARGUMENT, href, ZEROS, self.work_root)

    def test_form_checked_before_sha256(self):
        error = self.assert_status(sdk.Status.INVALID_ARGUMENT, "/m.xml", "ABC", self.work_root)
        self.assertIn("an absolute path", error.message)
        error = self.assert_status(sdk.Status.INVALID_ARGUMENT, "data:,x", "ABC", self.work_root)
        self.assertIn("the sha256 is not 64 lower-case hexadecimal digits", error.message)

    def test_sha256_digits_are_ascii(self):
        # Digits of other scripts are not hexadecimal digits.
        self.assert_status(sdk.Status.INVALID_ARGUMENT, "data:,x", "\u0661" * 64,
                           self.work_root)

    def test_type_errors(self):
        for href, sha256 in ((b"a", ZEROS), (None, ZEROS), ("data:,x", ZEROS.encode()),
                             ("data:,x", None)):
            with self.subTest(href=href, sha256=sha256), self.assertRaises(TypeError):
                sdk.read_href(href, sha256, self.work_root)
        for work_root in (None, 1, self.work_root.encode()):
            with self.subTest(work_root=work_root), self.assertRaises(TypeError):
                sdk.read_href("data:,x", digest(b"x"), work_root)
        for max_bytes in (True, 1.0, "1", None):
            with self.subTest(max_bytes=max_bytes), self.assertRaises(TypeError):
                sdk.read_href("data:,x", digest(b"x"), self.work_root, max_bytes)
        with self.assertRaises(ValueError):
            sdk.read_href("data:,x", digest(b"x"), self.work_root, -1)


class ErrorTest(unittest.TestCase):
    def test_error_carries_code_and_details(self):
        error = sdk.Error(sdk.Status.DATA_INVALID, "bad data", {"path": "x"})
        self.assertEqual(error.code, 12)
        self.assertEqual(error.message, "bad data")
        self.assertEqual(error.details, {"path": "x"})
        self.assertIn("bad data", str(error))
        self.assertEqual(sdk.Error(5, "m").details, None)
        self.assertEqual(sdk.Error(10001, "module code").code, 10001)

    def test_errors_survive_pickling(self):
        error = pickle.loads(pickle.dumps(sdk.Error(sdk.Status.DATA_INVALID, "bad", {"a": [1]})))
        self.assertIs(type(error), sdk.Error)
        self.assertEqual((error.code, error.message, error.details),
                         (sdk.Status.DATA_INVALID, "bad", {"a": [1]}))
        module_error = pickle.loads(pickle.dumps(sdk.Error(10002, "mine")))
        self.assertEqual(module_error.code, 10002)
        cancelled = pickle.loads(pickle.dumps(sdk.Cancelled("stop", {"why": 1})))
        self.assertIs(type(cancelled), sdk.Cancelled)
        self.assertEqual((cancelled.code, cancelled.message, cancelled.details),
                         (sdk.Status.CANCELLED, "stop", {"why": 1}))
        self.assertEqual(pickle.loads(pickle.dumps(sdk.Cancelled())).message, "cancelled")

    def test_subclass_with_its_own_signature_pickles(self):
        error = pickle.loads(pickle.dumps(ParameterError("gain")))
        self.assertIs(type(error), ParameterError)
        self.assertEqual(error.name, "gain")
        self.assertEqual((error.code, error.message, error.details),
                         (sdk.Status.INVALID_ARGUMENT, "bad parameter gain", {"name": "gain"}))
        self.assertEqual(str(error), "bad parameter gain")
        self.assertEqual(error.args, ("bad parameter gain",))

    def test_errors_cross_a_spawn_pool(self):
        context = multiprocessing.get_context("spawn")
        pool = context.Pool(1)
        try:
            with self.assertRaises(ParameterError) as caught:
                pool.apply_async(raise_parameter_error, ("gain",)).get(timeout=60)
            self.assertEqual(caught.exception.name, "gain")
            self.assertEqual(caught.exception.code, sdk.Status.INVALID_ARGUMENT)
            with self.assertRaises(sdk.Cancelled) as cancelled:
                pool.apply_async(raise_cancelled, (0,)).get(timeout=60)
            self.assertEqual(cancelled.exception.details, {"why": 1})
        finally:
            pool.terminate()
            pool.join()

    def test_cancelled_defaults(self):
        error = sdk.Cancelled()
        self.assertEqual(error.code, sdk.Status.CANCELLED)
        self.assertEqual(error.message, "cancelled")
        self.assertIsInstance(error, sdk.Error)
        self.assertEqual(sdk.Cancelled("stop").message, "stop")


class StatusTest(unittest.TestCase):
    def test_values_match_status_h(self):
        with open(os.environ["PRAENORA_STATUS_HEADER"], encoding="utf-8") as header:
            text = header.read()
        found = dict(re.findall(r"#define PRAENORA_STATUS_(\w+)\s+(\d+)\b", text))
        found.pop("MODULE_BASE")
        self.assertEqual(len(found), 13)
        self.assertEqual({status.name: int(status.value) for status in sdk.Status},
                         {name: int(value) for name, value in found.items()})

    def test_log_levels(self):
        self.assertEqual([(level.name, int(level)) for level in sdk.LogLevel],
                         [("TRACE", 0), ("DEBUG", 1), ("INFO", 2), ("WARN", 3), ("ERROR", 4),
                          ("CRITICAL", 5)])


if __name__ == "__main__":
    unittest.main()
