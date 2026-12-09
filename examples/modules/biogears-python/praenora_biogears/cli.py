"""Standalone CLI for running BioGears 8.2.0 and exporting ode-uq-spec targets."""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

from praenora_biogears.runner import BioGearsRunnerError, run_scenario, write_odeuq_target


def _cmd_run(args: argparse.Namespace) -> int:
    try:
        config = json.loads(Path(args.config).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise BioGearsRunnerError(f"failed to load scenario config {args.config}: {exc}", kind="io_error") from exc
    res = run_scenario(
        config,
        runtime_dir=args.runtime,
        out_dir=args.out,
        apptainer_image=args.apptainer_image,
        time_unit=args.time_unit,
        timeout_s=args.timeout_s,
        expected_exe_sha256=args.expected_exe_sha256,
    )
    pred_rows: list[dict[str, Any]] = []
    for row in res.rows:
        t = float(row["time"])
        for ch in res.channels:
            val = row.get(ch)
            if val is not None:
                pred_rows.append(
                    {
                        "series_id": res.series_id,
                        "variable_id": ch,
                        "time": t,
                        "value": float(val),
                        "unit": res.units[ch],
                    }
                )
    out_summary: dict[str, Any] = {
        "status": "ok",
        "series_id": res.series_id,
        "rows": len(res.rows),
        "channels": len(res.channels),
        "wall_s": res.manifest["wall_s"],
        "exe_sha256": res.manifest["exe_sha256"],
    }
    if args.odeuq_out:
        csv_path, desc_path = write_odeuq_target(
            args.odeuq_out,
            series_id=res.series_id,
            time_unit=res.time_unit,
            prediction_rows=pred_rows,
            variables=res.channels,
            units=res.units,
            clinical_names=res.clinical_names,
            extra_metadata={
                "x-runtime-version": res.manifest.get("runtime_version", ""),
                "x-exe-sha256": res.manifest.get("exe_sha256", ""),
                "x-sample-interval-s": res.manifest.get("sample_interval_s"),
            },
        )
        out_summary["odeuq_csv"] = str(csv_path)
        out_summary["odeuq_descriptor"] = str(desc_path)
    print(json.dumps(out_summary, indent=2))
    return 0


def _cmd_export_odeuq(args: argparse.Namespace) -> int:
    """Convert a praenora run outputs/predictions.jsonl file into ode-uq-spec CSV + descriptor."""
    jsonl_path = Path(args.predictions_jsonl)
    try:
        raw_text = jsonl_path.read_text(encoding="utf-8")
    except OSError as exc:
        raise BioGearsRunnerError(f"failed to read {jsonl_path}: {exc}", kind="io_error") from exc
    rows: list[dict[str, Any]] = []
    time_unit: str | None = None
    series_ids: set[str] = set()
    for lineno, line in enumerate(raw_text.splitlines(), start=1):
        if not line.strip():
            continue
        try:
            envelope = json.loads(line)
        except json.JSONDecodeError as exc:
            raise BioGearsRunnerError(
                f"invalid JSON at {jsonl_path}:{lineno}: {exc}", kind="data_invalid"
            ) from exc
        payload = envelope.get("data", envelope)
        if time_unit is None and payload.get("time_unit"):
            time_unit = str(payload["time_unit"])
        for pred in payload.get("predictions") or ():
            series_ids.add(str(pred["series_id"]))
            rows.append(pred)

    if args.series_id:
        rows = [r for r in rows if str(r["series_id"]) == args.series_id]
        chosen_series = args.series_id
    else:
        if len(series_ids) > 1:
            raise SystemExit(
                f"multiple series_ids found in {jsonl_path} ({sorted(series_ids)}); "
                "specify one with --series-id"
            )
        chosen_series = next(iter(series_ids)) if series_ids else ""

    if not rows:
        raise SystemExit(f"no matching prediction rows found in {jsonl_path}")

    csv_path, desc_path = write_odeuq_target(
        args.out,
        series_id=chosen_series,
        time_unit=args.time_unit or time_unit or "h",
        prediction_rows=rows,
    )
    desc = json.loads(desc_path.read_text(encoding="utf-8"))
    print(
        json.dumps(
            {"csv": str(csv_path), "descriptor": str(desc_path), "rows": desc["x-rows"]},
            indent=2,
        )
    )
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        prog="python -m praenora_biogears",
        description="Run a locally installed BioGears 8.2.0 binary and export ode-uq-spec targets.",
    )
    sub = ap.add_subparsers(dest="cmd", required=True)

    run_p = sub.add_parser("run", help="Run a BioGears 8.2.0 JSON scenario config.")
    run_p.add_argument("config", type=Path, help="Scenario JSON config file.")
    run_p.add_argument("--runtime", type=Path, help="BioGears 8.2.0 bin directory (default: $BIOGEARS_BIN).")
    run_p.add_argument("--out", type=Path, help="Directory for raw BioGears outputs (xml, log, manifest).")
    run_p.add_argument("--odeuq-out", type=Path, help="Directory for ode-uq-spec data/<id>.csv and targets/<id>.json.")
    run_p.add_argument("--apptainer-image", type=Path, help="Optional Ubuntu 22.04 .sif image on older Linux.")
    run_p.add_argument("--time-unit", choices=("h", "min", "s"), default="h")
    run_p.add_argument("--timeout-s", type=float, default=None)
    run_p.add_argument("--expected-exe-sha256", type=str, default=None)
    run_p.set_defaults(func=_cmd_run)

    exp_p = sub.add_parser(
        "export-odeuq",
        help="Convert praenora run outputs/predictions.jsonl into ode-uq-spec data/<id>.csv + targets/<id>.json.",
    )
    exp_p.add_argument("predictions_jsonl", type=Path)
    exp_p.add_argument("--out", type=Path, required=True)
    exp_p.add_argument("--series-id", type=str, default=None)
    exp_p.add_argument("--time-unit", choices=("h", "min", "s"), default=None)
    exp_p.set_defaults(func=_cmd_export_odeuq)

    args = ap.parse_args(argv)
    try:
        return int(args.func(args))
    except BioGearsRunnerError as exc:
        print(f"error[{exc.kind}]: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
