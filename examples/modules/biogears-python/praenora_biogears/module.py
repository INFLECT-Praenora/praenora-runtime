"""praenora.sdk.Module adapter for BioGears 8.2.0 via praenora.python@0.

Implements capability ``circle.physiology-simulate@0.1.0``:
- Optional input ``observations`` (``pmp.observation-batch@0.1.0``), delivered by
  praenora-runtime's ``observation-csv`` source (including ADR-0048 target descriptors).
- Output ``predictions`` (``pmp.prediction-set@0.1.0``) with BioGears 8.2.0 mechanistic state rows.
- Optional ``odeuq_output_dir`` parameter that writes deterministic ``ode-uq-spec`` target CSV and
  descriptor JSON on ``finalize()``.
"""
from __future__ import annotations

import math
from collections.abc import Callable
from typing import Any

from praenora import sdk

from praenora_biogears.runner import (
    DEFAULT_CHANNELS,
    TIME_SCALES_FROM_SECONDS,
    BioGearsRunResult,
    BioGearsRunnerError,
    build_scenario_xml,
    load_channel_table,
    run_scenario,
    validate_scenario_config,
    write_odeuq_target,
)

_STATUS_BY_KIND: dict[str, sdk.Status] = {
    "invalid_argument": sdk.Status.INVALID_ARGUMENT,
    "data_invalid": sdk.Status.DATA_INVALID,
    "io_error": sdk.Status.IO_ERROR,
    "resource_exhausted": sdk.Status.RESOURCE_EXHAUSTED,
    "timeout": sdk.Status.TIMEOUT,
    "cancelled": sdk.Status.CANCELLED,
    "failed": sdk.Status.FAILED,
}


def _raise_sdk(exc: BioGearsRunnerError) -> None:
    if exc.kind == "cancelled":
        raise sdk.Cancelled(str(exc)) from exc
    raise sdk.Error(_STATUS_BY_KIND.get(exc.kind, sdk.Status.FAILED), str(exc), exc.details or None) from exc


