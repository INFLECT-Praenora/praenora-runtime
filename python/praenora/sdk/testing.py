"""A test kit for Python modules: drive a module class as the runtime does, without the runtime.

    from praenora.sdk import testing

    driver = testing.ModuleDriver(Estimator, {"gain": 2.0}, step="estimate", seed=7)
    driver.create()
    driver.initialize()
    result = driver.invoke({"x": 3.0}, tick=0)   # port -> payload; the module reads ["x"]["data"]
    driver.finalize()

The kit needs only the standard library, but for the arrays of MemoryStores, which stands for the
array store service and needs numpy. It takes the runtime's path through the class: it
creates the module with the class method Module._praenora_adapter, as the runtime does, so a class
that does not derive from Module fails here as there, and calls the methods of the object that
returns. Every document it sends is written as JSON and read back, as the runtime sends it (a tuple
arrives as a list), and so is every result it gets: a result the runtime cannot write (a numpy
integer, float32 or bool_, or an array, NaN or an infinity, a set) fails here as it fails there,
with Error(Status.INVALID_ARGUMENT) and the runtime's message, and one above 16 MiB with
Error(Status.RESOURCE_EXHAUSTED). The documents have the fields the runtime sends (protocol.md),
with the inputs wrapped in envelopes.

The kit makes every call on the calling thread. The runtime makes every call of an instance on one
thread too, the instance's own, so what Python keeps per thread (context variables such as numpy's
error state, threading.local values) lasts from one call to the next in both.
"""

import os
import shutil
import tempfile
import weakref

from . import Error, Host, Status, _runtime, _services
from ._memory_stores import MemoryStores

# The largest document, in bytes of UTF-8, that the runtime takes from a module
# (PRAENORA_PYTHON_MAX_DOCUMENT_SIZE of praenora/sdk/python.h).
MAX_DOCUMENT_SIZE = 16 * 1024 * 1024

_ARRAY_STORE_KEY = "praenora.array-store@0"


class FakeHost:
    """A host that records the log records in logs, a list of (level, message), reports
    cancellation after cancel_after polls of cancel_requested (never, when None) and serves the
    fakes of services.

    services maps "praenora.sim-core@0" and "praenora.model-conversion@0" to fake services,
    objects with the methods of SimCore or ModelConversion, and "praenora.array-store@0" to a
    MemoryStores; it takes no other key. Host.get_service returns a SimCore, ModelConversion or
    ArrayStore for a key that services holds, None for one it lacks, as for a service without a
    provider. Each call of a fake service goes to the fake as the runtime makes it: the request or
    options document written as JSON and read back (a tuple arrives as a list), so a document
    that JSON cannot hold fails with Error(Status.INVALID_ARGUMENT) before the fake is called; the
    model or source as the bytes the provider gets (b"" for a model of None). The fake's results
    are written as JSON and read back too (Error(Status.INTERNAL) when JSON cannot hold them;
    convert returns (text, report), text a str or bytes of UTF-8), and an exception it raises
    reaches the module as it is.

    In the runtime the host acts for the call that runs on the calling thread: on a thread that
    module code starts (threading, concurrent.futures), log() records go to the provider's log,
    cancel_requested() is always false and get_service raises Error(Status.INVALID_STATE).
    FakeHost answers alike on every thread, so a test cannot tell: log, poll and get the services
    on the thread of the call."""

    def __init__(self, cancel_after=None, services=None):
        self.logs = []
        self.cancel_after = cancel_after
        self.polls = 0
        self.services = dict(services or {})
        keys = ["%s@%d" % key for key in _services.SERVICES]
        for key in self.services:
            if key not in keys:
                raise ValueError("FakeHost services: %r is not one of %s" % (key, ", ".join(keys)))
        stores = self.services.get(_ARRAY_STORE_KEY)
        if stores is not None and not isinstance(stores, MemoryStores):
            raise TypeError("FakeHost services: %r must be a MemoryStores, not %s"
                            % (_ARRAY_STORE_KEY, type(stores).__name__))

    def log(self, level, message):
        self.logs.append((level, message))

    def log_enabled(self, level):
        return True

    def cancel_requested(self):
        self.polls += 1
        return self.cancel_after is not None and self.polls > self.cancel_after

    def get_service(self, name, major):
        fake = self.services.get("%s@%d" % (name, major))
        if fake is None:
            return None
        if isinstance(fake, MemoryStores):
            return fake._service()
        return _services.SERVICES[(name, major)](_FakeNative(fake), None)


