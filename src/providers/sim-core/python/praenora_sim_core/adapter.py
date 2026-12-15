"""The functions of the provider sim-core's Python side (docs/specs/sim-core-service.md).

The adapter turns the service's checked request into a call of the simulation library's
simulate() and the library's result into the service's result document. Everything here is a
function of its arguments but the engine clash record, so the tests run it against stub libraries
with the standard library only: nothing imports the library at module level, and `library` is a
small namespace of the library's modules (contract, engines and models_db, which is None when it
cannot be imported) and of the environment's libsbml (None when it cannot be imported), with which
the adapter reads an SBML text before the library sees it.

The library comes in the shapes of its releases, and the adapter tells them apart by what a shape
has (dataclasses.fields, hasattr, inspect.signature), never by a version: a request without the
member of a check, a table of the engines that run SBML (the capability table of a newer shape, the
runner table of an older one, or none), a verification report that has the card's report or not,
and a failed cross-engine run that a newer shape reports in the notes and an older one leaves as a
string in the results.

One meaning whichever shape is installed: the results hold the time and the observables only, a
cross-engine check that cannot run is a note and fails `passed`, a cross engine that equals the
engine never reaches the library, and `ran`, `finite` and `passed` follow the service's rules.
"""

import contextlib
import dataclasses
import importlib
import inspect
import math
import threading
import traceback
from types import SimpleNamespace

from praenora.sdk import Error, Status

LIBRARY = "viva_simulation_core"

# The service's defaults (docs/specs/sim-core-service.md#request).
DEFAULT_DURATION = 3600.0
DEFAULT_INTERVAL = 60.0
DEFAULT_VERIFY = ("ran", "finite", "admissible")

# The members of a request that are members of the library's request, in the order in which the
# service checks them.
MEMBERS = ("duration", "interval", "observables", "engine", "parameters", "verify", "bounds",
           "cross_engine", "tolerance")

# The kinds of model that engines run as SBML in this process, and the kinds the library translates
# from Antimony with the engine below, in this process, before the engine runs (a curated model's
# card is Antimony text).
GUARDED_KINDS = ("sbml", "antimony", "curated")
TRANSLATED_KINDS = ("antimony", "curated")
TRANSLATING_ENGINE = "tellurium"


def load_library(name=LIBRARY):
    """Imports the simulation library (slow, so the provider does it once, when it starts) and
    libsbml, which reads an SBML text before the library does."""
    contract = importlib.import_module(name + ".contract")
    engines = importlib.import_module(name + ".engines")
    try:
        models_db = importlib.import_module(name + ".models_db")
    except ImportError:
        models_db = None
    try:
        libsbml = importlib.import_module("libsbml")
    except ImportError:
        libsbml = None
    return SimpleNamespace(contract=contract, engines=engines, models_db=models_db,
                           libsbml=libsbml)


# describe -----------------------------------------------------------------------------------


def _by_bytes(names):
    """The names without duplicates, sorted by their UTF-8 bytes."""
    return sorted(set(names), key=lambda name: name.encode("utf-8", "surrogatepass"))


def request_fields(library):
    """The names of the members of the library's request."""
    return {member.name for member in dataclasses.fields(library.contract.SimulationRequest)}


def _curated_available(models_db):
    available = getattr(models_db, "available", None)
    if not callable(available):
        return False
    try:
        return bool(available())
    except Exception:  # noqa: BLE001 - a database that cannot say is not there
        return False


