"""praenora.sdk: the adapter of Python modules of the Praenora runtime.

A module is a class derived from Module. The runtime creates it with a CreateContext (the host and
the create document) and calls initialize, invoke and finalize with documents, which are dicts of
JSON values. This package needs only the standard library, so it imports in any interpreter, and
praenora.sdk.testing drives a module class without the runtime.

    from praenora import sdk

    class Estimator(sdk.Module):
        def __init__(self, context):
            super().__init__(context)
            self.gain = context.document["parameters"]["gain"]

        def invoke(self, document):
            return {"outputs": {"estimate": {"data": self.gain}}}
"""

import enum

__all__ = [
    "ArraySession",
    "ArrayStore",
    "Cancelled",
    "CreateContext",
    "Error",
    "Host",
    "LogLevel",
    "ModelConversion",
    "Module",
    "SimCore",
    "Status",
    "StoreReader",
    "StoreWriter",
    "read_href",
]


class LogLevel(enum.IntEnum):
    """The levels of a log record (PRAENORA_LOG_* of abi.h)."""

    TRACE = 0
    DEBUG = 1
    INFO = 2
    WARN = 3
    ERROR = 4
    CRITICAL = 5


class Status(enum.IntEnum):
    """The status codes of the module ABI (PRAENORA_STATUS_* of status.h)."""

    OK = 0
    UNKNOWN = 1
    INVALID_ARGUMENT = 2
    INVALID_STATE = 3
    NOT_FOUND = 4
    UNSUPPORTED = 5
    RESOURCE_EXHAUSTED = 6
    CANCELLED = 7
    TIMEOUT = 8
    IO_ERROR = 9
    INTERNAL = 10
    FAILED = 11
    DATA_INVALID = 12


def _rebuild_error(cls, state):
    """Unpickles an Error or a subclass: no constructor call, the state restored as it was."""
    error = cls.__new__(cls)
    Exception.__init__(error, state["message"])
    error.__dict__.update(state)
    return error


class Error(Exception):
    """A failure with a status code, a message and optional details (a JSON-able dict).

    code is a Status or an integer: module-defined codes start at 10000. The runtime turns the
    exception into the failed call's error document.
    """

    def __init__(self, code, message, details=None):
        super().__init__(message)
        try:
            self.code = Status(code)
        except ValueError:
            self.code = int(code)
        self.message = message
        self.details = details

    def __str__(self):
        return str(self.message)

    def __reduce__(self):
        # Errors cross process boundaries (multiprocessing pools). The default reduction calls
        # the class with args, which holds only the message and which a constructor of another
        # signature (a subclass's, or this one's) refuses; rebuild without calling the
        # constructor and restore every attribute, a subclass's extra ones included.
        return (_rebuild_error, (type(self), dict(self.__dict__)))


class Cancelled(Error):
    """Raised by module code that saw a cancel request: the call ends with CANCELLED."""

    def __init__(self, message="cancelled", details=None):
        super().__init__(Status.CANCELLED, message, details)


class Host:
    """What a module may ask of the runtime. backend does the work: log(level, message),
    log_enabled(level), cancel_requested() and get_service(name, major)."""

    def __init__(self, backend):
        self._backend = backend

    def log(self, level, message):
        """Writes a log record of the module's step at a LogLevel."""
        self._backend.log(int(level), str(message))

    def log_enabled(self, level):
        """True when a record at that level would be kept: skip building costly messages."""
        return bool(self._backend.log_enabled(int(level)))

    def cancel_requested(self):
        """True once the run asked the call to end: poll it in long loops and raise Cancelled."""
        return bool(self._backend.cancel_requested())

    def get_service(self, name, major):
        """The runtime service name@major that the module declares: a SimCore for
        ("praenora.sim-core", 0), a ModelConversion for ("praenora.model-conversion", 0), an
        ArrayStore for ("praenora.array-store", 0), or None when the host has none (an optional
        service without a provider, one the module does not declare, or one withdrawn from the
        instance). Any other pair raises Error(Status.UNSUPPORTED), as does a table that cannot be
        used; a name that is not a str or a major that is not an int (a bool is refused) raises
        TypeError, a negative major ValueError.

        Get the service in a call, once (in __init__), and keep it: on a thread that module code
        starts no call runs, and get_service raises Error(Status.INVALID_STATE) there, as it does
        during a call that has no module host (an object created without one, called without
        one)."""
        _services.check(name, major)
        return self._backend.get_service(name, major)


class CreateContext:
    """What a module's constructor gets: host (a Host) and document (the create document: the
    step's name, its parameters, the run's identity and the step's directories, as a dict).

    document["directories"] is {"base", "work", "work_root"}, absolute paths: the module resolves
    the relative paths of its parameters against "base", writes only below "work", its own work
    directory, which exists, and reads the model that an input names by an "href" and a "sha256"
    with read_href(href, sha256, document["directories"]["work_root"]), "work_root" holding the
    work directory of every step.
    """

    def __init__(self, host, document):
        self.host = host
        self.document = document


class Module:
    """The base class of Python modules. Override invoke; the other methods are optional.

    A class method self_test(host) -> {"passed": bool, "checks": [...]} may be defined when the
    module is built with a self test.
    """

    def __init__(self, context):
        self.context = context

    def initialize(self, document):
        """Starts a run: document holds the run's fingerprint and seed, and the time settings."""

    def invoke(self, document):
        """One call of the step: the invocation document in, the result document out."""
        raise Error(Status.UNSUPPORTED, "the module does not define invoke")

    def finalize(self):
        """Ends the run; release what initialize or invoke acquired."""

    def diagnostics(self):
        """A dict of facts about the module's state, for status reports."""
        return {}

    @classmethod
    def _praenora_adapter(cls, args, host=None):
        """The runtime's entry point for the class; module code never calls or overrides it.

        Returns the adapter object of praenora.sdk._adapter for cls. args is {"create": <create
        document>}; with "create" absent or null (or args null) the adapter is class-only and
        serves self_test() alone. The runtime calls it by the name
        "<package.module:Class>._praenora_adapter", so the class's own top-level package is the
        one the runtime imports, and the one whose location it checks. host is not given by the
        runtime; praenora.sdk.testing gives the Host of its FakeHost.
        """
        from . import _adapter  # _adapter imports this module

        return _adapter.adapter_of(cls, args, host)


# _services imports the names above.
from . import _services  # noqa: E402
from ._array_store import ArraySession, ArrayStore, StoreReader, StoreWriter  # noqa: E402
from ._services import ModelConversion, SimCore  # noqa: E402
from ._href import read_href  # noqa: E402