class _FakeNative:
    """Stands for the core's native module before a fake service: the wrapper's bytes go to the
    fake as the provider would read them, and its results come back as the provider would write
    them."""

    def __init__(self, fake):
        self._fake = fake

    @staticmethod
    def _written(value, what):
        try:
            return _runtime.dump_document(value).encode("utf-8")
        except (TypeError, ValueError, RecursionError) as error:
            raise Error(Status.INTERNAL, "%s of the fake is not a JSON document: %s"
                        % (what, _runtime.exception_text(error))) from error

    @staticmethod
    def _read(data):
        return _runtime.load_document(data.decode("utf-8"))

    def sim_core_describe(self, capsule):
        return Status.OK, self._written(self._fake.describe(),
                                        "the result of praenora.sim-core.describe")

    def sim_core_simulate(self, capsule, request, model):
        result = self._fake.simulate(self._read(request), model)
        return Status.OK, self._written(result, "the result of praenora.sim-core.simulate"), b""

    def model_conversion_describe(self, capsule):
        return Status.OK, self._written(self._fake.describe(),
                                        "the result of praenora.model-conversion.describe")

    def model_conversion_convert(self, capsule, options, source):
        text, report = self._fake.convert(self._read(options), source)
        if isinstance(text, str):
            text = text.encode("utf-8", "surrogatepass")  # a lone surrogate fails as not UTF-8
        else:
            text = memoryview(text).tobytes()
        report = self._written(report, "the report of praenora.model-conversion.convert")
        return Status.OK, text, report, b""


def _sent(value, what):
    """value as the module gets it from the runtime: written as JSON and read back. A value that
    JSON cannot hold raises the TypeError or ValueError of the JSON writer, naming what."""
    try:
        return _runtime.load_document(_runtime.dump_document(value))
    except (TypeError, ValueError) as error:
        raise type(error)("%s is not a JSON document: %s" % (what, error)) from error


def _received(value, what):
    """value as the runtime takes it from the module: written as JSON, as the runtime writes it
    (Error INVALID_ARGUMENT when it cannot be, RESOURCE_EXHAUSTED above MAX_DOCUMENT_SIZE), and
    read back."""
    try:
        text = _runtime.dump_document(value)
    except (TypeError, ValueError, RecursionError) as error:
        raise Error(Status.INVALID_ARGUMENT, "%s is not a JSON document: %s"
                    % (what, _runtime.exception_text(error))) from error
    size = len(text.encode("utf-8", "surrogatepass"))
    if size > MAX_DOCUMENT_SIZE:
        raise Error(Status.RESOURCE_EXHAUSTED,
                    "%s is %d bytes, more than the 16 MiB (%d bytes) that a document may take"
                    % (what, size, MAX_DOCUMENT_SIZE),
                    {"size": size, "limit": MAX_DOCUMENT_SIZE})
    return _runtime.load_document(text)


