"""A stub of the newer engine registry: a capability table beside what is installed."""

_INSTALLED = ["stub-bound", "stub-second", "tellurium"]
_TRAJECTORY = ["tellurium", "stub-second", "stub-absent"]


class EngineUnavailable(Exception):
    pass


class EngineNotInstalled(EngineUnavailable, ImportError):
    pass


class EngineNotApplicable(EngineUnavailable):
    pass


def all_known_engines():
    return list(dict.fromkeys([*_INSTALLED, *_TRAJECTORY]))


def engine_capability(model_kind, engine, model=None):
    if engine not in all_known_engines():
        raise ValueError("unknown engine %r; known engines: %s" % (engine, all_known_engines()))
    if engine not in _TRAJECTORY:
        return "not_applicable"
    return "available" if engine in _INSTALLED else "not_installed"


def applicable_engines(model_kind, model=None):
    return [e for e in _TRAJECTORY if engine_capability(model_kind, e) == "available"]


def known_engines():
    return list(_INSTALLED)


def is_available(engine):
    return engine in _INSTALLED


def available_engines():
    return list(_INSTALLED)