def describe_document(library):
    """The service's description of the installed library: the model kinds it offers, the engines
    it can run, those that run SBML models (None when the library cannot say) and the default
    engine. Lists are sorted by UTF-8 bytes; composites are never offered (the library resolves
    them from the process's working directory), curated models only with their database."""
    contract, engines = library.contract, library.engines
    fields = request_fields(library)
    kinds = ["sbml"]
    if "model_format" in fields:
        kinds.append("antimony")
    if _curated_available(library.models_db):
        kinds.append("curated")

    available = list(engines.available_engines())
    applicable = getattr(engines, "applicable_engines", None)
    if callable(applicable):
        sbml_engines = list(applicable("sbml"))
    elif hasattr(contract, "_RUNNERS"):
        sbml_engines = [engine for engine in available if engine in contract._RUNNERS]
    else:
        sbml_engines = None
    # sbml_engines is a subset of engines: an engine that only runs SBML models is an engine too.
    names = _by_bytes([*available, *(sbml_engines or [])])
    sbml_sorted = None if sbml_engines is None else _by_bytes(sbml_engines)

    candidates = names if sbml_sorted is None else sbml_sorted
    if not candidates:
        raise Error(Status.UNSUPPORTED,
                    "the simulation library has no installed engine that runs SBML models",
                    {"reason": "engine-not-installed"})
    default = None
    for member in dataclasses.fields(contract.SimulationRequest):
        if member.name == "engine" and member.default is not dataclasses.MISSING:
            default = member.default
    if default not in candidates:
        default = candidates[0]
    return {"model_kinds": _by_bytes(kinds), "engines": names, "sbml_engines": sbml_sorted,
            "default_engine": default}


# What the library cannot do (step 6 of the order of work) -----------------------------------


def _unsupported(message, **details):
    return Error(Status.UNSUPPORTED, message, details)


def gate_engine(library, engine, pointer="/engine", description=None):
    """Raises UNSUPPORTED when the engine is not installed or does not apply to an SBML model.
    The library's capability table decides when it has one; without it, the description does."""
    capability = getattr(library.engines, "engine_capability", None)
    if callable(capability):
        try:
            answer = capability("sbml", engine)
        except ValueError:  # the library does not know the name at all
            answer = "not_installed"
        if answer == "available":
            return
        reason = "engine-not-applicable" if answer == "not_applicable" else "engine-not-installed"
    else:
        description = describe_document(library) if description is None else description
        if engine not in description["engines"]:
            reason = "engine-not-installed"
        elif description["sbml_engines"] is not None and engine not in description["sbml_engines"]:
            reason = "engine-not-applicable"
        else:
            return
    if reason == "engine-not-installed":
        raise _unsupported("the engine %r is not installed" % engine, reason=reason,
                           pointer=pointer, engine=engine)
    raise _unsupported("the engine %r does not apply to this model" % engine, reason=reason,
                       pointer=pointer, engine=engine)


def _accepts_scenario(library):
    try:
        return "scenario" in inspect.signature(library.contract.simulate).parameters
    except (TypeError, ValueError):
        return False


def check_supported(library, description, request):
    """Step 6: the kind, the engine, the cross engine, the members the library lacks, then, for an
    SBML text, libsbml, without which the text cannot be checked (check_sbml_text)."""
    model = request["model"]
    kind = model["kind"]
    if kind not in description["model_kinds"]:
        raise _unsupported("the provider does not offer the model kind %r" % kind,
                           reason="model-kind", pointer="/model/kind",
                           model_kinds=list(description["model_kinds"]))
    if "engine" in request:
        gate_engine(library, request["engine"], "/engine", description)
    if "cross_engine" in request:
        gate_engine(library, request["cross_engine"], "/cross_engine", description)
    if "scenario" in model and not _accepts_scenario(library):
        raise _unsupported("the installed library takes no scenario", reason="member",
                           pointer="/model/scenario")
    fields = request_fields(library)
    for name in MEMBERS:
        if name in request and name not in fields:
            raise _unsupported("the installed library has no request member %r" % name,
                               reason="member", pointer="/" + name)
    if kind == "sbml" and getattr(library, "libsbml", None) is None:
        raise _unsupported("the provider cannot check the text of an sbml model, since the module "
                           "libsbml cannot be imported; a text that uses comp or requires a "
                           "package is never passed on unchecked", reason="model-check")


# The SBML text (step 8) ---------------------------------------------------------------------

# Space, tab, line feed, vertical tab, form feed and carriage return.
WHITE_SPACE = " \t\n\v\f\r"


def sbml_document(text):
    """What an XML reader reads of an SBML text: the text without its byte order mark and the
    white space before its first '<' (the shared checks made sure that '<' comes next)."""
    rest = text[1:] if text.startswith("\ufeff") else text
    return rest.lstrip(WHITE_SPACE)


