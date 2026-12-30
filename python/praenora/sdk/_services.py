"""The runtime services that Python modules call: praenora.sim-core@0,
praenora.model-conversion@0 and praenora.array-store@0, whose classes are in _array_store.py.

Host.get_service returns a SimCore, a ModelConversion or an ArrayStore. Each wraps a service table
that the core's native module found through the host API of the call that runs on the calling
thread; the native functions take and return bytes, and the classes here write the arguments, read
the results and raise the errors. A table lives as long as the process, so the objects stay valid;
they refuse pickling, since a table means nothing in another process.
"""

from . import Cancelled, Error, Status, _runtime

SIM_CORE = "praenora.sim-core"
MODEL_CONVERSION = "praenora.model-conversion"

# What the native module's get_service(name, major) reports, as (kind, value).
_NO_CALL = 0  # no call runs on the calling thread, or it has no module host: none to ask
_NO_TABLE = 1  # the host has no table for the service
_UNUSABLE = 2  # the table cannot be used; value is the reason
_TABLE = 3  # value is the table, for the wrapper


def _raise_failure(function_name, status, error_bytes):
    """Raises the failure of a service function that returned status (not OK): Cancelled for
    CANCELLED, otherwise Error with status as its code. The message and the details come from
    the error document error_bytes when it is a JSON object that has them (details only when it
    is an object); otherwise the message names the function and the status."""
    message = None
    details = None
    try:
        document = _runtime.load_document(bytes(error_bytes).decode("utf-8"))
    except (ValueError, RecursionError):
        document = None
    if isinstance(document, dict):
        if isinstance(document.get("message"), str) and document["message"]:
            message = document["message"]
        if isinstance(document.get("details"), dict):
            details = document["details"]
    if message is None:
        try:
            status_name = " (%s)" % Status(status).name
        except ValueError:
            status_name = ""
        message = "%s failed with status %d%s" % (function_name, status, status_name)
    if status == Status.CANCELLED:
        raise Cancelled(message, details)
    raise Error(status, message, details)


def _utf8(text, what):
    """text (a str) as UTF-8 bytes; Error INVALID_ARGUMENT for a lone surrogate."""
    try:
        return text.encode("utf-8")
    except UnicodeEncodeError as error:
        raise Error(Status.INVALID_ARGUMENT, "%s is not valid UTF-8 text: %s"
                    % (what, _runtime.exception_text(error))) from error


def _document_argument(value, what):
    """value as the bytes of a compact JSON document; Error INVALID_ARGUMENT when JSON cannot
    hold it."""
    try:
        text = _runtime.dump_document(value)
    except (TypeError, ValueError, RecursionError) as error:
        raise Error(Status.INVALID_ARGUMENT, "%s is not a JSON document: %s"
                    % (what, _runtime.exception_text(error))) from error
    return _utf8(text, what)


def _text_argument(value, what, none_allowed=False):
    """A str as UTF-8, a bytes-like object as its bytes, and None (where allowed) as empty."""
    if value is None and none_allowed:
        return b""
    if isinstance(value, str):
        return _utf8(value, what)
    if isinstance(value, bytes):
        return value
    try:
        return memoryview(value).tobytes()
    except TypeError:
        raise TypeError("%s must be str or a bytes-like object%s, not %s"
                        % (what, " or None" if none_allowed else "",
                           type(value).__name__)) from None


def _document_result(data, what):
    """The JSON document data (bytes) as Python values; Error INTERNAL when it is not one."""
    try:
        return _runtime.load_document(bytes(data).decode("utf-8"))
    except (ValueError, RecursionError) as error:
        raise Error(Status.INTERNAL, "%s is not a JSON document: %s"
                    % (what, _runtime.exception_text(error))) from error


class _Service:
    """What the services share: the native module, the table and the refusal to pickle."""

    def __init__(self, native, capsule):
        self._native = native
        self._capsule = capsule

    def __reduce__(self):
        raise TypeError("a %s cannot be pickled: its service table belongs to this process"
                        % type(self).__name__)

    def _describe(self, function, function_name):
        status, out = function(self._capsule)
        if status != Status.OK:
            _raise_failure(function_name, status, b"")
        return _document_result(out, "the result of " + function_name)