class BioGearsSimulator(sdk.Module):
    """Praenora Python module wrapping a locally installed BioGears 8.2.0 binary."""

    # Hook for unit tests with ModuleDriver without requiring a live BioGears binary.
    _runner_override: Callable[..., BioGearsRunResult] | None = None

    def __init__(self, context: sdk.CreateContext) -> None:
        super().__init__(context)
        params = dict(context.document.get("parameters") or {})
        self._params = params
        self._series_id = str(params.get("series_id") or "biogears_patient")
        self._runtime_dir = params.get("runtime_dir")
        self._apptainer_image = params.get("apptainer_image")
        self._expected_exe_sha256 = params.get("expected_exe_sha256")
        self._odeuq_output_dir = params.get("odeuq_output_dir")
        self._raw_output_dir = params.get("raw_output_dir")

        raw_timeout = params.get("timeout_s", 1800.0)
        if raw_timeout is not None:
            if (
                not isinstance(raw_timeout, (int, float))
                or isinstance(raw_timeout, bool)
                or not math.isfinite(float(raw_timeout))
                or float(raw_timeout) <= 0.0
            ):
                raise sdk.Error(sdk.Status.INVALID_ARGUMENT, "timeout_s must be finite and > 0")
            self._timeout_s: float | None = float(raw_timeout)
        else:
            self._timeout_s = None

        self._duration_h_override = params.get("duration_h")
        patient_param = (
            params["patient"]
            if "patient" in params and params["patient"] is not None
            else {"state": "StandardMale@0s.xml"}
        )

        self._scenario_base: dict[str, Any] = {
            "name": self._series_id,
            "duration_h": float(self._duration_h_override) if self._duration_h_override is not None else 1.0,
            "sample_interval_s": float(params.get("sample_interval_s", 60.0)),
            "patient": patient_param,
        }
        if "channels" in params and params["channels"] is not None:
            self._scenario_base["channels"] = list(params["channels"])
        else:
            self._scenario_base["channels"] = list(DEFAULT_CHANNELS)
        if params.get("infection") is not None:
            self._scenario_base["infection"] = params["infection"]
        if params.get("actions") is not None:
            self._scenario_base["actions"] = list(params["actions"])
        if params.get("nutrition") is not None:
            self._scenario_base["nutrition"] = params["nutrition"]
        if params.get("save_state_at_h") is not None:
            self._scenario_base["save_state_at_h"] = list(params["save_state_at_h"])
        if params.get("loglevel") is not None:
            self._scenario_base["loglevel"] = str(params["loglevel"])

        try:
            self._channels = validate_scenario_config(self._scenario_base)
        except BioGearsRunnerError as exc:
            _raise_sdk(exc)

        self._time_unit = "h"
        self._time_start = 0.0
        self._time_period = 1.0
        self._seed = 0
        self._cached_result: BioGearsRunResult | None = None
        self._emitted_rows: list[dict[str, Any]] = []
        self._observed_rows_seen = 0
        self._ticks_invoked = 0
        self._odeuq_paths: dict[str, str] | None = None

    def initialize(self, document: dict[str, Any]) -> None:
        run_info = document.get("run") or {}
        time_info = document.get("time") or {}
        self._seed = int(run_info.get("seed", 0))
        raw_unit = time_info.get("unit", "h")
        if not isinstance(raw_unit, str) or not raw_unit.strip():
            raise sdk.Error(
                sdk.Status.INVALID_ARGUMENT,
                f"BioGearsSimulator requires a non-empty string run.time.unit, got {raw_unit!r}",
            )
        self._time_unit = raw_unit
        self._time_start = float(time_info.get("start", 0.0))
        self._time_period = float(time_info.get("period", 1.0))
        if not math.isfinite(self._time_start):
            raise sdk.Error(sdk.Status.INVALID_ARGUMENT, "run.time.start must be finite")
        if not (math.isfinite(self._time_period) and self._time_period > 0.0):
            raise sdk.Error(sdk.Status.INVALID_ARGUMENT, "run.time.period must be finite and > 0")
        self._cached_result = None
        self._emitted_rows = []
        self._observed_rows_seen = 0
        self._ticks_invoked = 0
        self._odeuq_paths = None

    def _to_hours(self, t_val: float) -> float:
        if self._time_unit not in TIME_SCALES_FROM_SECONDS:
            raise sdk.Error(
                sdk.Status.INVALID_ARGUMENT,
                f"BioGearsSimulator requires run.time.unit in ('h', 'min', 's'), got {self._time_unit!r}",
            )
        if self._time_unit == "min":
            return t_val / 60.0
        if self._time_unit == "s":
            return t_val / 3600.0
        return t_val

    def _ensure_simulated(self, required_end_time: float) -> BioGearsRunResult:
        required_h = max(self._to_hours(required_end_time), float(self._scenario_base["duration_h"]))
        if self._cached_result is not None and self._cached_result.manifest["duration_h"] >= required_h - 1e-9:
            return self._cached_result

        cfg = dict(self._scenario_base)
        cfg["duration_h"] = required_h
        cfg["seed"] = self._seed
        host = self.context.host
        runner_fn = self._runner_override if self._runner_override is not None else run_scenario
        try:
            res = runner_fn(
                cfg,
                runtime_dir=self._runtime_dir,
                out_dir=self._raw_output_dir,
                apptainer_image=self._apptainer_image,
                time_unit=self._time_unit,
                timeout_s=self._timeout_s,
                expected_exe_sha256=self._expected_exe_sha256,
                cancel_check=host.cancel_requested,
            )
        except BioGearsRunnerError as exc:
            _raise_sdk(exc)
        self._cached_result = res
        return res

    def invoke(self, document: dict[str, Any]) -> dict[str, Any]:
        host = self.context.host
        if host.cancel_requested():
            raise sdk.Cancelled()

        logical_time = float(document["logical_time"])
        tick = document.get("tick")
        if isinstance(tick, int) and not isinstance(tick, bool) and tick >= 0:
            window_start = self._time_start + tick * self._time_period
            is_first_tick = tick == 0
        else:
            window_start = logical_time - self._time_period
            is_first_tick = self._ticks_invoked == 0

        inputs = document.get("inputs") or {}
        obs_env = inputs.get("observations")
        if obs_env is not None:
            obs_data = obs_env.get("data") or {}
            obs_list = obs_data.get("observations") or []
            self._observed_rows_seen += len(obs_list)

        res = self._ensure_simulated(logical_time)
        preds: list[dict[str, Any]] = []
        for row in res.rows:
            t = float(row["time"])
            if is_first_tick:
                in_window = (window_start - 1e-9) <= t <= (logical_time + 1e-9)
            else:
                in_window = (window_start + 1e-9) < t <= (logical_time + 1e-9)
            if not in_window:
                continue
            for ch in res.channels:
                val = row.get(ch)
                if val is None or not math.isfinite(float(val)):
                    continue
                pred_row = {
                    "series_id": res.series_id,
                    "variable_id": ch,
                    "time": t,
                    "prediction_kind": "state",
                    "value": float(val),
                    "unit": res.units[ch],
                }
                preds.append(pred_row)
                self._emitted_rows.append(pred_row)

        self._ticks_invoked += 1
        if host.log_enabled(sdk.LogLevel.DEBUG):
            bracket = "[" if is_first_tick else "("
            host.log(
                sdk.LogLevel.DEBUG,
                f"tick={tick} window={bracket}{window_start:.4g}, {logical_time:.4g}] "
                f"predictions={len(preds)}",
            )

        return {
            "outputs": {
                "predictions": {
                    "data": {
                        "issued_at": logical_time,
                        "time_unit": self._time_unit,
                        "predictions": preds,
                    }
                }
            }
        }

    def finalize(self) -> None:
        if self._odeuq_output_dir and self._emitted_rows and self._cached_result is not None:
            try:
                csv_path, desc_path = write_odeuq_target(
                    self._odeuq_output_dir,
                    series_id=self._cached_result.series_id,
                    time_unit=self._time_unit,
                    prediction_rows=self._emitted_rows,
                    variables=self._cached_result.channels,
                    units=self._cached_result.units,
                    clinical_names=self._cached_result.clinical_names,
                    extra_metadata={
                        "x-runtime-version": self._cached_result.manifest.get("runtime_version", ""),
                        "x-exe-sha256": self._cached_result.manifest.get("exe_sha256", ""),
                        "x-sample-interval-s": self._cached_result.manifest.get("sample_interval_s"),
                    },
                )
            except BioGearsRunnerError as exc:
                _raise_sdk(exc)
            self._odeuq_paths = {"csv": csv_path.name, "descriptor": desc_path.name}

    def diagnostics(self) -> dict[str, Any]:
        diag: dict[str, Any] = {
            "series_id": self._series_id,
            "time_unit": self._time_unit,
            "channels": list(self._channels),
            "ticks_invoked": self._ticks_invoked,
            "predictions_emitted": len(self._emitted_rows),
            "observed_rows_seen": self._observed_rows_seen,
        }
        if self._cached_result is not None:
            m = self._cached_result.manifest
            diag.update(
                {
                    "runtime_version": m.get("runtime_version"),
                    "exe_sha256": m.get("exe_sha256"),
                    "wall_s": m.get("wall_s"),
                    "stabilization_s": m.get("stabilization_s"),
                    "omitted_nonfinite": m.get("omitted_nonfinite", {}),
                }
            )
        if self._odeuq_paths is not None:
            diag["odeuq_export"] = self._odeuq_paths
        return diag

    @classmethod
    def self_test(cls, host: sdk.Host) -> dict[str, Any]:
        del host
        checks: list[dict[str, Any]] = []
        table = load_channel_table()
        has_defaults = all(c in table for c in DEFAULT_CHANNELS)
        checks.append(
            {
                "name": "default-channels-loaded",
                "passed": has_defaults,
                "message": f"loaded {len(table)} BioGears clinical channels",
            }
        )
        xml_text, headers, chans = build_scenario_xml(
            {
                "name": "self_test",
                "duration_h": 0.1,
                "sample_interval_s": 60,
                "patient": {"state": "StandardMale@0s.xml"},
            },
            table,
        )
        xml_ok = "<Scenario" in xml_text and len(headers) == len(chans) == len(DEFAULT_CHANNELS)
        checks.append(
            {
                "name": "scenario-xml-generation",
                "passed": xml_ok,
                "message": f"built scenario XML for {len(chans)} channels",
            }
        )
        rejected_bad = False
        try:
            validate_scenario_config(
                {
                    "name": "bad",
                    "duration_h": 1.0,
                    "sample_interval_s": 60,
                    "patient": {"conditions": [{"type": "ChronicHeartFailure"}]},
                },
                table,
            )
        except BioGearsRunnerError:
            rejected_bad = True
        checks.append(
            {
                "name": "rejects-crashing-condition",
                "passed": rejected_bad,
                "message": "ChronicHeartFailure rejected before engine launch",
            }
        )
        return {"passed": all(c["passed"] for c in checks), "checks": checks}