def check_sbml_text(library, text):
    """Refuses an SBML text whose document, as libsbml reads it, declares the package comp in any
    form (a namespace of the sbml element whose URI holds "/comp/", required or not, in any level),
    whose external model definitions name other documents by URI or path, or requires a package
    (Level 3, where packages exist): DATA_INVALID, details.reason "model", details.rule "comp" or
    "package" and details.package, the package's namespace, as the simulation service and the model
    conversion service refuse such documents. The library never sees such a text."""
    document = library.libsbml.readSBMLFromString(sbml_document(text))
    namespaces = document.getNamespaces()
    names = document.getSBMLNamespaces()
    core = names.getURI() if names is not None else ""
    uris = [] if namespaces is None else [namespaces.getURI(i)
                                          for i in range(namespaces.getLength())]
    for uri in uris:
        if uri != core and "/comp/" in uri:
            raise Error(Status.DATA_INVALID,
                        "the sbml model's document declares the package comp (%s), whose "
                        "documents can name other documents by URI or path" % uri,
                        {"reason": "model", "rule": "comp", "package": uri})
    if document.getLevel() < 3:
        return
    for uri in uris:
        if uri != core and document.getPackageRequired(uri):
            raise Error(Status.DATA_INVALID,
                        "the sbml model's document requires the SBML Level 3 package %s" % uri,
                        {"reason": "model", "rule": "package", "package": uri})


# The call -----------------------------------------------------------------------------------


def resolved_engine(request, description):
    return request.get("engine") or description["default_engine"]


def verify_asked(request):
    return tuple(request.get("verify", DEFAULT_VERIFY))


def call_arguments(library, request, model_text, description=None):
    """The `model` argument and the keyword arguments of the library's simulate().

    The text of an `sbml` or `antimony` model is passed with a line feed appended when it has none,
    so that the library never reads a one-line text as the id of a composite or the path of a
    file. A `curated` model is its slug (and its scenario, when the library takes one). The grid is
    always the service's, so the card of a curated model names the observables and no more. The
    check `finite` is made by the adapter, and a cross engine equal to the engine is not passed."""
    description = describe_document(library) if description is None else description
    model = request["model"]
    kind = model["kind"]
    engine = resolved_engine(request, description)
    kwargs = {
        "duration": float(request.get("duration", DEFAULT_DURATION)),
        "interval": float(request.get("interval", DEFAULT_INTERVAL)),
        "engine": engine,
        "verify": tuple(check for check in verify_asked(request) if check != "finite"),
    }
    if "observables" in request:
        kwargs["observables"] = list(request["observables"])
    if "parameters" in request:
        kwargs["parameters"] = dict(request["parameters"])
    if "bounds" in request:
        kwargs["bounds"] = {name: list(bounds) for name, bounds in request["bounds"].items()}
    if "tolerance" in request:
        kwargs["tolerance"] = float(request["tolerance"])
    if request.get("cross_engine", engine) != engine:
        kwargs["cross_engine"] = request["cross_engine"]
    if kind == "antimony":
        kwargs["model_format"] = "antimony"
    fields = request_fields(library)
    kwargs = {name: value for name, value in kwargs.items() if name in fields}

    if kind == "curated":
        slug = model["id"]
        is_slug = getattr(library.models_db, "is_slug", None)
        if callable(is_slug) and not is_slug(slug):
            text = "no curated model %r" % slug
            raise Error(Status.DATA_INVALID, text, {"engine_error": text})
        if "scenario" in model:
            kwargs["scenario"] = model["scenario"]
        return slug, kwargs
    text = model_text if "\n" in model_text else model_text + "\n"
    return text, kwargs


def grid_points(request):
    """The service's number of time points: max(2, round(duration / interval) + 1)."""
    duration = float(request.get("duration", DEFAULT_DURATION))
    interval = float(request.get("interval", DEFAULT_INTERVAL))
    return max(2, round(duration / interval) + 1)