class ModuleDriver:
    """Runs a module class through create, initialize, invoke and finalize, and diagnostics and
    the self test, as the runtime does.

    parameters is the step's parameters, step its name and seed the run's seed. host is a FakeHost
    (one is made when omitted); its records are in driver.logs. Once created, the module (the
    instance of cls) is driver.module, and the object the runtime calls, which holds it, is
    driver.adapter.

    The documents have the shape the runtime sends (the PMP create, initialize and invocation
    documents). capability, module and time can be given; the defaults are a capability
    "test.capability" 0.1.0, a module "test-module" 0.1.0 and a time base of unit "1", start 0.0
    and period 1.0.

    The create document holds the step's directories, as in a run: directories is a dict with
    "base", "work" and "work_root", used as it is (the driver makes and checks nothing). Without
    it, the first use of driver.directories or of create_document() makes them: "base" is the
    current directory, "work_root" a new temporary directory, "praenora-driver-*" in the system's,
    which lasts as long as the driver and is removed with it, and "work" is "<work_root>/<step>",
    made. driver.directories is the dict the create document holds.
    """

    PMP_VERSION = "0.1.0"

    def __init__(self, cls, parameters=None, step="s", seed=1, host=None, capability=None,
                 module=None, time=None, directories=None):
        self.cls = cls
        self.parameters = {} if parameters is None else parameters
        self.step = step
        self.seed = seed
        self.host = FakeHost() if host is None else host
        self.capability = capability or {"id": "test.capability", "version": "0.1.0"}
        self.module_identity = module or {"name": "test-module", "version": "0.1.0"}
        self.time = time or {"unit": "1", "start": 0.0, "period": 1.0}
        self._directories = directories
        self.module = None
        self.adapter = None
        self.initialize_document = None

    @property
    def logs(self):
        return self.host.logs

    @property
    def directories(self):
        """The step's directories, {"base", "work", "work_root"}, as the create document holds
        them: the dict that was given, or the one made on the first use."""
        if self._directories is None:
            # Not a TemporaryDirectory object: its cleanup by the garbage collector warns.
            work_root = tempfile.mkdtemp(prefix="praenora-driver-")
            weakref.finalize(self, shutil.rmtree, work_root, True)
            work = os.path.join(work_root, self.step)
            os.makedirs(work, exist_ok=True)
            self._directories = {"base": os.getcwd(), "work": work, "work_root": work_root}
        return self._directories

    def create_document(self):
        return {
            "pmp_version": self.PMP_VERSION,
            "step": self.step,
            "capability": self.capability,
            "module": self.module_identity,
            "parameters": self.parameters,
            "directories": self.directories,
        }

    def _adapter(self, args):
        # A class that does not derive from Module has no _praenora_adapter: AttributeError, as
        # the runtime's create reports.
        entry = self.cls._praenora_adapter
        return entry(_sent(args, "the arguments of create"), host=Host(self.host))

    def _call(self, method, document):
        if self.adapter is None:
            raise RuntimeError("ModuleDriver.%s(): call create() first" % method)
        sent = None if document is None else _sent(document, "the document of " + method)
        return _received(getattr(self.adapter, method)(sent), "the result of " + method)

    def create(self):
        """Creates the module as the runtime does: Module._praenora_adapter of the class with
        {"create": <create document>}, which constructs the class with a CreateContext (the host
        and the create document). Returns the module."""
        self.adapter = self._adapter({"create": self.create_document()})
        self.module = self.adapter.module
        return self.module

    def initialize(self):
        """Calls initialize with {pmp_version, run: {fingerprint, seed}, time}."""
        self.initialize_document = {
            "pmp_version": self.PMP_VERSION,
            "run": {"fingerprint": "0" * 64, "seed": self.seed},
            "time": self.time,
        }
        self._call("initialize", self.initialize_document)

    def logical_time(self, tick):
        """The end of the tick's window: start + (tick + 1) * period."""
        return self.time["start"] + (tick + 1) * self.time["period"]

    def invoke(self, inputs, tick=0):
        """Calls invoke for a tick and returns the result document, as the runtime reads it.

        inputs maps each input port to its payload; the driver wraps each payload in an envelope
        as the runtime does ({pmp_version, id, type, type_version, source, tick, logical_time,
        data}), so the module reads document["inputs"][port]["data"].
        """
        logical_time = self.logical_time(tick)
        envelopes = {}
        for port, data in inputs.items():
            source = "inputs." + port
            envelopes[port] = {
                "pmp_version": self.PMP_VERSION,
                "id": "%s:%d:%s" % ("0" * 16, tick, source),
                "type": "test.message",
                "type_version": "0.1.0",
                "source": source,
                "tick": tick,
                "logical_time": logical_time,
                "data": data,
            }
        return self._call("invoke", {
            "pmp_version": self.PMP_VERSION,
            "step": self.step,
            "tick": tick,
            "logical_time": logical_time,
            "inputs": envelopes,
        })

    def finalize(self):
        """Calls finalize."""
        self._call("finalize", None)

    def diagnostics(self):
        """Calls diagnostics and returns its document ({} for a module that returns None)."""
        return self._call("diagnostics", None)

    def self_test(self):
        """Runs the class's self test as the runtime does, with no instance: the class method
        self_test(host) of an object made with {"create": null}. Returns its report document;
        Error(Status.UNSUPPORTED) for a class without self_test. Needs no create()."""
        adapter = self._adapter({"create": None})
        return _received(adapter.self_test(None), "the result of self_test")
