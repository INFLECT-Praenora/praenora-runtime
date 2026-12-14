"""Pure-stdlib BioGears 8.2.0 scenario runner and ode-uq-spec target exporter.

Requires an official BioGears 8.2.0 runtime installed locally on the user's machine
(https://github.com/BioGearsEngine/core/releases/tag/v8.2.0), discovered via
``runtime_dir`` or ``$BIOGEARS_BIN``. No BioGears C++ engine code is bundled here.
"""
from __future__ import annotations

import csv
import hashlib
import io
import json
import math
import os
import platform
import re
import shutil
import signal
import subprocess
import tempfile
import time
import xml.etree.ElementTree as ET
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

NS = "uri:/mil/tatrc/physiology/datamodel"
XSI = "{http://www.w3.org/2001/XMLSchema-instance}"
ET.register_namespace("", NS)
ET.register_namespace("xsi", XSI[1:-1])

ENGINE_STEP_S = 0.02
MAX_ODEUQ_CSV_BYTES = 256 * 2**20  # kMaxObservationCsvBytes in praenora-runtime (ADR-0022)
ODEUQ_ID_RE = re.compile(r"\A[A-Za-z][A-Za-z0-9_.-]*\Z")

KINDS: dict[str, str] = {
    "infusion": "SubstanceInfusionData",
    "compound_infusion": "SubstanceCompoundInfusionData",
    "bolus": "SubstanceBolusData",
}

DEMOGRAPHICS: tuple[tuple[str, str, str | None], ...] = (
    ("Sex", "sex", None),
    ("Age", "age_yr", "yr"),
    ("Weight", "weight_kg", "kg"),
    ("Height", "height_cm", "cm"),
    ("BodyFatFraction", "body_fat_fraction", None),
    ("BloodTypeABO", "blood_type_abo", None),
    ("BloodTypeRh", "blood_type_rh", None),
    ("BloodVolumeBaseline", "blood_volume_baseline_mL", "mL"),
    ("DiastolicArterialPressureBaseline", "diastolic_bp_baseline_mmHg", "mmHg"),
    ("HeartRateBaseline", "heart_rate_baseline_bpm", "1/min"),
    ("RespirationRateBaseline", "respiration_rate_baseline", "1/min"),
    ("SystolicArterialPressureBaseline", "systolic_bp_baseline_mmHg", "mmHg"),
)

DEFAULT_CHANNELS: tuple[str, ...] = (
    "heart_rate_bpm",
    "map_mmHg",
    "resp_rate_bpm",
    "spo2_frac",
    "lactate_mmol_L",
    "urine_rate_mL_min",
    "bilirubin_mg_dL",
)

BIOGEARS_CRASHING_CONDITIONS: frozenset[str] = frozenset(
    {
        "ChronicVentricularSystolicDysfunction",
        "ChronicVentricularSystolicDysfunctionData",
        "ChronicHeartFailure",
        "ChronicHeartFailureData",
        "Dehydration",
        "DehydrationData",
    }
)

FAILURES: tuple[str, ...] = ("Engine is not ready", "error: element", "<FATAL>", "<ERROR>")
NONFINITE_TOKENS: frozenset[str] = frozenset(
    {
        "nan",
        "+nan",
        "-nan",
        "inf",
        "+inf",
        "-inf",
        "-1.$",
        "1.$",
        "-1.#ind",
        "1.#inf",
        "-1.#inf",
        "1.#qnan",
        "-1.#qnan",
    }
)
ODEUQ_COLUMNS: tuple[str, ...] = ("series_id", "variable_id", "time", "value", "unit", "missing")
DEMOGRAPHIC_KEYS: frozenset[str] = frozenset(k for _, k, _ in DEMOGRAPHICS)
ALLOWED_PATIENT_KEYS: frozenset[str] = DEMOGRAPHIC_KEYS | {"conditions", "state"}
TIME_SCALES_FROM_SECONDS: dict[str, float] = {
    "h": 1.0 / 3600.0,
    "min": 1.0 / 60.0,
    "s": 1.0,
}


class BioGearsRunnerError(RuntimeError):
    """Structured runner error mapped to Praenora status codes by BioGearsSimulator."""

    def __init__(self, message: str, *, kind: str = "failed", details: dict[str, Any] | None = None) -> None:
        super().__init__(message)
        self.kind = kind
        self.details = details or {}


@dataclass(frozen=True)
class ChannelSpec:
    column_name: str
    clinical_variable: str
    biogears_request: str
    unit: str
    kind: str


@dataclass(frozen=True)
class BioGearsRunResult:
    series_id: str
    time_unit: str
    channels: tuple[str, ...]
    units: dict[str, str]
    clinical_names: dict[str, str]
    rows: list[dict[str, Any]]
    omitted_nonfinite: dict[str, int]
    manifest: dict[str, Any]
    scenario_xml: str
    saved_states: list[str] = field(default_factory=list)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _validate_odeuq_id(value: str, label: str) -> str:
    if not isinstance(value, str) or not ODEUQ_ID_RE.match(value) or ".." in value:
        raise BioGearsRunnerError(
            f"{label} {value!r} must match ^[A-Za-z][A-Za-z0-9_.-]*$ and must not contain '..'",
            kind="data_invalid",
        )
    return value


