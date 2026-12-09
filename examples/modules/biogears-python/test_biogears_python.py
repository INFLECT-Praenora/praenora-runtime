"""Unit tests of circle-biogears-python's class and runner with praenora.sdk's test kit, no runtime
and no BioGears installation required (the test python.example_biogears runs them with the
environment's interpreter).

The interpreter may run isolated (-I, which ignores PYTHONPATH): the directories of praenora.sdk
and of this module's package come from PRAENORA_SDK_PYTHON_DIR and PRAENORA_BIOGEARS_PYTHON_DIR,
which default to the source tree's python/ and this file's directory, so that the file also runs
by hand from a checkout (python3 -I -B test_biogears_python.py -v).
"""

import csv
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.environ.get("PRAENORA_SDK_PYTHON_DIR",
                                  os.path.join(_HERE, "..", "..", "..", "python")))
sys.path.insert(0, os.environ.get("PRAENORA_BIOGEARS_PYTHON_DIR", _HERE))

from praenora import sdk  # noqa: E402
from praenora.sdk import testing  # noqa: E402

from praenora_biogears.cli import main as cli_main  # noqa: E402
from praenora_biogears.module import BioGearsSimulator  # noqa: E402
from praenora_biogears.runner import (  # noqa: E402
    DEFAULT_CHANNELS,
    BioGearsRunResult,
    BioGearsRunnerError,
    build_scenario_xml,
    load_channel_table,
    sha256_bytes,
    validate_scenario_config,
    write_odeuq_target,
)


def _fake_runner(cfg, *, time_unit="h", **kwargs):
    del kwargs
    table = load_channel_table()
    channels = tuple(cfg.get("channels") or DEFAULT_CHANNELS)
    rows = [
        {"time": 0.0, "heart_rate_bpm": 80.0, "map_mmHg": 80.0},
        {"time": 0.25, "heart_rate_bpm": 84.0, "map_mmHg": 78.0},
        {"time": 0.50, "heart_rate_bpm": 88.0, "map_mmHg": 75.0},
        {"time": 0.75, "heart_rate_bpm": 92.0, "map_mmHg": 71.0},
        {"time": 1.00, "heart_rate_bpm": float("nan"), "map_mmHg": 68.0},
    ]
    return BioGearsRunResult(
        series_id=str(cfg["name"]),
        time_unit=time_unit,
        channels=channels,
        units={c: table[c].unit for c in channels},
        clinical_names={c: table[c].clinical_variable for c in channels},
        rows=rows,
        omitted_nonfinite={"heart_rate_bpm": 1},
        manifest={
            "series_id": str(cfg["name"]),
            "duration_h": float(cfg["duration_h"]),
            "sample_interval_s": float(cfg.get("sample_interval_s", 60.0)),
            "runtime_version": "BioGears 8.2.0 (mock)",
            "exe_sha256": "a" * 64,
            "wall_s": 0.12,
            "stabilization_s": 0.04,
            "omitted_nonfinite": {"heart_rate_bpm": 1},
        },
        scenario_xml="<Scenario/>",
    )


