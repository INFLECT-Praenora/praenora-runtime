"""praenora_sim_core: the Python side of the provider sim-core, which offers the simulation core
service (docs/specs/sim-core-service.md) with the simulation library in the process's interpreter.

The provider's glue creates one Service for the process, with the document null, calls describe()
once when it starts and simulate() for each call of the service's table. The glue has checked the
request's structure, its sizes and the model's text (steps 1 to 5 of the order of work); the Service
does what depends on the installed library (step 6), then, holding its lock, polls the call's
cancellation (7), reads an SBML text with libsbml (8), applies the rule for engines that cannot
share a process (9) and runs the simulation (10). Nothing of the library is imported before the
Service is created, so that its slow import is part of the provider's start and no module's call
waits for it.
"""

import threading

from praenora.sdk import Cancelled, LogLevel
from praenora.sdk import _runtime

from . import adapter

__all__ = ["Service"]


class Service:
    """The provider's object: one per process."""

    def __init__(self, document, library=None, clash=None):
        self.library = adapter.load_library() if library is None else library
        self.clash = adapter.PROCESS_CLASH if clash is None else clash
        self._description = adapter.describe_document(self.library)
        # A simulation runs alone: the engines of the library keep state that two threads share.
        self._lock = threading.Lock()

    def describe(self, document):
        """{"model_kinds", "engines", "sbml_engines", "default_engine"}: the same every time."""
        return self._description

    def simulate(self, document):
        """Runs one simulation: document is {"request": <the checked request>, "model_text": <the
        text of an sbml or antimony model, null for another kind>}; returns the result document."""
        request = document["request"]
        kind = request["model"]["kind"]
        library = self.library
        description = self._description

        # What comes out of the library's call can mean that it refused the model; an exception
        # of the adapter's own code is a defect, whatever its type.
        with adapter.mapped(refused=False):
            adapter.check_supported(library, description, request)

            host = _runtime.current_host()
            with self._lock:
                # Once, when the call holds the lock: a call that waited behind another simulation
                # still sees a cancellation that arrived while it waited.
                if host is not None and host.cancel_requested():
                    raise Cancelled("the call was cancelled before the simulation started")
                if kind == "sbml":
                    adapter.check_sbml_text(library, document["model_text"])
                model, kwargs = adapter.call_arguments(
                    library, request, document.get("model_text"), description)
                engine = adapter.resolved_engine(request, description)
                self.clash.check_and_record(kind, engine)
                if host is not None:
                    host.log(LogLevel.DEBUG, "simulating a %s model with the engine %s on %d "
                             "points" % (kind, engine, adapter.grid_points(request)))
                with adapter.mapped(refused=True):
                    result = library.contract.simulate(model, **kwargs)
                return adapter.result_document(library, result, request, description)
