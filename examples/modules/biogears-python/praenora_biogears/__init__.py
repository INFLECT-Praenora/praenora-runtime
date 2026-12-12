"""praenora_biogears: BioGears 8.2.0 Python module for praenora-runtime (praenora.python@0).

Runs a locally installed official BioGears 8.2.0 binary (no C++ engine code bundled)
and emits pmp.prediction-set messages plus ode-uq-spec target CSVs and descriptors
compatible with praenora-runtime target descriptor intake (ADR-0048).
"""
from __future__ import annotations

from praenora_biogears.runner import (
    BIOGEARS_CRASHING_CONDITIONS,
    DEFAULT_CHANNELS,
    BioGearsRunResult,
    BioGearsRunnerError,
    ChannelSpec,
    build_scenario_xml,
    load_channel_table,
    run_scenario,
    validate_scenario_config,
    write_odeuq_target,
)

__all__ = [
    "BIOGEARS_CRASHING_CONDITIONS",
    "DEFAULT_CHANNELS",
    "BioGearsRunResult",
    "BioGearsRunnerError",
    "ChannelSpec",
    "build_scenario_xml",
    "load_channel_table",
    "run_scenario",
    "validate_scenario_config",
    "write_odeuq_target",
]