def _require_finite_number(value: Any, label: str, *, positive: bool = False, non_negative: bool = False) -> float:
    if not isinstance(value, (int, float)) or isinstance(value, bool) or not math.isfinite(float(value)):
        raise BioGearsRunnerError(f"{label} must be a finite number", kind="data_invalid")
    val = float(value)
    if positive and val <= 0.0:
        raise BioGearsRunnerError(f"{label} must be > 0", kind="data_invalid")
    if non_negative and val < 0.0:
        raise BioGearsRunnerError(f"{label} must be >= 0", kind="data_invalid")
    return val


def _to_engine_steps(seconds: float, label: str, *, positive: bool = False) -> int:
    if not math.isfinite(seconds) or seconds < 0.0:
        raise BioGearsRunnerError(f"{label} must be finite and >= 0", kind="invalid_argument")
    steps = round(seconds / ENGINE_STEP_S)
    if abs(seconds - steps * ENGINE_STEP_S) > max(1e-9, abs(seconds) * 1e-12):
        raise BioGearsRunnerError(
            f"{label} must be a multiple of BioGears step size 0.02 s",
            kind="invalid_argument",
        )
    if positive and steps < 1:
        raise BioGearsRunnerError(f"{label} must be at least one 0.02 s engine step", kind="invalid_argument")
    return int(steps)