class BioGearsSimulatorTest(unittest.TestCase):
    def test_self_test_passes(self):
        report = testing.ModuleDriver(BioGearsSimulator).self_test()
        self.assertTrue(report["passed"])
        names = {c["name"] for c in report["checks"]}
        self.assertEqual(
            names,
            {"default-channels-loaded", "scenario-xml-generation", "rejects-crashing-condition"},
        )

    def test_build_scenario_xml_custom_patient_infusion_and_fractional_seconds(self):
        cfg = {
            "name": "custom_sepsis",
            "duration_h": 2.0,
            "sample_interval_s": 60,
            "patient": {
                "sex": "Female",
                "age_yr": 54,
                "height_cm": 165.0,
                "weight_kg": 68.0,
                "heart_rate_baseline_bpm": 74,
                "respiration_rate_baseline": 14,
                "diastolic_bp_baseline_mmHg": 72,
                "systolic_bp_baseline_mmHg": 112,
                "conditions": [{"type": "DiabetesType2", "params": {"InsulinResistanceSeverity": 0.3}}],
            },
            "infection": {"severity": "Severe", "mic_mg_per_L": 8.0, "site": "Skin", "start_h": 0.0},
            "actions": [
                {
                    "type": "infusion",
                    "start_h": 0.5,
                    "duration_h": 1.0,
                    "params": {
                        "Substance": "Norepinephrine",
                        "Concentration": [16.0, "ug/mL"],
                        "Rate": [0.5, "mL/min"],
                    },
                }
            ],
            "save_state_at_h": [1.0],
        }
        xml_text, headers, channels = build_scenario_xml(cfg)
        self.assertEqual(channels, DEFAULT_CHANNELS)
        self.assertEqual(len(headers), len(DEFAULT_CHANNELS))
        self.assertIn("InfectionData", xml_text)
        self.assertIn("SubstanceInfusionData", xml_text)
        self.assertIn('value="0"', xml_text)
        self.assertIn("SerializeStateData", xml_text)
        self.assertIn("DiabetesType2Data", xml_text)

        # Sub-second 0.02 s step multiple (0.36 s = 18 steps) is preserved accurately, not rounded to 0.
        sub_xml, _, _ = build_scenario_xml(
            {
                "name": "subsecond",
                "duration_h": 0.36 / 3600.0,
                "sample_interval_s": 0.02,
                "patient": {"state": "states/StandardMale@0s.xml"},
            }
        )
        self.assertIn('value="0.36"', sub_xml)
        self.assertIn(">states/StandardMale@0s.xml<", sub_xml)
        self.assertNotIn("states/states/", sub_xml)

    def test_validation_rejects_crashing_conditions_bounds_steps_and_mixed_state(self):
        with self.assertRaises(BioGearsRunnerError) as cm:
            validate_scenario_config(
                {
                    "name": "bad_cond",
                    "duration_h": 1.0,
                    "sample_interval_s": 60,
                    "patient": {"conditions": [{"type": "ChronicHeartFailure"}]},
                }
            )
        self.assertEqual(cm.exception.kind, "data_invalid")

        with self.assertRaises(BioGearsRunnerError) as cm:
            validate_scenario_config(
                {
                    "name": "bad_bmi",
                    "duration_h": 1.0,
                    "sample_interval_s": 60,
                    "patient": {"height_cm": 170.0, "weight_kg": 120.0},
                }
            )
        self.assertEqual(cm.exception.kind, "data_invalid")

        with self.assertRaises(BioGearsRunnerError) as cm:
            validate_scenario_config(
                {
                    "name": "bad_step",
                    "duration_h": 1.0,
                    "sample_interval_s": 0.03,
                    "patient": {"state": "StandardMale@0s.xml"},
                }
            )
        self.assertEqual(cm.exception.kind, "invalid_argument")

        with self.assertRaises(BioGearsRunnerError) as cm:
            validate_scenario_config(
                {
                    "name": "mixed_state_demo",
                    "duration_h": 1.0,
                    "sample_interval_s": 60,
                    "patient": {"state": "StandardMale@0s.xml", "age_yr": 45},
                }
            )
        self.assertEqual(cm.exception.kind, "data_invalid")

    def test_lifecycle_ticks_baseline_non_duplication_and_odeuq_export(self):
        with tempfile.TemporaryDirectory() as tmp:
            odeuq_dir = Path(tmp) / "odeuq"

            class MockBioGearsSimulator(BioGearsSimulator):
                _runner_override = staticmethod(_fake_runner)

            driver = testing.ModuleDriver(
                MockBioGearsSimulator,
                parameters={
                    "series_id": "synth_demo_001",
                    "duration_h": 1.0,
                    "channels": ["heart_rate_bpm", "map_mmHg"],
                    "odeuq_output_dir": str(odeuq_dir),
                },
                step="simulate",
                capability={"id": "circle.physiology-simulate", "version": "0.1.0"},
                time={"unit": "h", "start": 0.0, "period": 0.5},
            )
            driver.create()
            driver.initialize()

            res0 = driver.invoke(
                {
                    "observations": {
                        "time_unit": "h",
                        "observations": [
                            {
                                "series_id": "synth_demo_001",
                                "variable_id": "heart_rate_bpm",
                                "time": 0.25,
                                "value": 85.0,
                                "unit": "1/min",
                            }
                        ],
                    }
                },
                tick=0,
            )
            p0 = res0["outputs"]["predictions"]["data"]
            self.assertEqual(p0["issued_at"], 0.5)
            self.assertEqual(p0["time_unit"], "h")
            # Tick 0 emits baseline t=0.0 plus t=0.25 and t=0.50 across 2 channels (6 rows).
            self.assertEqual(len(p0["predictions"]), 6)
            self.assertTrue(any(r["time"] == 0.0 for r in p0["predictions"]))

            res1 = driver.invoke({}, tick=1)
            p1 = res1["outputs"]["predictions"]["data"]
            self.assertEqual(p1["issued_at"], 1.0)
            # Tick 1 emits (0.50, 1.00]: boundary t=0.50 is not re-emitted; NaN HR at t=1.0 is omitted.
            self.assertEqual(len(p1["predictions"]), 3)
            self.assertTrue(all(r["time"] > 0.5 for r in p1["predictions"]))

            driver.finalize()
            diag = driver.diagnostics()
            self.assertEqual(diag["ticks_invoked"], 2)
            self.assertEqual(diag["predictions_emitted"], 9)
            self.assertEqual(diag["observed_rows_seen"], 1)
            self.assertEqual(diag["exe_sha256"], "a" * 64)

            csv_path = odeuq_dir / "data" / "synth_demo_001.csv"
            desc_path = odeuq_dir / "targets" / "synth_demo_001.json"
            self.assertTrue(csv_path.is_file())
            self.assertTrue(desc_path.is_file())

            desc = json.loads(desc_path.read_text(encoding="utf-8"))
            self.assertEqual(desc["schema_version"], "0.0.0")
            self.assertEqual(desc["id"], "synth_demo_001")
            self.assertEqual(desc["data"]["href"], "../data/synth_demo_001.csv")
            self.assertEqual(desc["data"]["sha256"], sha256_bytes(csv_path.read_bytes()))
            self.assertEqual(desc["duplicate_policy"], "error")
            self.assertEqual(desc["time_unit"], "h")
            self.assertEqual([v["id"] for v in desc["variables"]], ["heart_rate_bpm", "map_mmHg"])
            self.assertEqual(desc["x-rows"], 9)

    def test_odeuq_export_validates_ids_duplicates_and_quotes_csv(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Rejects path traversal and non-identifier series_id.
            for bad_id in ("../escape", "001_starts_with_digit", "bad/slash"):
                with self.assertRaises(BioGearsRunnerError) as cm:
                    write_odeuq_target(
                        tmp,
                        series_id=bad_id,
                        time_unit="h",
                        prediction_rows=[{"variable_id": "heart_rate_bpm", "time": 0.5, "value": 80.0}],
                    )
                self.assertEqual(cm.exception.kind, "data_invalid")

            # Rejects duplicate timestamps under duplicate_policy='error'.
            with self.assertRaises(BioGearsRunnerError) as cm:
                write_odeuq_target(
                    tmp,
                    series_id="dup_case",
                    time_unit="h",
                    prediction_rows=[
                        {"variable_id": "heart_rate_bpm", "time": 0.5, "value": 80.0},
                        {"variable_id": "heart_rate_bpm", "time": 0.5, "value": 81.0},
                    ],
                )
            self.assertEqual(cm.exception.kind, "data_invalid")

            # Properly quotes CSV fields containing commas.
            csv_path, _ = write_odeuq_target(
                tmp,
                series_id="quote_case",
                time_unit="h",
                prediction_rows=[{"variable_id": "custom_var", "time": 0.5, "value": 1.5, "unit": "mL,min"}],
                variables=["custom_var"],
                units={"custom_var": "mL,min"},
            )
            with csv_path.open("r", encoding="utf-8", newline="") as fh:
                parsed = list(csv.reader(fh))
            self.assertEqual(parsed[1][4], "mL,min")

    def test_default_dimensionless_unit_allows_lifecycle_check_and_rejects_invoke(self):
        # praenora modules check uses time.unit="1" when no test vectors are present:
        # create/initialize/finalize must succeed, while invoke rejects non-time units.
        driver = testing.ModuleDriver(
            BioGearsSimulator,
            parameters={},
            step="check",
            capability={"id": "circle.physiology-simulate", "version": "0.1.0"},
            time={"unit": "1", "start": 0.0, "period": 1.0},
        )
        driver.create()
        driver.initialize()
        with self.assertRaises(sdk.Error) as cm:
            driver.invoke({}, tick=0)
        self.assertEqual(cm.exception.code, sdk.Status.INVALID_ARGUMENT)
        driver.finalize()

    def test_cancellation_and_timeout_status_mapping(self):
        host = testing.FakeHost(cancel_after=0)
        driver = testing.ModuleDriver(
            BioGearsSimulator,
            parameters={"series_id": "cancel_case"},
            step="simulate",
            capability={"id": "circle.physiology-simulate", "version": "0.1.0"},
            time={"unit": "h", "start": 0.0, "period": 0.5},
            host=host,
        )
        driver.create()
        driver.initialize()
        with self.assertRaises(sdk.Cancelled):
            driver.invoke({}, tick=0)

        def _timeout_runner(*args, **kwargs):
            del args, kwargs
            raise BioGearsRunnerError("timed out", kind="timeout")

        class TimeoutBioGearsSimulator(BioGearsSimulator):
            _runner_override = staticmethod(_timeout_runner)

        t_driver = testing.ModuleDriver(
            TimeoutBioGearsSimulator,
            parameters={"series_id": "timeout_case"},
            step="simulate",
            capability={"id": "circle.physiology-simulate", "version": "0.1.0"},
            time={"unit": "h", "start": 0.0, "period": 0.5},
        )
        t_driver.create()
        t_driver.initialize()
        with self.assertRaises(sdk.Error) as cm:
            t_driver.invoke({}, tick=0)
        self.assertEqual(cm.exception.code, sdk.Status.TIMEOUT)

    def test_missing_biogears_runtime_raises_data_invalid_with_release_url(self):
        old = os.environ.pop("BIOGEARS_BIN", None)
        try:
            driver = testing.ModuleDriver(
                BioGearsSimulator,
                parameters={"series_id": "missing_rt"},
                step="simulate",
                capability={"id": "circle.physiology-simulate", "version": "0.1.0"},
                time={"unit": "h", "start": 0.0, "period": 0.5},
            )
            driver.create()
            driver.initialize()
            with self.assertRaises(sdk.Error) as cm:
                driver.invoke({}, tick=0)
            self.assertEqual(cm.exception.code, sdk.Status.DATA_INVALID)
            self.assertIn("BioGearsEngine/core/releases/tag/v8.2.0", cm.exception.message)
        finally:
            if old is not None:
                os.environ["BIOGEARS_BIN"] = old

    def test_cli_export_odeuq_from_predictions_jsonl(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            pred_jsonl = tmp_path / "predictions.jsonl"
            envelopes = [
                {
                    "data": {
                        "issued_at": 0.5,
                        "time_unit": "h",
                        "predictions": [
                            {
                                "series_id": "cli_demo",
                                "variable_id": "heart_rate_bpm",
                                "time": 0.25,
                                "prediction_kind": "state",
                                "value": 82.5,
                                "unit": "1/min",
                            }
                        ],
                    }
                },
                {
                    "data": {
                        "issued_at": 1.0,
                        "time_unit": "h",
                        "predictions": [
                            {
                                "series_id": "cli_demo",
                                "variable_id": "map_mmHg",
                                "time": 0.75,
                                "prediction_kind": "state",
                                "value": 74.0,
                                "unit": "mmHg",
                            }
                        ],
                    }
                },
            ]
            pred_jsonl.write_text(
                "\n".join(json.dumps(e) for e in envelopes) + "\n",
                encoding="utf-8",
                newline="\n",
            )
            out_dir = tmp_path / "exported"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = cli_main(["export-odeuq", str(pred_jsonl), "--out", str(out_dir)])
            self.assertEqual(rc, 0)
            summary = json.loads(buf.getvalue())
            self.assertEqual(summary["rows"], 2)
            self.assertTrue((out_dir / "data" / "cli_demo.csv").is_file())
            desc = json.loads((out_dir / "targets" / "cli_demo.json").read_text(encoding="utf-8"))
            self.assertEqual(desc["schema_version"], "0.0.0")
            self.assertEqual(desc["x-rows"], 2)


if __name__ == "__main__":
    unittest.main()