class SimCore(_Service):
    """The service praenora.sim-core@0 (sim-core-service.md), from Host.get_service. native is
    the core's native module and capsule the table it found."""

    def describe(self):
        """The service's description: {"service", "version", "engine", "model_kinds",
        "engines", "sbml_engines", "default_engine"}."""
        return self._describe(self._native.sim_core_describe, SIM_CORE + ".describe")

    def simulate(self, request, model=None):
        """Runs one simulation and returns the result document {"results", "engine",
        "verification", "settings"}. request is the request document (a dict), model the model's
        text: a str (written as UTF-8), a bytes-like object (passed as it is), or None for the
        kinds without one ("composite", "curated"). Before the call, a request that JSON cannot
        hold, or a str with a lone surrogate in the request or the model, raises
        Error(Status.INVALID_ARGUMENT), and a model of any other type TypeError. A failure of the
        service raises Error with its code, message and details, or Cancelled."""
        function_name = SIM_CORE + ".simulate"
        request_bytes = _document_argument(request, "the request of " + function_name)
        model_bytes = _text_argument(model, "the model of " + function_name, none_allowed=True)
        status, result, error = self._native.sim_core_simulate(self._capsule, request_bytes,
                                                               model_bytes)
        if status != Status.OK:
            _raise_failure(function_name, status, error)
        return _document_result(result, "the result of " + function_name)


class ModelConversion(_Service):
    """The service praenora.model-conversion@0 (model-conversion-service.md), from
    Host.get_service. native is the core's native module and capsule the table it found."""

    def describe(self):
        """The service's description: {"service", "version", "engine", "conversions"}."""
        return self._describe(self._native.model_conversion_describe,
                              MODEL_CONVERSION + ".describe")

    def convert(self, options, source):
        """Translates one model source and returns (text, report): the translated text, a str,
        and the report {"from", "to", "module", "warnings"}. options is the options document
        {"from", "to", "module"?} (a dict); source a str (written as UTF-8) or a bytes-like
        object (passed as it is). Before the call, options that JSON cannot hold, or a str with a
        lone surrogate in the options or the source, raise Error(Status.INVALID_ARGUMENT), and a
        source of any other type, None included, TypeError. A failure of the service raises
        Error with its code, message and details, or Cancelled."""
        function_name = MODEL_CONVERSION + ".convert"
        options_bytes = _document_argument(options, "the options of " + function_name)
        source_bytes = _text_argument(source, "the source of " + function_name)
        status, text, report, error = self._native.model_conversion_convert(
            self._capsule, options_bytes, source_bytes)
        if status != Status.OK:
            _raise_failure(function_name, status, error)
        try:
            text = bytes(text).decode("utf-8")
        except UnicodeDecodeError as decode_error:
            raise Error(Status.INTERNAL, "the text of %s is not UTF-8: %s"
                        % (function_name, _runtime.exception_text(decode_error))) from decode_error
        return text, _document_result(report, "the report of " + function_name)


# _array_store imports the names above.
from ._array_store import ARRAY_STORE, ArrayStore  # noqa: E402

# The services Python modules call, by (name, major).
SERVICES = {(SIM_CORE, 0): SimCore, (MODEL_CONVERSION, 0): ModelConversion,
            (ARRAY_STORE, 0): ArrayStore}


def check(name, major):
    """Checks the arguments of Host.get_service: TypeError and ValueError for their types and
    values, Error UNSUPPORTED for a service that praenora.sdk does not map."""
    if not isinstance(name, str):
        raise TypeError("get_service() name must be str, not %s" % type(name).__name__)
    if isinstance(major, bool) or not isinstance(major, int):
        raise TypeError("get_service() major must be int, not %s" % type(major).__name__)
    if major < 0:
        raise ValueError("get_service() major must not be negative, not %d" % major)
    if (name, major) not in SERVICES:
        raise Error(Status.UNSUPPORTED,
                    "%s@%d cannot be called from Python: praenora.sdk maps %s"
                    % (name, major, ", ".join("%s@%d" % key for key in SERVICES)))


def get_service(native, name, major):
    """The service name@major through the native module native (the core's, or a test's): its
    wrapper, None when the host has no table, Error UNSUPPORTED for a table that cannot be used
    and Error INVALID_STATE on a thread where no call runs or during a call without a module
    host."""
    kind, value = native.get_service(name, major)
    if kind == _TABLE:
        return SERVICES[(name, major)](native, value)
    if kind == _NO_TABLE:
        return None
    if kind == _UNUSABLE:
        raise Error(Status.UNSUPPORTED, "the table of %s@%d cannot be used: %s"
                    % (name, major, value))
    if kind == _NO_CALL:
        raise Error(Status.INVALID_STATE,
                    "%s@%d: no call with a module host runs on this thread; get the service in "
                    "a call (in __init__) and keep it" % (name, major))
    raise Error(Status.INTERNAL, "the native get_service() returned the unknown kind %r"
                % (kind,))
