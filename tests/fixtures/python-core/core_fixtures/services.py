"""Services: looks up and calls the runtime services praenora.sim-core@0 and
praenora.model-conversion@0 through praenora.sdk, as a Python module does. The constructor gets
the services that document["get"] names and keeps them."""

import threading

from praenora import sdk
from praenora.sdk import _runtime

SIM_CORE = "praenora.sim-core"
MODEL_CONVERSION = "praenora.model-conversion"


def _failure(error):
    """An sdk.Error as a document: its type, code, message and details."""
    return {"error": type(error).__name__, "code": int(error.code), "message": error.message,
            "details": error.details}


class Services:
    def __init__(self, document):
        self.host = sdk.Host(_runtime.backend())
        self.kept = {}
        for name in (document or {}).get("get", []):
            self.kept[name] = self.host.get_service(name, 0)

    def _service(self, document, name):
        """The kept service when document["kept"] is true, otherwise one got in this call."""
        if document.get("kept"):
            return self.kept[name]
        return self.host.get_service(name, 0)

    def lookup(self, document):
        """What the native get_service reports for document["name"] and document["major"]: the
        kind, and the reason of an unusable table or the type name of a usable one's value."""
        kind, value = _runtime.native().get_service(document["name"], document.get("major", 0))
        if value is not None and not isinstance(value, str):
            value = type(value).__name__
        return {"kind": kind, "value": value}

    def wrapped(self, document):
        """What Host.get_service gives for document["name"]: the wrapper's type name, None, or
        the error it raised."""
        try:
            service = self.host.get_service(document["name"], 0)
        except sdk.Error as error:
            return _failure(error)
        return None if service is None else type(service).__name__

    def keep(self, document):
        """Gets document["name"] in this call and keeps it: whether there was one."""
        self.kept[document["name"]] = self.host.get_service(document["name"], 0)
        return self.kept[document["name"]] is not None

    def describe(self, document):
        return self._service(document, document["name"]).describe()

    def simulate(self, document):
        """simulate(document["request"], document.get("model")), then a record "after simulate":
        the call's host is the target again once a call made inside the service has ended."""
        result = self._service(document, SIM_CORE).simulate(document["request"],
                                                            document.get("model"))
        self.host.log(sdk.LogLevel.INFO, "after simulate")
        return result

    def convert(self, document):
        """convert(document["options"], document["source"]) as {"text", "report"}; an error it
        raises as a document, or raised again when document["raise"] is true."""
        conversion = self._service(document, MODEL_CONVERSION)
        try:
            text, report = conversion.convert(document["options"], document["source"])
        except sdk.Error as error:
            if document.get("raise"):
                raise
            return _failure(error)
        return {"text": text, "report": report}

    def on_thread(self, document):
        """On a thread that this method starts, where no call runs: the kind the native
        get_service reports, the error Host.get_service raises, and the result of the kept
        SimCore's simulate(document["request"])."""
        seen = {}
        kept = self.kept[SIM_CORE]

        def work():
            try:
                seen["kind"] = _runtime.native().get_service(SIM_CORE, 0)[0]
                try:
                    self.host.get_service(SIM_CORE, 0)
                    seen["wrapped"] = None
                except sdk.Error as error:
                    seen["wrapped"] = _failure(error)
                seen["simulate"] = kept.simulate(document["request"])
            except BaseException as error:  # reported to the test, not lost with the thread
                seen["thread_error"] = repr(error)

        thread = threading.Thread(target=work)
        thread.start()
        thread.join()
        return seen

    def misuse(self, document):
        """The exception type name that each misuse of the native functions raises (None when it
        raises nothing): a table of the other service, another object, arguments that are not
        bytes, a name or a major the native module does not read."""
        native = _runtime.native()
        sim_core = native.get_service(SIM_CORE, 0)[1]
        conversion = native.get_service(MODEL_CONVERSION, 0)[1]
        attempts = {
            "sim_core_describe_conversion": lambda: native.sim_core_describe(conversion),
            "sim_core_simulate_conversion": lambda: native.sim_core_simulate(conversion, b"{}",
                                                                             b""),
            "model_conversion_describe_sim_core": lambda: native.model_conversion_describe(
                sim_core),
            "model_conversion_convert_sim_core": lambda: native.model_conversion_convert(
                sim_core, b"{}", b""),
            "sim_core_describe_object": lambda: native.sim_core_describe(object()),
            "sim_core_simulate_str": lambda: native.sim_core_simulate(sim_core, "{}", b""),
            "model_conversion_convert_none": lambda: native.model_conversion_convert(
                conversion, b"{}", None),
            "get_service_other_name": lambda: native.get_service("praenora.simulation", 0),
            "get_service_other_major": lambda: native.get_service(SIM_CORE, 1),
            "get_service_negative_major": lambda: native.get_service(SIM_CORE, -1),
        }
        seen = {}
        for name, attempt in attempts.items():
            try:
                attempt()
                seen[name] = None
            except Exception as error:
                seen[name] = type(error).__name__
        return seen
