"""A stub of the contract of the newer library shape.

Its request has the member card_validation, its verification report has reproduces_card and the
cross-engine report has the member compared, verify() takes cross_error and puts a failed
cross-engine check into the notes, and simulate() keeps nothing of that check in the results.
The engines are tellurium, stub-second and stub-bound; engines.applicable_engines() names the
first two. A curated slug (models_db.is_slug) is run as the card's Antimony text.

The model text steers a call: RAISE_VALUE, RAISE_RUNTIME, RAISE_MEMORY, RAISE_TYPE and RAISE_BARE
(an exception of exactly the type Exception, as an Antimony text that does not parse raises) raise,
CROSS_FAIL makes the cross-engine run fail and CROSS_NAN gives it a difference
that is not a number. An observable named like a case below has the values
of that case, any other one decays. Every call is appended to CALLS.
"""

import math
from dataclasses import dataclass, field

from . import models_db

CALLS = []

DEFAULT_BOUNDS = {"MAP": [0, 300]}


@dataclass
class SimulationRequest:
    duration: float = 3600.0
    interval: float = 60.0
    observables: list = None
    engine: str = "tellurium"
    model_format: str = "sbml"
    parameters: dict = field(default_factory=dict)
    verify: tuple = ("ran", "finite", "admissible")
    bounds: dict = None
    cross_engine: str = None
    tolerance: float = 1.0e-3
    card_validation: dict = None


@dataclass
class VerificationReport:
    passed: bool
    ran: bool
    finite: bool
    admissible: dict = None
    cross_engine: dict = None
    reproduces_card: dict = None
    notes: list = field(default_factory=list)


@dataclass
class SimulationResult:
    results: dict
    engine: str
    wall_s: float
    verification: VerificationReport
    trace: dict


class Scalar32:
    """What a numpy scalar looks like to the adapter: not a float, but it converts to one."""

    def __init__(self, value):
        self.value = value

    def __float__(self):
        return float(self.value)

    def tolist(self):
        return float(self.value)


def _values(name, points):
    if name == "nan":
        return [math.nan] * points
    if name == "inf":
        return [math.inf] + [1.0] * (points - 1)
    if name == "scalars":
        return [Scalar32(0.5)] * points
    if name == "empty":
        return None
    if name == "MAP":
        return [500.0] * points
    return [10.0 * math.exp(-0.1 * i) for i in range(points)]


def _finite(results):
    for key, series in results.items():
        if key == "time" or series is None:
            continue
        if not all(math.isfinite(float(v)) for v in series):
            return False
    return True


def _admissible(results, request):
    bounds = {**DEFAULT_BOUNDS, **(request.bounds or {})}
    out = {}
    for key, series in results.items():
        if key == "time" or series is None or key not in bounds:
            continue
        lower, upper = bounds[key]
        out[key] = all((lower is None or float(v) >= lower) and (upper is None or float(v) <= upper)
                       for v in series)
    return out


def verify(results, request, cross=None, cross_error=None):
    checks = set(request.verify)
    ran = bool(results) and any(k != "time" and v for k, v in results.items())
    finite = _finite(results) if "finite" in checks else True
    admissible = _admissible(results, request) if "admissible" in checks else None
    cross_engine = None
    notes = []
    if cross is not None:
        compared = [k for k in results if k != "time" and results[k] and cross.get(k)]
        cross_engine = {"engine": request.cross_engine, "max_rel_diff": cross["max_rel_diff"],
                        "within_tolerance": cross["max_rel_diff"] <= request.tolerance,
                        "compared": compared}
    passed = ran and finite
    if admissible is not None:
        passed = passed and all(admissible.values())
    if cross_engine is not None:
        passed = passed and cross_engine["within_tolerance"]
    if cross_error is not None:
        notes.append("cross-engine check (%s) could not run: %s"
                     % (request.cross_engine, cross_error))
        passed = False
    reproduces_card = None
    if request.card_validation is not None:
        reproduces_card = {"passed": request.card_validation.get("passes", True),
                           "converged": True, "max_rel_change": 0.0, "checks": []}
        passed = passed and reproduces_card["passed"]
    return VerificationReport(passed=passed, ran=ran, finite=finite, admissible=admissible,
                              cross_engine=cross_engine, reproduces_card=reproduces_card,
                              notes=notes)


def simulate(model, request=None, *, scenario=None, **kwargs):
    CALLS.append({"model": model, "scenario": scenario, "kwargs": dict(kwargs)})
    if request is None and isinstance(model, str) and models_db.is_slug(model):
        model, kwargs = models_db.apply_to_request_kwargs(model, scenario, kwargs)
        kwargs.setdefault("card_validation", {"passes": True})
    text = str(model)
    if "RAISE_VALUE" in text:
        raise ValueError("the stub refuses this model")
    if "RAISE_RUNTIME" in text:
        raise RuntimeError("the stub engine failed")
    if "RAISE_MEMORY" in text:
        raise MemoryError("the stub ran out of memory")
    if "RAISE_TYPE" in text:
        raise TypeError("the stub has a bug")
    if "RAISE_BARE" in text:
        raise Exception("Antimony: Error in model string, line 1: syntax error")
    request = request or SimulationRequest(**kwargs)
    points = max(2, int(round(request.duration / request.interval)) + 1)
    results = {"time": [request.duration * i / (points - 1) for i in range(points)]}
    for name in request.observables or []:
        results[name] = _values(name, points)
    cross = cross_error = None
    if request.cross_engine == request.engine:
        cross_error = ("cross engine equals primary engine (%s), so it is not an independent "
                       "check" % request.engine)
    elif request.cross_engine:
        if "CROSS_FAIL" in text:
            cross_error = "isolated stub-second run failed: boom"
        else:
            cross = {k: v for k, v in results.items() if k != "time"}
            cross["max_rel_diff"] = math.nan if "CROSS_NAN" in text else 0.25
    report = verify(results, request, cross, cross_error)
    trace = {"model_kind": "sbml", "engine": request.engine}
    return SimulationResult(results=results, engine=request.engine, wall_s=0.5,
                            verification=report, trace=trace)
