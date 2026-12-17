"""fx-py-service: calls the runtime services praenora.sim-core@0 and praenora.model-conversion@0,
which its manifest declares optional, through Host.get_service. __init__ gets the service that
the parameter action needs, once, and keeps it; each invoke then, by action:

  "simulate" (the default)  simulate(request, model) of praenora.sim-core@0, with the parameters
                            request (by default the composite test.decay of the fixture provider
                            test-sim-core, for a duration of 10 with an interval of 1) and model
                            (the model's text, by default None); output out is the result
  "convert"                 convert(options, source) of praenora.model-conversion@0, with the
                            parameters options and source; output out is {"text", "report"}
  "wait-then-simulate"      polls the host's cancel flag every 5 ms until it is raised (an error
                            after 10 s), then simulates as "simulate" does: the provider sees the
                            cancellation, and the sdk.Cancelled that simulate raises ends the call

Output out is {"missing": true} when the service is None: it did not resolve for the run. A
failure of a service is not caught: the call fails with the service's code, message and details.
"""

import time

from praenora import sdk

_DEFAULT_REQUEST = {
    "model": {"kind": "composite", "id": "test.decay"},
    "duration": 10,
    "interval": 1,
}

# The service of each action, (name, major).
_SERVICES = {
    "simulate": ("praenora.sim-core", 0),
    "wait-then-simulate": ("praenora.sim-core", 0),
    "convert": ("praenora.model-conversion", 0),
}

_WAIT_LIMIT_S = 10


class Service(sdk.Module):
    def __init__(self, context):
        super().__init__(context)
        parameters = context.document["parameters"]
        self.action = parameters.get("action", "simulate")
        if self.action not in _SERVICES:
            raise sdk.Error(sdk.Status.INVALID_ARGUMENT,
                            "fx-py-service: unknown action %r" % (self.action,))
        self.request = parameters.get("request", _DEFAULT_REQUEST)
        self.model = parameters.get("model")
        self.options = parameters.get("options")
        self.source = parameters.get("source")
        self.service = context.host.get_service(*_SERVICES[self.action])

    def invoke(self, document):
        if self.service is None:
            data = {"missing": True}
        elif self.action == "convert":
            text, report = self.service.convert(self.options, self.source)
            data = {"text": text, "report": report}
        else:
            if self.action == "wait-then-simulate":
                self._wait_for_cancel()
            data = self.service.simulate(self.request, self.model)
        return {"outputs": {"out": {"data": data}}}

    def _wait_for_cancel(self):
        end = time.monotonic() + _WAIT_LIMIT_S
        while not self.context.host.cancel_requested():
            if time.monotonic() >= end:
                raise sdk.Error(sdk.Status.INTERNAL,
                                "fx-py-service: no cancel request within %d s" % _WAIT_LIMIT_S)
            time.sleep(0.005)
