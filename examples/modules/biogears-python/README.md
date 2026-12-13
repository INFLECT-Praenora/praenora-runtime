# BioGears 8.2.0 Example Python Module (`circle-biogears-python`)

This example Python module (`praenora.python@0`) runs a locally installed **official BioGears 8.2.0**
physiology engine inside `praenora-runtime` or from the standalone Python CLI, emitting
`pmp.prediction-set@0.1.0` trajectories and `ode-uq-spec` target files (`data/<id>.csv` and
`targets/<id>.json`) compatible with `praenora-runtime`'s target descriptor intake (ADR-0048).

**No BioGears C++ engine code or binaries are bundled in this repository.** Users download or build
the official BioGears 8.2.0 release on their own machine and point this module at it via
`BIOGEARS_BIN` or the step parameter `runtime_dir`.

## 1. Install Official BioGears 8.2.0

Download or build the official **BioGears 8.2.0** release from the upstream BioGears project:

- **Official GitHub Release (v8.2.0):** https://github.com/BioGearsEngine/core/releases/tag/v8.2.0
  (all releases: https://github.com/BioGearsEngine/core/releases)
- **Official BioGears Documentation:** https://biogearsengine.com/

Verify that the BioGears runtime `bin` directory contains the `bg-scenario` executable
(`bg-scenario.exe` on Windows, `bg-scenario` on Linux) alongside the BioGears runtime data
directories (`patients/`, `states/`, `substances/`, `config/`, `environments/`, `nutrition/`).

Set `BIOGEARS_BIN` to that directory (or pass `runtime_dir` in workflow parameters / `--runtime` on
the CLI):

```powershell
# Windows (PowerShell)
$env:BIOGEARS_BIN = "C:\path\to\biogears-8.2.0\bin"
& "$env:BIOGEARS_BIN\bg-scenario.exe" -v
```

```bash
# Linux (Ubuntu 22.04+ / glibc >= 2.29)
export BIOGEARS_BIN=/path/to/biogears-8.2.0/bin
"$BIOGEARS_BIN/bg-scenario" -v
```

**Older Linux hosts (glibc < 2.29, such as Rocky Linux 8):** The official BioGears 8.2.0 Linux
binary requires glibc 2.29 or newer. Run it inside an Ubuntu 22.04 Apptainer/Singularity image with
`libxerces-c3.2` installed, and pass the `.sif` path via `apptainer_image` (workflow parameter) or
`--apptainer-image` (CLI).

## 2. Build and Check in `praenora-runtime`

When `praenora-runtime` is configured with `PRAENORA_WITH_PYTHON_ENVIRONMENT=ON` and
`PRAENORA_BUILD_EXAMPLES=ON`, `examples/modules/biogears-python` is built automatically with
`praenora_add_python_module()` into `<build>/modules/circle-biogears-python/` and installed with the
`Examples` component. The examples archive that the target `package_examples` makes from that
component leaves it out, since it needs a physiology engine that the user installs; so do the
examples archives that the CI workflow adds to the releases it drafts from now on (v0.2.0 has
none). Build the module, or install the component, to use it.

The generated native library is a thin ABI shim that loads `praenora_biogears` through
`praenora.python@0` and embeds the SHA-256 digest of `praenora_biogears/` (including
`biogears_channels.csv`) so the runtime's run fingerprint covers the module sources.

Inspect the catalog and run the contract checks (including `self_test`, no BioGears installation
required):

```bash
praenora catalog list --catalog-path examples/modules/biogears-python/catalog

praenora modules check \
  build/<preset>/modules/circle-biogears-python/circle-biogears-python.pmm.json \
  --catalog-path examples/modules/biogears-python/catalog
```

## 3. Run Workflows with `praenora`

Once `BIOGEARS_BIN` is set (or `runtime_dir` is added under `steps.simulate.parameters`):

```bash
# 1. Standalone BioGears simulation -> pmp.prediction-set + ode-uq-spec export
praenora run examples/modules/biogears-python/examples/workflow-simulate.yaml \
  --catalog-path examples/modules/biogears-python/catalog \
  --module-path build/<preset>/modules \
  --output-dir out/sim_run

# 2. Descriptor-bound observation replay alongside BioGears simulation (ADR-0048)
praenora run examples/modules/biogears-python/examples/workflow-clinical-descriptor.yaml \
  --catalog-path examples/modules/biogears-python/catalog \
  --module-path build/<preset>/modules \
  --output-dir out/replay_run
```

On Linux and macOS, you can also run the Python step in a module host with `--isolation process`.

## 4. Standalone Python CLI (No CMake Required)

`praenora_biogears` uses only the Python 3.10+ standard library (zero third-party pip dependencies).

```bash
# Run a scenario and export ode-uq-spec data/<id>.csv + targets/<id>.json
PYTHONPATH=examples/modules/biogears-python \
  python3 -m praenora_biogears run examples/modules/biogears-python/examples/sample_scenario.json \
  --runtime "$BIOGEARS_BIN" \
  --out out/raw_run \
  --odeuq-out out/odeuq_exported

# Convert an existing praenora run outputs/predictions.jsonl file into ode-uq-spec format
PYTHONPATH=examples/modules/biogears-python \
  python3 -m praenora_biogears export-odeuq out/sim_run/outputs/predictions.jsonl \
  --out out/odeuq_from_praenora
```

The `ode-uq-spec` exporter writes:

- `data/<series_id>.csv`: deterministic UTF-8 LF long-form CSV
  (`series_id,variable_id,time,value,unit,missing`), non-finite values omitted, capped at the
  256 MiB observation-CSV limit (ADR-0022).
- `targets/<series_id>.json`: target descriptor conforming to
  `spec/ode-uq/target.0.0.schema.json` with CSV SHA-256, variable units, and
  `duplicate_policy: "error"`, accepted directly by `inputs.<name>.descriptor`.

## 5. Known BioGears 8.2.0 Engine Constraints

`praenora_biogears` validates these engine constraints before launching `bg-scenario` (returning
`DATA_INVALID` or `INVALID_ARGUMENT` immediately):

- **Fixed timestep:** `duration_h * 3600`, `sample_interval_s`, and action `start_h`/`duration_h`
  must be multiples of `0.02 s`.
- **Demographics bounds:** Age `18-105 yr`, height `137.16-213.36 cm`, BMI `16-30`, HR baseline
  `50-109 bpm`, RR baseline `10-20 /min`, DBP `60-80 mmHg`, SBP `90-120 mmHg`,
  `SBP - DBP >= 25 mmHg`.
- **Unsupported/crashing conditions blocked:** `ChronicVentricularSystolicDysfunction`,
  `ChronicHeartFailure`, and `Dehydration` are rejected before engine launch.
- **Reproducibility:** Set `expected_exe_sha256` in step `parameters` to pin the exact BioGears
  executable digest inside the `praenora-runtime` run fingerprint.

## 6. Unit Tests

The unit test suite uses `praenora.sdk.testing.ModuleDriver` and requires neither a built runtime
nor a BioGears installation:

```bash
ctest --preset <preset> -R python.example_biogears -V
# or directly from a checkout:
python3 -I -B examples/modules/biogears-python/test_biogears_python.py -v
```