# The engine clash (step 9) ------------------------------------------------------------------


class EngineClash:
    """The record of the first engine that ran a model of a guarded kind in this process.

    Two engines that link the same C library statically can crash a process that loads both, so a
    later request for another engine is refused (docs/specs/sim-core-service.md). An antimony or
    curated model is translated with tellurium in this process, so another engine for it is a clash
    from the start. The record and the comparison are one step, under a lock."""

    def __init__(self):
        self._lock = threading.Lock()
        self._engine = None

    @property
    def engine(self):
        with self._lock:
            return self._engine

    def check_and_record(self, kind, engine):
        if kind not in GUARDED_KINDS:
            return
        with self._lock:
            if kind in TRANSLATED_KINDS and engine != TRANSLATING_ENGINE:
                raise self._clash(engine, TRANSLATING_ENGINE,
                                  "a model of the kind %r is translated with the engine %r in "
                                  "this process" % (kind, TRANSLATING_ENGINE))
            if self._engine is None:
                self._engine = engine
            elif self._engine != engine:
                raise self._clash(engine, self._engine,
                                  "the engine %r ran an SBML model in this process" % self._engine)

    @staticmethod
    def _clash(engine, in_use, why):
        return Error(
            Status.INVALID_STATE,
            "the engine %r cannot run this model in this process: %s, and two engines can crash "
            "a process that loads both; run the step in a module host (isolation: process)"
            % (engine, why),
            {"reason": "engine-clash", "engine": engine, "engine_in_use": in_use})


PROCESS_CLASH = EngineClash()


# Failures -----------------------------------------------------------------------------------


def _text_of(exception):
    return str(exception) or type(exception).__name__


def _type_name(exception):
    kind = type(exception)
    return kind.__name__ if kind.__module__ == "builtins" else "%s.%s" % (kind.__module__,
                                                                          kind.__qualname__)


def _is_refusal(exception):
    """Whether an exception of the library says that it refused the model: a ValueError, a
    RuntimeError or a LookupError (the engines' and the library's), or an exception of exactly the
    type Exception, which is what tellurium raises for an Antimony text that does not parse. A
    subclass outside those (an OSError, an ImportError, a NotImplementedError, an exception of the
    library's own) is a failure, not a refusal."""
    if type(exception) is Exception:
        return True
    return (isinstance(exception, (ValueError, RuntimeError, LookupError))
            and not isinstance(exception, (NotImplementedError, RecursionError)))


def map_exception(exception, refused=True):
    """The Error of an exception: a model the library or the engine refuses is DATA_INVALID,
    memory RESOURCE_EXHAUSTED, anything else INTERNAL with its traceback. A praenora.sdk.Error is
    kept as it is. `refused` says that the exception came out of the library's own call: only
    there can an exception mean that the model was refused; one from the adapter's own code is a
    defect (INTERNAL) whatever its type."""
    if isinstance(exception, Error):
        return exception
    text = _text_of(exception)
    if isinstance(exception, MemoryError):
        return Error(Status.RESOURCE_EXHAUSTED, "out of memory: %s" % text, {"engine_error": text})
    if refused and _is_refusal(exception):
        return Error(Status.DATA_INVALID, "the model was refused: %s" % text,
                     {"engine_error": text})
    lines = [line for chunk in traceback.format_exception(exception) for line in chunk.splitlines()]
    return Error(Status.INTERNAL, "%s: %s" % (_type_name(exception), text),
                 {"engine_error": text, "traceback": lines})


@contextlib.contextmanager
def mapped(refused):
    """Runs a block whose exceptions become the call's Error (map_exception); `refused` is true
    only around the call of the library."""
    try:
        yield
    except Exception as exception:  # noqa: BLE001 - mapped to the call's status
        error = map_exception(exception, refused)
        if error is exception:
            raise
        raise error from exception


# The result ---------------------------------------------------------------------------------


def _number(value):
    """A finite float, or None for None and for a number that is not finite (numpy scalars too)."""
    if value is None:
        return None
    number = float(value)
    return number if math.isfinite(number) else None


def _series(values):
    return None if values is None else [_number(value) for value in values]


