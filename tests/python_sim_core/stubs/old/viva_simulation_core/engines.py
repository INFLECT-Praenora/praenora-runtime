"""A stub of the older engine registry: no capability table, only what is installed."""

_INSTALLED = ["tellurium", "stub-second", "stub-bound"]


class EngineNotInstalled(ImportError):
    pass


def known_engines():
    return list(_INSTALLED)


def is_available(engine):
    return engine in _INSTALLED


def available_engines():
    return list(_INSTALLED)
