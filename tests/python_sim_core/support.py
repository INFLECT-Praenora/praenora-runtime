"""What the tests of the provider sim-core's adapter share.

The interpreter runs isolated (-I), so the directories of praenora.sdk and of the adapter come from
the environment variables of the test's registration, and the stub libraries are on the import
path only for the shape a test asks for: stubs/old holds a library of the older shape, that of the
Python environment 0.1.0, stubs/new one of the newer shape, that of the library's commit 3a5ef6c
and later. stubs/sbml holds a stub of the environment's libsbml, with which the adapter reads an
SBML text; it is on the import path with either shape.
"""

import contextlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
STUBS = os.path.join(HERE, "stubs")
SHAPES = ("old", "new")
SBML = os.path.join(STUBS, "sbml")

for _name in ("PRAENORA_SDK_PYTHON_DIR", "PRAENORA_SIM_CORE_PYTHON_DIR"):
    if os.environ[_name] not in sys.path:
        sys.path.insert(0, os.environ[_name])

from praenora.sdk import _runtime  # noqa: E402
from praenora_sim_core import adapter  # noqa: E402


def forget_library():
    """Removes the stub library's modules and the stub of libsbml, and their directories from the
    import path."""
    for name in [n for n in sys.modules if n in ("viva_simulation_core", "libsbml")
                 or n.startswith("viva_simulation_core.")]:
        del sys.modules[name]
    for directory in [os.path.join(STUBS, shape) for shape in SHAPES] + [SBML]:
        while directory in sys.path:
            sys.path.remove(directory)


def use_stub(shape):
    """Imports the stub library of a shape and the stub of libsbml, afresh, and returns the library
    as the adapter sees it."""
    forget_library()
    sys.path.insert(0, SBML)
    sys.path.insert(0, os.path.join(STUBS, shape))
    return adapter.load_library()


class FakeHost:
    """The host of a call: counts the polls of cancellation and keeps the records."""

    def __init__(self, cancel=False):
        self.cancel = cancel
        self.polls = 0
        self.records = []

    def cancel_requested(self):
        self.polls += 1
        return self.cancel

    def log(self, level, message):
        self.records.append((int(level), message))

    def log_enabled(self, level):
        return True


@contextlib.contextmanager
def in_call(host):
    """Runs a block as a call of the host does, on this thread."""
    _runtime.enter_call(host)
    try:
        yield host
    finally:
        _runtime.exit_call()


def sbml(**members):
    return {"model": {"kind": "sbml"}, **members}


def antimony(**members):
    return {"model": {"kind": "antimony"}, **members}


def curated(slug="stub-card", scenario=None, **members):
    model = {"kind": "curated", "id": slug}
    if scenario is not None:
        model["scenario"] = scenario
    return {"model": model, **members}


def keys_below(value):
    """Every object key anywhere in a document."""
    found = set()
    if isinstance(value, dict):
        for key, item in value.items():
            found.add(key)
            found |= keys_below(item)
    elif isinstance(value, list):
        for item in value:
            found |= keys_below(item)
    return found