def _plain(value):
    """A value of the library as a JSON value: finite numbers, lists and objects."""
    if value is None or isinstance(value, (bool, str)):
        return value
    if isinstance(value, int):
        return int(value)
    if isinstance(value, float):
        return _number(value)
    if isinstance(value, dict):
        return {str(key): _plain(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [_plain(item) for item in value]
    tolist = getattr(value, "tolist", None)
    if callable(tolist):
        return _plain(tolist())
    raise TypeError("a value of type %s is not a JSON value" % type(value).__name__)


def result_document(library, result, request, description=None):
    """The service's result document of the library's result.

    The result is read as a dataclass: its results, its verification and nothing else (the
    library's own record of the run is not part of the service; `settings` says what the run used,
    from the request). `ran`, `finite` and `passed` follow the service's rules, so the library's own
    only decide what they alone can: the admissible ranges of the bounds the request names, the
    comparison of the two runs and the report on a card."""
    description = describe_document(library) if description is None else description
    engine = resolved_engine(request, description)
    fields = dataclasses.asdict(result)
    raw_verification = fields.get("verification") or {}
    asked = verify_asked(request)

    results = {}
    cross_error = None
    observables = request.get("observables") or ()
    for name, series in (fields.get("results") or {}).items():
        if name == "_cross_error" and name not in observables:
            cross_error = str(series)  # an older library keeps a failed check here
            continue
        results[str(name)] = _series(series)
    for name in observables:  # an observable the library left out has no values
        if name != "time":
            results.setdefault(name, None)

    ran = any(name != "time" and series for name, series in results.items())
    finite = True
    if "finite" in asked:
        finite = all(value is not None for name, series in results.items()
                     if name != "time" and series is not None for value in series)
    admissible = None
    if "admissible" in asked:
        named = request.get("bounds") or {}
        admissible = {str(name): bool(ok)
                      for name, ok in (raw_verification.get("admissible") or {}).items()
                      if name in named}

    cross_engine = None
    raw_cross = raw_verification.get("cross_engine")
    if isinstance(raw_cross, dict):
        compared = raw_cross.get("compared")
        cross_engine = {
            "engine": str(raw_cross.get("engine", request.get("cross_engine"))),
            "max_rel_diff": _number(raw_cross.get("max_rel_diff")),
            "within_tolerance": bool(raw_cross.get("within_tolerance")),
            "compared": None if compared is None else [str(name) for name in compared],
        }
    notes = [str(note) for note in raw_verification.get("notes") or []]
    cross_name = request.get("cross_engine")
    failure = None
    if cross_name is not None and cross_name == engine:
        failure = ("cross engine equals primary engine (%s), so it is not an independent check"
                   % engine)
    elif cross_name is not None and cross_engine is None:
        failure = cross_error or "the library reported no result of the check"
    if failure is not None:
        prefix = "cross-engine check (%s) could not run: " % cross_name
        if not any(note.startswith(prefix) for note in notes):
            notes.append(prefix + failure)

    reproduces_card = _plain(raw_verification.get("reproduces_card"))
    passed = ran and finite
    if admissible is not None:
        passed = passed and all(admissible.values())
    if cross_engine is not None:
        passed = passed and cross_engine["within_tolerance"]
    if failure is not None:
        passed = False
    if isinstance(reproduces_card, dict):
        passed = passed and bool(reproduces_card.get("passed"))

    return {
        "engine": engine,
        "results": results,
        "settings": {
            "model_kind": request["model"]["kind"],
            "engine": engine,
            "cross_engine": cross_name,
            "duration": float(request.get("duration", DEFAULT_DURATION)),
            "interval": float(request.get("interval", DEFAULT_INTERVAL)),
            "observables": None if "observables" not in request else list(request["observables"]),
            "parameters": dict(request.get("parameters") or {}),
        },
        "verification": {
            "admissible": admissible,
            "cross_engine": cross_engine,
            "finite": finite,
            "notes": notes,
            "passed": bool(passed),
            "ran": ran,
            "reproduces_card": reproduces_card,
        },
    }