def _format_steps_seconds(steps: int) -> str:
    if steps % 50 == 0:
        return str(steps // 50)
    return f"{steps * ENGINE_STEP_S:.2f}".rstrip("0").rstrip(".")


def load_channel_table(channels_csv: Path | None = None) -> dict[str, ChannelSpec]:
    """Load the bundled BioGears 8.2.0 clinical channel map."""
    path = channels_csv or (Path(__file__).resolve().parent / "biogears_channels.csv")
    specs: dict[str, ChannelSpec] = {}
    with path.open("r", encoding="utf-8", newline="") as fh:
        filtered = (line for line in fh if line.strip() and not line.lstrip().startswith("#"))
        reader = csv.DictReader(filtered)
        for row in reader:
            req = (row.get("biogears_request") or "").strip()
            if not req or req == "none":
                continue
            col = row["column_name"].strip()
            unit = row["unit"].strip()
            if not unit:
                raise BioGearsRunnerError(
                    f"channel {col!r} has no unit in {path.name}", kind="data_invalid"
                )
            specs[col] = ChannelSpec(
                column_name=col,
                clinical_variable=row["clinical_variable"].strip(),
                biogears_request=req,
                unit=unit,
                kind=(row.get("kind") or "").strip(),
            )
    return specs


def _validate_xml_params(params: Mapping[str, Any], label: str) -> None:
    for k, v in params.items():
        if not isinstance(k, str) or not k:
            raise BioGearsRunnerError(f"{label} keys must be non-empty strings", kind="data_invalid")
        if isinstance(v, Mapping):
            _validate_xml_params(v, f"{label}.{k}")
        elif isinstance(v, (list, tuple)):
            if len(v) < 2:
                raise BioGearsRunnerError(
                    f"{label}.{k} quantity tuple must have [value, unit]", kind="data_invalid"
                )


def validate_scenario_config(
    config: Mapping[str, Any],
    channel_table: Mapping[str, ChannelSpec] | None = None,
) -> tuple[str, ...]:
    """Validate a BioGears 8.2.0 scenario config and return the ordered requested channels."""
    table = channel_table if channel_table is not None else load_channel_table()
    duration_h = _require_finite_number(config.get("duration_h"), "duration_h", positive=True)
    _to_engine_steps(duration_h * 3600.0, "duration_h * 3600", positive=True)

    sample_s = _require_finite_number(config.get("sample_interval_s", 60), "sample_interval_s", positive=True)
    _to_engine_steps(sample_s, "sample_interval_s", positive=True)

    patient = config.get("patient")
    if not isinstance(patient, Mapping):
        raise BioGearsRunnerError("patient must be an object", kind="data_invalid")
    unknown_pat = sorted(set(patient) - ALLOWED_PATIENT_KEYS)
    if unknown_pat:
        raise BioGearsRunnerError(
            f"unsupported patient fields: {unknown_pat}", kind="data_invalid", details={"fields": unknown_pat}
        )
    if "state" in patient:
        if not isinstance(patient["state"], str) or not patient["state"].strip():
            raise BioGearsRunnerError("patient.state must be a non-empty string", kind="data_invalid")
        if patient.get("conditions"):
            raise BioGearsRunnerError(
                "BioGears cannot apply conditions to a loaded state file", kind="data_invalid"
            )
        extra_demo = sorted(set(patient) & DEMOGRAPHIC_KEYS)
        if extra_demo:
            raise BioGearsRunnerError(
                f"patient.state cannot be combined with demographics: {extra_demo}",
                kind="data_invalid",
                details={"fields": extra_demo},
            )
    else:
        _validate_patient_demographics(patient)

    requested = config.get("channels")
    if requested is None:
        channels = DEFAULT_CHANNELS
    else:
        if not isinstance(requested, (list, tuple)) or not requested:
            raise BioGearsRunnerError("channels must be a non-empty list of channel names", kind="data_invalid")
        channels = tuple(str(c) for c in requested)
        unknown_ch = sorted(c for c in channels if c not in table)
        if unknown_ch:
            raise BioGearsRunnerError(
                f"unknown or unavailable BioGears channels: {unknown_ch}",
                kind="data_invalid",
                details={"channels": unknown_ch},
            )
        if len(set(channels)) != len(channels):
            raise BioGearsRunnerError("channels must be unique", kind="data_invalid")

    if "infection" in config and config["infection"] is not None:
        inf = config["infection"]
        if not isinstance(inf, Mapping):
            raise BioGearsRunnerError("infection must be an object", kind="data_invalid")
        if inf.get("severity") not in ("Mild", "Moderate", "Severe"):
            raise BioGearsRunnerError(
                "infection.severity must be 'Mild', 'Moderate', or 'Severe'", kind="data_invalid"
            )
        _require_finite_number(inf.get("mic_mg_per_L"), "infection.mic_mg_per_L", positive=True)
        if not isinstance(inf.get("site"), str) or not inf["site"].strip():
            raise BioGearsRunnerError("infection.site must be a non-empty string", kind="data_invalid")
        inf_start = _require_finite_number(inf.get("start_h", 0.0), "infection.start_h", non_negative=True)
        _to_engine_steps(inf_start * 3600.0, "infection.start_h * 3600")

    actions = config.get("actions")
    if actions is not None and not isinstance(actions, (list, tuple)):
        raise BioGearsRunnerError("actions must be a list", kind="data_invalid")
    for idx, act in enumerate(actions or ()):
        if not isinstance(act, Mapping) or "type" not in act or "params" not in act or "start_h" not in act:
            raise BioGearsRunnerError("each action requires type, params, and start_h", kind="data_invalid")
        if not isinstance(act["type"], str) or not act["type"].strip():
            raise BioGearsRunnerError(f"actions[{idx}].type must be a non-empty string", kind="data_invalid")
        if not isinstance(act["params"], Mapping):
            raise BioGearsRunnerError(f"actions[{idx}].params must be an object", kind="data_invalid")
        _validate_xml_params(act["params"], f"actions[{idx}].params")
        start_h = _require_finite_number(act["start_h"], f"actions[{idx}].start_h", non_negative=True)
        _to_engine_steps(start_h * 3600.0, f"actions[{idx}].start_h * 3600")
        if "duration_h" in act:
            dur_h = _require_finite_number(act["duration_h"], f"actions[{idx}].duration_h", non_negative=True)
            _to_engine_steps(dur_h * 3600.0, f"actions[{idx}].duration_h * 3600")

    if config.get("nutrition") is not None:
        nut = config["nutrition"]
        if not isinstance(nut, Mapping):
            raise BioGearsRunnerError("nutrition must be an object", kind="data_invalid")
        every_h = _require_finite_number(nut.get("every_h"), "nutrition.every_h", positive=True)
        _to_engine_steps(every_h * 3600.0, "nutrition.every_h * 3600", positive=True)
        meal_every_h = _require_finite_number(nut.get("meal_every_h"), "nutrition.meal_every_h", positive=True)
        _to_engine_steps(meal_every_h * 3600.0, "nutrition.meal_every_h * 3600", positive=True)
        _require_finite_number(nut.get("water_L"), "nutrition.water_L", non_negative=True)
        meal_g = nut.get("meal_g")
        if not isinstance(meal_g, Mapping):
            raise BioGearsRunnerError("nutrition.meal_g must be an object", kind="data_invalid")
        for nutrient, grams in meal_g.items():
            _require_finite_number(grams, f"nutrition.meal_g.{nutrient}", non_negative=True)

    save_states = config.get("save_state_at_h")
    if save_states is not None and not isinstance(save_states, (list, tuple)):
        raise BioGearsRunnerError("save_state_at_h must be a list of hours", kind="data_invalid")
    for idx, h in enumerate(save_states or ()):
        hf = _require_finite_number(h, f"save_state_at_h[{idx}]", non_negative=True)
        _to_engine_steps(hf * 3600.0, f"save_state_at_h[{idx}] * 3600")

    return channels


def _validate_patient_demographics(patient: Mapping[str, Any]) -> None:
    def _range(key: str, low: float, high: float) -> None:
        if key not in patient:
            return
        val = _require_finite_number(patient[key], f"patient.{key}")
        if not (low <= val <= high):
            raise BioGearsRunnerError(
                f"patient.{key}={val} outside BioGears 8.2.0 range [{low}, {high}]",
                kind="data_invalid",
                details={"field": key, "low": low, "high": high},
            )

    if "sex" in patient and patient["sex"] not in ("Male", "Female"):
        raise BioGearsRunnerError("patient.sex must be 'Male' or 'Female'", kind="data_invalid")
    if "blood_type_abo" in patient and patient["blood_type_abo"] not in ("A", "B", "AB", "O"):
        raise BioGearsRunnerError("patient.blood_type_abo must be A, B, AB, or O", kind="data_invalid")
    if "blood_type_rh" in patient and not isinstance(patient["blood_type_rh"], (bool, str)):
        raise BioGearsRunnerError("patient.blood_type_rh must be a bool or string", kind="data_invalid")
    _range("age_yr", 18.0, 105.0)
    _range("weight_kg", 30.0, 250.0)
    _range("height_cm", 137.16, 213.36)
    _range("body_fat_fraction", 0.02, 0.60)
    _range("blood_volume_baseline_mL", 2000.0, 10000.0)
    _range("heart_rate_baseline_bpm", 50.0, 109.0)
    _range("respiration_rate_baseline", 10.0, 20.0)
    _range("diastolic_bp_baseline_mmHg", 60.0, 80.0)
    _range("systolic_bp_baseline_mmHg", 90.0, 120.0)
    if "systolic_bp_baseline_mmHg" in patient and "diastolic_bp_baseline_mmHg" in patient:
        if float(patient["systolic_bp_baseline_mmHg"]) - float(patient["diastolic_bp_baseline_mmHg"]) < 25.0:
            raise BioGearsRunnerError(
                "patient systolic - diastolic baseline must be >= 25 mmHg", kind="data_invalid"
            )
    if "height_cm" in patient and "weight_kg" in patient:
        h_m = float(patient["height_cm"]) / 100.0
        bmi = float(patient["weight_kg"]) / (h_m * h_m)
        if not (16.0 <= bmi <= 30.0):
            raise BioGearsRunnerError(
                f"patient BMI={bmi:.2f} outside BioGears 8.2.0 range [16, 30]", kind="data_invalid"
            )
    for cond in patient.get("conditions") or ():
        if not isinstance(cond, Mapping) or not isinstance(cond.get("type"), str):
            raise BioGearsRunnerError("each condition must be an object with string 'type'", kind="data_invalid")
        ctype = cond["type"]
        if ctype in BIOGEARS_CRASHING_CONDITIONS:
            raise BioGearsRunnerError(
                f"BioGears 8.2.0 condition {ctype!r} crashes or is unsupported",
                kind="data_invalid",
                details={"condition": ctype},
            )
        if cond.get("params") is not None:
            if not isinstance(cond["params"], Mapping):
                raise BioGearsRunnerError("condition params must be an object", kind="data_invalid")
            _validate_xml_params(cond["params"], f"condition.{ctype}.params")


def _xml_add(parent: ET.Element, name: str, value: Any, **attrs: Any) -> ET.Element:
    elem = ET.SubElement(parent, f"{{{NS}}}{name}", {k: str(a) for k, a in attrs.items()})
    if isinstance(value, Mapping):
        for k, v in value.items():
            _xml_add(elem, k, v)
    elif isinstance(value, (list, tuple)):
        elem.set("value", str(value[0]))
        elem.set("unit", str(value[1]))
    elif isinstance(value, str):
        elem.text = value
    elif value is not None:
        elem.set("value", str(value))
    return elem


def _xml_action(kind: str, params: Mapping[str, Any], **attrs: Any) -> ET.Element:
    elem = ET.Element(f"{{{NS}}}Action", {f"{XSI}type": kind, **{k: str(v) for k, v in attrs.items()}})
    for k, v in params.items():
        _xml_add(elem, k, v)
    return elem


def build_scenario_xml(
    config: Mapping[str, Any],
    channel_table: Mapping[str, ChannelSpec] | None = None,
) -> tuple[str, list[str], tuple[str, ...]]:
    """Build a BioGears 8.2.0 scenario XML string and return (xml_text, csv_headers, channels)."""
    table = channel_table if channel_table is not None else load_channel_table()
    channels = validate_scenario_config(config, table)
    dur_steps = _to_engine_steps(float(config["duration_h"]) * 3600.0, "duration_h * 3600")
    sample_s = float(config.get("sample_interval_s", 60))
    patient = config["patient"]
    name = str(config.get("name") or "biogears_scenario")

    root = ET.Element(f"{{{NS}}}Scenario")
    _xml_add(root, "Name", name)
    if "state" in patient:
        raw_state = patient["state"].strip()
        st = Path(raw_state)
        if st.exists():
            state_ref = str(st.resolve())
        elif raw_state.startswith(("states/", "states\\")):
            state_ref = raw_state.replace("\\", "/")
        else:
            state_ref = f"states/{raw_state}"
        _xml_add(root, "EngineStateFile", state_ref)
    else:
        ip = ET.SubElement(root, f"{{{NS}}}InitialParameters")
        pat = ET.SubElement(ip, f"{{{NS}}}Patient")
        _xml_add(pat, "Name", name)
        for tag, key, unit in DEMOGRAPHICS:
            if key in patient:
                _xml_add(pat, tag, patient[key] if unit is None else [patient[key], unit])
        for cond in patient.get("conditions") or ():
            ctype = cond["type"]
            xsd_type = ctype if ctype.endswith("Data") else f"{ctype}Data"
            _xml_add(ip, "Condition", cond.get("params") or {}, **{f"{XSI}type": xsd_type})

    dr = ET.SubElement(root, f"{{{NS}}}DataRequests", SamplesPerSecond=str(1.0 / sample_s))
    headers: list[str] = []
    for col in channels:
        spec = table[col]
        kv = dict(part.split("=", 1) for part in spec.biogears_request.split(";"))
        prefix = "Patient" if kv["type"] == "Patient" else ""
        stem = "-".join(kv[k] for k in ("Compartment", "Substance", "Name") if k in kv)
        unit_suffix = (
            f"({kv['Unit'].replace(' ', '_')})" if kv.get("Unit", "unitless") != "unitless" else ""
        )
        headers.append(prefix + stem + unit_suffix)
        req_type = kv.pop("type") + "DataRequestData"
        ET.SubElement(dr, f"{{{NS}}}DataRequest", {f"{XSI}type": req_type, **kv})

    events: list[tuple[int, int, ET.Element]] = []
    if "infection" in config and config["infection"] is not None:
        inf = config["infection"]
        inf_steps = _to_engine_steps(float(inf.get("start_h", 0.0)) * 3600.0, "infection.start_h * 3600")
        events.append(
            (
                inf_steps,
                0,
                _xml_action(
                    "InfectionData",
                    {
                        "MinimumInhibitoryConcentration": [inf["mic_mg_per_L"], "mg/L"],
                        "Location": inf["site"],
                    },
                    Severity=inf["severity"],
                ),
            )
        )
    for act in config.get("actions") or ():
        kind = KINDS.get(act["type"], act["type"])
        params = dict(act["params"])
        attrs = dict(act.get("attrs") or {})
        start_steps = _to_engine_steps(float(act["start_h"]) * 3600.0, "action.start_h * 3600")
        events.append((start_steps, 1, _xml_action(kind, params, **attrs)))
        if "duration_h" in act:
            rate = params.get("Rate")
            if isinstance(rate, (list, tuple)) and len(rate) >= 2:
                end_steps = start_steps + _to_engine_steps(
                    float(act["duration_h"]) * 3600.0, "action.duration_h * 3600"
                )
                events.append(
                    (
                        end_steps,
                        1,
                        _xml_action(kind, {**params, "Rate": [0, rate[1]]}, **attrs),
                    )
                )
    if config.get("nutrition") is not None:
        nut = config["nutrition"]
        every_steps = _to_engine_steps(float(nut["every_h"]) * 3600.0, "nutrition.every_h * 3600", positive=True)
        meal_every_steps = _to_engine_steps(
            float(nut["meal_every_h"]) * 3600.0, "nutrition.meal_every_h * 3600", positive=True
        )
        for k in range(dur_steps // every_steps + 1):
            step_k = k * every_steps
            is_meal = (step_k % meal_every_steps) == 0
            food: dict[str, Any] = {"Name": "ScheduledNutrition", "Water": [nut["water_L"], "L"]}
            if is_meal:
                for nutrient, grams in nut["meal_g"].items():
                    food[nutrient] = [grams, "g"]
            events.append((step_k, 2, _xml_action("ConsumeNutrientsData", {"Nutrition": food})))
    for h in config.get("save_state_at_h") or ():
        hf = float(h)
        st_steps = _to_engine_steps(hf * 3600.0, "save_state_at_h * 3600")
        events.append(
            (st_steps, -1, _xml_action("SerializeStateData", {"Filename": f"state_{hf:g}h.xml"}, Type="Save"))
        )

    acts = ET.SubElement(root, f"{{{NS}}}Actions")
    cur_steps = 0
    for ts_steps, _, elem in sorted(events, key=lambda x: (x[0], x[1])):
        if ts_steps > dur_steps:
            continue
        if ts_steps > cur_steps:
            acts.append(_xml_action("AdvanceTimeData", {"Time": [_format_steps_seconds(ts_steps - cur_steps), "s"]}))
            cur_steps = ts_steps
        acts.append(elem)
    if dur_steps > cur_steps:
        acts.append(_xml_action("AdvanceTimeData", {"Time": [_format_steps_seconds(dur_steps - cur_steps), "s"]}))

    ET.indent(root)
    xml_bytes = ET.tostring(root, encoding="utf-8", xml_declaration=True)
    return xml_bytes.decode("utf-8"), headers, channels


def resolve_runtime_exe(runtime_dir: Path | str | None) -> tuple[Path, Path]:
    """Locate the official BioGears 8.2.0 bg-scenario executable in runtime_dir or $BIOGEARS_BIN."""
    raw = str(runtime_dir) if runtime_dir else os.environ.get("BIOGEARS_BIN", "")
    if not raw.strip():
        raise BioGearsRunnerError(
            "BioGears runtime directory not configured: pass runtime_dir or set BIOGEARS_BIN "
            "to the official BioGears 8.2.0 bin directory "
            "(https://github.com/BioGearsEngine/core/releases/tag/v8.2.0)",
            kind="data_invalid",
        )
    rt = Path(raw).resolve()
    if not rt.is_dir():
        raise BioGearsRunnerError(f"BioGears runtime directory does not exist: {rt}", kind="io_error")
    for name in ("bg-scenario.exe", "bg-scenario"):
        exe = rt / name
        if exe.is_file():
            return rt, exe
    raise BioGearsRunnerError(
        f"no bg-scenario binary found in {rt}", kind="io_error", details={"runtime_dir": str(rt)}
    )


def _parse_float(token: str) -> float | None:
    s = token.strip()
    if not s or s.lower() in NONFINITE_TOKENS:
        return None
    try:
        v = float(s)
    except ValueError:
        return None
    return v if math.isfinite(v) else None


def _parse_results_csv(
    csv_path: Path,
    headers: Sequence[str],
    channels: Sequence[str],
    *,
    time_unit: str,
) -> tuple[list[dict[str, Any]], dict[str, int]]:
    rows: list[dict[str, Any]] = []
    omitted: dict[str, int] = {ch: 0 for ch in channels}
    scale = TIME_SCALES_FROM_SECONDS[time_unit]
    with csv_path.open("r", encoding="utf-8", errors="replace", newline="") as fh:
        reader = csv.reader(fh)
        header_row = next(reader, None)
        if not header_row:
            return rows, omitted
        index_by_name = {h.strip(): i for i, h in enumerate(header_row)}
        if "Time(s)" not in index_by_name:
            raise BioGearsRunnerError("BioGears results CSV lacks Time(s) column", kind="failed")
        missing = [h for h in headers if h not in index_by_name]
        if missing:
            raise BioGearsRunnerError(
                f"BioGears results CSV missing expected headers: {missing}", kind="failed"
            )
        t_idx = index_by_name["Time(s)"]
        col_indices = [index_by_name[h] for h in headers]
        for raw_row in reader:
            if not raw_row or len(raw_row) <= t_idx:
                continue
            t_sec = _parse_float(raw_row[t_idx])
            if t_sec is None:
                continue
            rec: dict[str, Any] = {"time": t_sec * scale}
            for ch, ci in zip(channels, col_indices, strict=True):
                val = _parse_float(raw_row[ci]) if ci < len(raw_row) else None
                if val is None:
                    omitted[ch] += 1
                    rec[ch] = None
                else:
                    rec[ch] = val
            rows.append(rec)
    return rows, omitted


def _terminate_process_tree(proc: subprocess.Popen[str], *, force: bool = False) -> None:
    if proc.poll() is not None:
        return
    if os.name != "nt":
        sig = signal.SIGKILL if force else signal.SIGTERM
        try:
            os.killpg(proc.pid, sig)
            return
        except ProcessLookupError:
            return
        except OSError:
            pass
    try:
        if force:
            proc.kill()
        else:
            proc.terminate()
    except OSError:
        pass


def run_scenario(
    config: Mapping[str, Any],
    *,
    runtime_dir: Path | str | None = None,
    out_dir: Path | str | None = None,
    apptainer_image: Path | str | None = None,
    time_unit: str = "h",
    timeout_s: float | None = None,
    expected_exe_sha256: str | None = None,
    cancel_check: Callable[[], bool] | None = None,
) -> BioGearsRunResult:
    """Execute one BioGears 8.2.0 scenario using the locally installed binary."""
    if time_unit not in TIME_SCALES_FROM_SECONDS:
        raise BioGearsRunnerError(
            f"unsupported time_unit {time_unit!r} (use 'h', 'min', or 's')", kind="invalid_argument"
        )

    table = load_channel_table()
    xml_text, headers, channels = build_scenario_xml(config, table)
    rt, exe = resolve_runtime_exe(runtime_dir)
    try:
        exe_sha = sha256_file(exe)
    except OSError as exc:
        raise BioGearsRunnerError(f"failed to read BioGears binary {exe}: {exc}", kind="io_error") from exc
    if expected_exe_sha256 and exe_sha != expected_exe_sha256.lower():
        raise BioGearsRunnerError(
            "BioGears executable SHA-256 mismatch",
            kind="data_invalid",
            details={"reason": "engine", "expected": expected_exe_sha256.lower(), "actual": exe_sha},
        )

    out_path = Path(out_dir).resolve() if out_dir is not None else None
    if out_path is not None:
        try:
            out_path.mkdir(parents=True, exist_ok=True)
            (out_path / "config.json").write_text(
                json.dumps(config, indent=2) + "\n", encoding="utf-8", newline="\n"
            )
            (out_path / "scenario.xml").write_text(xml_text, encoding="utf-8", newline="\n")
        except OSError as exc:
            raise BioGearsRunnerError(f"failed to write output directory {out_path}: {exc}", kind="io_error") from exc

    work = Path(tempfile.mkdtemp(prefix="praenora_biogears_")).resolve()
    try:
        try:
            shutil.copytree(
                rt,
                work,
                ignore=shutil.ignore_patterns("howtos", "Scenarios", "templates", "timelines", "*.log"),
                dirs_exist_ok=True,
            )
            (work / "scenario.xml").write_text(xml_text, encoding="utf-8", newline="\n")
        except OSError as exc:
            raise BioGearsRunnerError(f"failed to prepare the BioGears workspace: {exc}", kind="io_error") from exc

        inner_cmd = [str(work / exe.name), "--scenario", "scenario.xml", "--results", "run"]
        if config.get("loglevel"):
            inner_cmd += ["--loglevel", str(config["loglevel"])]

        if apptainer_image:
            sif = Path(apptainer_image).resolve()
            if not sif.is_file():
                raise BioGearsRunnerError(f"Apptainer image not found: {sif}", kind="io_error")
            binds = ["--bind", str(work)]
            state_val = (config.get("patient") or {}).get("state")
            if isinstance(state_val, str) and Path(state_val).exists():
                binds += ["--bind", str(Path(state_val).resolve().parent)]
            apptainer_prefix = ["apptainer", "exec", "--cleanenv", *binds, str(sif)]
            cmd = [*apptainer_prefix, *inner_cmd]
            ver_cmd = [*apptainer_prefix, str(work / exe.name), "-v"]
        else:
            cmd = inner_cmd
            ver_cmd = [str(work / exe.name), "-v"]

        eff_timeout = config.get("timeout_s") if timeout_s is None else timeout_s
        if eff_timeout is not None:
            eff_timeout = _require_finite_number(eff_timeout, "timeout_s", positive=True)

        t0 = time.perf_counter()
        popen_kwargs: dict[str, Any] = {
            "cwd": work,
            "stdout": subprocess.PIPE,
            "stderr": subprocess.STDOUT,
            "text": True,
            "encoding": "utf-8",
            "errors": "replace",
        }
        if os.name != "nt":
            popen_kwargs["start_new_session"] = True
        try:
            proc = subprocess.Popen(cmd, **popen_kwargs)
        except OSError as exc:
            raise BioGearsRunnerError(f"failed to launch BioGears command: {exc}", kind="io_error") from exc

        timed_out = False
        cancelled = False
        log_chunks: list[str] = []
        try:
            while True:
                if cancel_check is not None and cancel_check():
                    cancelled = True
                    _terminate_process_tree(proc, force=False)
                    break
                if eff_timeout is not None and (time.perf_counter() - t0) > eff_timeout:
                    timed_out = True
                    _terminate_process_tree(proc, force=False)
                    break
                try:
                    out_txt, _ = proc.communicate(timeout=0.5)
                    if out_txt:
                        log_chunks.append(out_txt)
                    break
                except subprocess.TimeoutExpired:
                    continue
            if cancelled or timed_out:
                try:
                    out_txt, _ = proc.communicate(timeout=1.5)
                    if out_txt:
                        log_chunks.append(out_txt)
                except subprocess.TimeoutExpired:
                    _terminate_process_tree(proc, force=True)
                    try:
                        out_txt, _ = proc.communicate(timeout=1.0)
                        if out_txt:
                            log_chunks.append(out_txt)
                    except subprocess.TimeoutExpired:
                        pass
        finally:
            if proc.poll() is None:
                _terminate_process_tree(proc, force=True)
                try:
                    proc.wait(timeout=1.0)
                except subprocess.TimeoutExpired:
                    pass
            if proc.stdout is not None:
                try:
                    proc.stdout.close()
                except OSError:
                    pass

        wall_s = round(time.perf_counter() - t0, 2)
        log_text = "".join(log_chunks)
        if out_path is not None:
            try:
                (out_path / "biogears.log").write_text(log_text, encoding="utf-8", newline="\n")
            except OSError as exc:
                raise BioGearsRunnerError(f"failed to write biogears.log: {exc}", kind="io_error") from exc

        if cancelled:
            raise BioGearsRunnerError("BioGears simulation cancelled by host", kind="cancelled")
        if timed_out:
            raise BioGearsRunnerError(
                f"BioGears simulation timed out after {eff_timeout}s", kind="timeout", details={"timed_out": True}
            )

        rc = proc.returncode
        results_csv = work / "runResults.csv"
        have_results = results_csv.is_file() and results_csv.stat().st_size > 0
        bad = [tok for tok in FAILURES if tok in log_text]
        if rc:
            bad.append(f"exit code {rc}")
        if bad or not have_results:
            raise BioGearsRunnerError(
                f"BioGears engine failed: {bad or ['no runResults.csv written']}",
                kind="failed",
                details={"exit_code": rc, "failures": bad, "wall_s": wall_s},
            )

        rows, omitted = _parse_results_csv(results_csv, headers, channels, time_unit=time_unit)
        if not rows:
            raise BioGearsRunnerError("BioGears wrote header only (0 trajectory rows)", kind="failed")

        saved_states: list[str] = []
        if out_path is not None and (work / "states").is_dir():
            try:
                for st_file in sorted((work / "states").glob("state_*.xml")):
                    (out_path / "states").mkdir(exist_ok=True)
                    shutil.copy2(st_file, out_path / "states" / st_file.name)
                    saved_states.append(st_file.name)
            except OSError as exc:
                raise BioGearsRunnerError(f"failed to copy saved states to {out_path}: {exc}", kind="io_error") from exc

        exec_match = re.findall(r"It took ([\d.]+)s to run this simulation", log_text)
        stab_s = round(wall_s - float(exec_match[-1]), 2) if exec_match else None
        runtime_version = ""
        try:
            ver_res = subprocess.run(
                ver_cmd,
                cwd=work,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=15.0,
            )
            if ver_res.returncode == 0:
                runtime_version = ver_res.stdout.strip()
        except (OSError, subprocess.TimeoutExpired):
            runtime_version = ""

        manifest = {
            "generator": "praenora_biogears.runner",
            "series_id": str(config.get("name") or "biogears_patient"),
            "runtime_dir": str(rt),
            "runtime_version": runtime_version,
            "exe_sha256": exe_sha,
            "platform": platform.platform(),
            "duration_h": float(config["duration_h"]),
            "sample_interval_s": float(config.get("sample_interval_s", 60)),
            "time_unit": time_unit,
            "rows": len(rows),
            "channels": list(channels),
            "omitted_nonfinite": {k: v for k, v in omitted.items() if v > 0},
            "wall_s": wall_s,
            "stabilization_s": stab_s,
            "saved_states": saved_states,
        }
        if out_path is not None:
            try:
                (out_path / "manifest.json").write_text(
                    json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
                )
            except OSError as exc:
                raise BioGearsRunnerError(f"failed to write manifest.json: {exc}", kind="io_error") from exc

        return BioGearsRunResult(
            series_id=manifest["series_id"],
            time_unit=time_unit,
            channels=channels,
            units={c: table[c].unit for c in channels},
            clinical_names={c: table[c].clinical_variable for c in channels},
            rows=rows,
            omitted_nonfinite=omitted,
            manifest=manifest,
            scenario_xml=xml_text,
            saved_states=saved_states,
        )
    finally:
        shutil.rmtree(work, ignore_errors=True)


def write_odeuq_target(
    out_dir: Path | str,
    *,
    series_id: str,
    time_unit: str,
    prediction_rows: Sequence[Mapping[str, Any]],
    variables: Sequence[str] | None = None,
    units: Mapping[str, str] | None = None,
    clinical_names: Mapping[str, str] | None = None,
    description: str = "BioGears 8.2.0 simulation exported by praenora_biogears.",
    extra_metadata: Mapping[str, Any] | None = None,
) -> tuple[Path, Path]:
    """Write deterministic ode-uq-spec target CSV (data/<id>.csv) and descriptor (targets/<id>.json).

    Conforms to spec/ode-uq/target.0.0.schema.json for direct intake by praenora-runtime
    (ADR-0048).
    """
    _validate_odeuq_id(series_id, "series_id")
    if not isinstance(time_unit, str) or not time_unit.strip():
        raise BioGearsRunnerError("time_unit must be a non-empty string", kind="data_invalid")

    table = load_channel_table()
    units_map = dict(units or {})
    names_map = dict(clinical_names or {})
    declared_set: set[str] | None = None
    if variables is not None:
        declared_list = [str(v) for v in variables]
        if len(set(declared_list)) != len(declared_list):
            raise BioGearsRunnerError("variables must be unique for ode-uq-spec export", kind="data_invalid")
        for vid in declared_list:
            _validate_odeuq_id(vid, "variable_id")
        declared_set = set(declared_list)

    normalized: list[tuple[str, float, float, str]] = []
    seen_keys: set[tuple[str, float]] = set()
    omitted_nonfinite = 0
    for row in prediction_rows:
        vid = _validate_odeuq_id(str(row["variable_id"]), "variable_id")
        if declared_set is not None and vid not in declared_set:
            raise BioGearsRunnerError(
                f"row variable_id {vid!r} is not declared in variables", kind="data_invalid"
            )
        t_val = row.get("time")
        y_val = row.get("value")
        if (
            not isinstance(t_val, (int, float))
            or isinstance(t_val, bool)
            or not math.isfinite(float(t_val))
            or not isinstance(y_val, (int, float))
            or isinstance(y_val, bool)
            or not math.isfinite(float(y_val))
        ):
            omitted_nonfinite += 1
            continue
        t_float = float(t_val)
        y_float = float(y_val)
        if (vid, t_float) in seen_keys:
            raise BioGearsRunnerError(
                f"duplicate observation for ({series_id!r}, {vid!r}, t={t_float}) under duplicate_policy='error'",
                kind="data_invalid",
            )
        seen_keys.add((vid, t_float))
        u = str(row.get("unit") or units_map.get(vid) or (table[vid].unit if vid in table else ""))
        if not u:
            raise BioGearsRunnerError(f"variable {vid!r} has no unit for ode-uq-spec export", kind="data_invalid")
        units_map.setdefault(vid, u)
        if vid not in names_map:
            names_map[vid] = table[vid].clinical_variable if vid in table else vid
        normalized.append((vid, t_float, y_float, u))

    if not normalized:
        raise BioGearsRunnerError("cannot write ode-uq-spec target with 0 finite observations", kind="data_invalid")

    normalized.sort(key=lambda r: (r[0], r[1]))
    chosen_vars = [str(v) for v in variables] if variables is not None else sorted({r[0] for r in normalized})
    for vid in chosen_vars:
        if vid not in units_map:
            if vid in table:
                units_map[vid] = table[vid].unit
            else:
                raise BioGearsRunnerError(f"variable {vid!r} has no unit for ode-uq-spec export", kind="data_invalid")
        if vid not in names_map:
            names_map[vid] = table[vid].clinical_variable if vid in table else vid

    buf = io.StringIO()
    writer = csv.writer(buf, delimiter=",", quotechar='"', lineterminator="\n")
    writer.writerow(ODEUQ_COLUMNS)
    for vid, t_val, y_val, unit in normalized:
        writer.writerow((series_id, vid, repr(t_val), repr(y_val), unit, "false"))
    csv_payload = buf.getvalue().encode("utf-8")
    if len(csv_payload) > MAX_ODEUQ_CSV_BYTES:
        raise BioGearsRunnerError(
            f"exported CSV exceeds praenora-runtime 256 MiB limit ({len(csv_payload)} bytes)",
            kind="resource_exhausted",
        )

    out = Path(out_dir).resolve()
    data_dir = out / "data"
    targets_dir = out / "targets"
    try:
        data_dir.mkdir(parents=True, exist_ok=True)
        targets_dir.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        raise BioGearsRunnerError(f"failed to create ode-uq-spec directories under {out}: {exc}", kind="io_error") from exc

    csv_name = f"{series_id}.csv"
    csv_path = data_dir / csv_name
    csv_sha = sha256_bytes(csv_payload)

    descriptor: dict[str, Any] = {
        "schema_version": "0.0.0",
        "id": series_id,
        "name": f"BioGears 8.2.0 trajectory {series_id}",
        "description": description,
        "data": {
            "id": f"{series_id}_observations",
            "href": f"../data/{csv_name}",
            "media_type": "text/csv",
            "sha256": csv_sha,
            "role": "observations",
        },
        "dialect": {
            "delimiter": ",",
            "quotechar": '"',
            "header": True,
            "encoding": "UTF-8",
            "missing_token": "",
        },
        "columns": {c: c for c in ODEUQ_COLUMNS},
        "time_unit": time_unit,
        "variables": [
            {
                "id": vid,
                "name": names_map.get(vid, vid),
                "unit": units_map[vid],
                "value_type": "scalar",
                "role": "response",
            }
            for vid in chosen_vars
        ],
        "duplicate_policy": "error",
        "x-rows": len(normalized),
        "x-omitted_nonfinite_rows": omitted_nonfinite,
    }
    if extra_metadata:
        for k, v in extra_metadata.items():
            key = k if k.startswith("x-") else f"x-{k}"
            descriptor[key] = v

    desc_path = targets_dir / f"{series_id}.json"
    try:
        csv_path.write_bytes(csv_payload)
        desc_path.write_text(json.dumps(descriptor, indent=2) + "\n", encoding="utf-8", newline="\n")
    except OSError as exc:
        raise BioGearsRunnerError(f"failed to write ode-uq-spec files under {out}: {exc}", kind="io_error") from exc
    return csv_path, desc_path
