"""A stub of the curated model database's bridge. AVAILABLE is set by the tests."""

AVAILABLE = True
SLUGS = ["stub-card"]


def available():
    return AVAILABLE


def list_models():
    return list(SLUGS) if AVAILABLE else []


def is_slug(name):
    return isinstance(name, str) and name in set(list_models())


def apply_to_request_kwargs(slug, scenario, kwargs):
    out = dict(kwargs)
    out.setdefault("model_format", "antimony")
    out.setdefault("observables", ["S1"])
    out.setdefault("duration", 100.0)
    out.setdefault("interval", 10.0)
    return "S1 -> ; k1*S1; k1 = 0.1; S1 = 10\n", out
