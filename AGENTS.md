# AGENTS.md

Guide for coding agents and human contributors working in `praenora-runtime`. Read it before
changing anything.

## Purpose

Praenora is a configurable system for continuous modeling and forecasting. This repository is its
integration layer:

- **Runtime (host):** `praenora_runtime` (`Praenora::Runtime`) validates a workflow configuration,
  discovers and loads modules, runs the workflow deterministically and reports status, metrics
  and logs, which it can export to an OpenTelemetry collector over OTLP.
- **Module SDK:** `Praenora::ModuleSDK`, the C ABI v0 headers plus an optional header-only C++
  adapter, a CMake helper and an in-process test kit; for modules in Python, the pure-Python
  package `praenora.sdk` with its test kit and the CMake helper that builds a Python module's
  native library.
- **Protocol:** the Praenora Module Protocol (PMP) and Praenora Module Manifest (PMM) documents,
  their JSON Schemas and the protocol catalog.
- **Surfaces:** the C++ API, the `praenora` CLI, which also serves the control and status API over
  HTTP, and the Python package `praenora.runtime`.

Modules implement the science. They live in their own repositories and build against the SDK;
this repository holds only example and test modules.

## Status

The MVP is complete: the runtime (validation, discovery, loading, the engine with its run record,
outputs and message trace, metrics, status and health), the module SDK, the protocol schemas and
catalog, the C++ API, the `praenora` CLI, the Python bindings, the example modules and workflow,
the contract checks, the install rules and CMake package, the performance probe, the tests and the
documentation. It is verified on macOS arm64 with AppleClang (Debug, Release, AddressSanitizer
and ThreadSanitizer builds, and a Python wheel built offline), and by CI (below) with the CI
presets: Release on Linux x86-64 with GCC 13.3, Release and Debug on Windows x86-64 with MSVC
19.44, and Release on macOS arm64 with AppleClang 21, each with yaml-cpp, spdlog and GoogleTest
downloaded in fetch mode. Not yet verified: the other Linux presets (Debug and the sanitizer
builds), other compilers on Linux and Windows, the distributions' and vcpkg's packages,
downloading nlohmann/json in fetch mode (CI takes it from the bundle),
and a wheel build that downloads its build requirements, on any platform.

Since the MVP: service providers (engines loaded on demand, one per process, listed by
`praenora providers list`), module manifests 0.2 that declare the services a module requires, run
records 0.2 that put each service's provider and engine into the fingerprint, and the simulation
service `praenora.simulation@0` (`simulation.h`; level A simulates, level B hands out the compiled
model's functions) with the fixture provider `test-simulation`, and the model conversion service
`praenora.model-conversion@0` (`model_conversion.h`; translating one model source, such as Antimony
to SBML and back) with the fixture provider `test-conversion`. The optional provider `roadrunner`
(libRoadRunner) is built only with `PRAENORA_WITH_ROADRUNNER=ON`; it is verified on macOS arm64
with libRoadRunner 2.11.0 and LLVM 13.0.1 (every test of a Debug build; the labels `unit`,
`contract`, `negative`, `lifecycle`, `integration` and `install` of a ThreadSanitizer build). The
optional provider `antimony` (libAntimony) is built only with `PRAENORA_WITH_ANTIMONY=ON`; it is
verified on macOS arm64 with libAntimony 3.3.0, built from source against libRoadRunner 2.11.0's
dependencies (every test of a Debug build, alone and with the roadrunner provider; the labels
`unit`, `contract` and `integration` of a ThreadSanitizer build). CI builds and tests both
providers on every platform key, against the dependency bundles. Compiling module code through
libRoadRunner (level C) is future work, and so are hierarchical SBML output, CellML and a
WebAssembly build of the conversion engine.

Process isolation: a step's module instance can run in a module host (`praenora-module-host`, a
process of its own, with the providers its module uses), so that a crash fails only that step
(`MODULE_CRASHED`) and a call that never returns is ended by killing the module host; steps in
module hosts can share compiled models through a store in the runtime's process
(`share_compiled_models`); and on macOS a module host can apply a restricted sandbox profile to
itself (`sandbox: restricted`: its own process gets no network, no new processes and no writes
outside its own temporary directory, which limits a module but is no boundary against one meant to
do harm) ([docs/specs/process-isolation.md](docs/specs/process-isolation.md)). It is POSIX only and
verified on macOS arm64 and, by CI, on Linux x86-64; Windows refuses process mode in this version,
and the Python wheel holds no module host. The tests of the restricted profile skip, saying
"nested sandbox:", where the tests run in a sandbox already; CI's macOS job runs them. The
contract checks still run modules in the runtime's process (OQ-32), and process isolation and the
profile on Linux and
Windows are open questions (OQ-31).

CI and releases: the GitHub Actions workflow `.github/workflows/build.yml` builds and tests every
pull request to `main` with the CI presets of the four platform keys, against the dependency
bundles that `cmake/PraenoraRuntimeDepsPin.cmake` pins and, since the Python environment (below),
the Python environment bundles that `cmake/PraenoraRuntimePyenvPin.cmake` pins, archives each
installation and its examples, checks that each archive needs only the system's libraries and its
own, and runs the example workflow from the two archives unpacked into one directory; run by
hand on `main` with the input `publish`, it drafts a release `v<version>` with the archives, which
an administrator publishes ([docs/releasing.md](docs/releasing.md)). It first passed on all four
keys on 2026-11-22, in its fifth and sixth runs; the sixth, on `main` with `publish`, drafted the
first release, v0.2.0, which an administrator published the same day
([docs/releasing.md](docs/releasing.md#what-the-runs-verified)). No run has yet used the Python
environment's pin, nor made the examples archives.

Control and status API and OTLP export (OQ-9, resolved: the maintainer accepted
[ADR-0042](docs/adr/ADR-0042-control-and-status-api-over-http.md) and
[ADR-0043](docs/adr/ADR-0043-otlp-export-of-metrics-and-logs.md) on 2026-11-23): the `praenora`
tool serves an HTTP API on a Unix socket (POSIX) or a TCP address, for its one run
(`praenora run --listen`) or for runs it opens on request from a configuration root
(`praenora serve`), with the scopes `read` and `control`, bearer tokens read from files, a check
of the `Host` header, an OpenAPI 3.1 document (`spec/openapi/`) and Prometheus text;
`praenora status --server` is its client ([docs/specs/control-api.md](docs/specs/control-api.md)).
The server is a third front end
(`src/server/`, the static `praenora_server`, linked by the tool only): the runtime library opens
no listener. The runtime exports its metrics and logs to an OpenTelemetry collector over OTLP/HTTP
with JSON, configured by the `OTEL_*` variables or `RuntimeOptions::telemetry`
([docs/specs/observability.md](docs/specs/observability.md#otlp-export)); a failed export never
changes health, and every attribute key of the logs and the metrics carries the prefix
`praenora.` (but `logger`, which in OTLP is the scope's name). Both use cpp-httplib 0.67,
header-only and without TLS. Neither changes a run's outputs, run record or fingerprint. Verified
on macOS arm64 with AppleClang: the Debug, Release, AddressSanitizer and ThreadSanitizer
builds and their tests, those that open listeners from a shell outside any sandbox in the Debug
and ThreadSanitizer builds; the `ci-macos-arm64-release` preset with installed packages, offline,
and its tests outside any sandbox; and a Python wheel built offline. CI then built and tested all
of it on every platform key, with cpp-httplib downloaded at its pinned commit and the listener
tests run with `PRAENORA_TESTS_REQUIRE_LISTENERS=1` (the workflow's run 45165537866;
[docs/releasing.md](docs/releasing.md#what-the-runs-verified)).
Not yet verified: the distributions' and vcpkg's cpp-httplib packages; and the OpenAPI document
checked with official OpenAPI tooling. Tracing spans are not
exported (OQ-33). The listener tests skip, saying "local listener refused:", where listeners are
refused (in a sandbox, for example); the `ci-*` test presets make that refusal a failure.

Python environment
([ADR-0044](docs/adr/ADR-0044-python-modules-and-providers-through-an-embedded-environment.md),
[ADR-0045](docs/adr/ADR-0045-python-environment-pinned-in-ci-and-installation.md), Proposed):
modules and service providers can use the Python packages of the pinned environment that
praenora-runtime-pyenv builds (CPython 3.12 and the distributions its lock pins), in a build with
`PRAENORA_WITH_PYTHON_ENVIRONMENT=ON` against a bundle of that repository, found as a CMake package
and never downloaded by the build ([docs/specs/python-service.md](docs/specs/python-service.md)).
One internal library, the Python core (`praenora-python-core`), embeds CPython and links the
environment's libpython; the providers that run Python link no Python and load it at their start,
so a process holds one interpreter (isolated, hash seed 0, never finalized). The provider `python`
offers the service `praenora.python@0` (`python.h`: Python objects created and called with JSON
documents); its engine names the interpreter and the environment's lock, and so does the
fingerprint. A Python module is a class derived from `praenora.sdk.Module` and a native module
library that `praenora_add_python_module()` generates, which requires that service and needs no
Python to build; the directory digest of its Python sources is compiled into the library, so the
fingerprint follows them, and sources changed after the build are refused. A provider of this
repository can implement a service's typed table in Python (`praenora_add_python_provider()`,
internal; only the fixture provider `test-python-echo` does). What Python code prints or logs
becomes log records of its step; `multiprocessing` starts children with `spawn`, their output on
standard error; a process that runs another interpreter, such as the Python front end's, refuses
the provider's start, and such a step runs in a module host. An installation holds the environment
unchanged (`lib/praenora/python-environment/`), the provider `python` with the core and
`praenora.sdk` (`lib/praenora/providers/python/`) and the environment's license files, and can be
moved; the example module `example-predictor-python` (numpy) gives the C++ predictor's outputs,
but for the start of each message's id, which names the run. `python.h`, `python_module.hpp`,
`praenora_add_python_module()` and `praenora_python_directory_digest()` are built and installed
whatever the option says, and the wheel takes `praenora.sdk` too (`wheel.packages`). Verified
on macOS arm64 with AppleClang 17, against the released macOS bundle of praenora-runtime-pyenv 0.1.0
(CPython 3.12.16), each preset built in a clean tree and tested from a shell outside any sandbox
with `PRAENORA_TESTS_REQUIRE_LISTENERS=1`, every build without warnings but that of
`ci-macos-arm64-release` (below): every test of the Debug and Release builds (1344 each), of the
AddressSanitizer and ThreadSanitizer builds (1342 each, no report; `python.unittest` disabled as in
every sanitizer tree, and under AddressSanitizer one test skipped, since module libraries stay
loaded there) and of a build with the roadrunner and antimony providers too (1484), among them a
roadrunner step beside a Python step that imports the environment's `roadrunner` package, in one
process (the provider started first); every test of the builds without the option (1246; 1244 in the
sanitizer trees; 1384 with both providers); `ci-macos-arm64-release` with the bundle downloaded
through the pin (1484), but with Homebrew's packages, on which its linker printed notes, and a
dependency bundle built locally; a wheel built offline that holds `praenora.sdk`; and the pinned
release, downloaded and checked through the pin. Not yet verified: Linux and Windows (not compiled
yet), CI's runs with the environment and their archives, and the other load order beside the
roadrunner provider.
Windows has no module host in this version, so there Python steps run in the tool's process only,
and the Python front end cannot run them.

Timing profile of a run ([ADR-0046](docs/adr/ADR-0046-timing-profile-of-a-run.md), Proposed):
every run's status snapshot, so also the status file, the control API, the run record's
`execution.final_status` and Python, says where the run's time went: each step's `timings` (its
module's load, its lifecycle calls with their outcomes, its invocations split into the exclusive
parts `prepare`, `library_wait`, `transport`, `module`, `services`, `check` and `validation`, and,
per service key, its calls through the public services and its lookups through `get_service`) and
the workflow's (opening, the start and the providers' loads in it, the ticks' statistics and parts,
the teardown), with metric points of them (`metrics_json()`, OTLP, Prometheus), where
`praenora.workflow.tick.duration` is now a summary. With `outputs.trace_timings`
(`praenora run --trace-timings`, Python `trace_timings=`, the control API's `trace_timings`) and an
output directory, a run also writes its timing profile, `trace/timings.json`: a timeline of every
tick, call, service call and lookup in the Chrome trace event format, which Perfetto opens, named
by the run record's `execution.timings`. The calls a module makes to `praenora.simulation@0`,
`praenora.model-conversion@0` and `praenora.python@0` are timed by forwarding tables of the
providers' tables that the host API's `get_service` hands out, in module hosts too, which report
each call's timing to the runtime in a channel frame of their own (`timing`); the functions of a
compiled model's kernel are not timed. None of it changes a run's outputs, message trace,
reproducibility section or fingerprint. Specified in
[docs/specs/observability.md](docs/specs/observability.md#timing-profile) (with the snapshot's
timings and the metric points),
[docs/specs/runtime-services.md](docs/specs/runtime-services.md#timing) and
[docs/specs/process-isolation.md](docs/specs/process-isolation.md#timing-reports); tracing spans
are still OQ-33. Verified on macOS arm64 with AppleClang, each preset built and tested from a shell
outside any sandbox with `PRAENORA_TESTS_REQUIRE_LISTENERS=1`, every build without compiler
warnings: every test of the Debug and Release builds (1347 each), of the AddressSanitizer and
ThreadSanitizer builds (1345 each; `python.unittest` disabled as in every sanitizer tree), of a
build with the roadrunner and antimony providers (1485) and, with the Python environment, of the
Debug build (1446), its ThreadSanitizer build (1444) and a build with both providers (1586); and
`ci-macos-arm64-release` with warnings as errors (1586), with Homebrew's packages and a dependency
bundle built locally, on which its linker printed notes. Not yet verified: Linux and Windows (CI),
and the Python environment's AddressSanitizer build.

Target descriptor intake ([ADR-0048](docs/adr/ADR-0048-target-descriptor-intake.md), Proposed): an
`observation-csv` input may name an `ode-uq-spec` target descriptor with `descriptor`, beside
`path` or instead of it ([docs/configuration.md](docs/configuration.md#target-descriptor)). It is
optional and explicit: an input without one is read and fingerprinted as before, and no
descriptor is ever discovered. The descriptor is strict JSON whatever its file is called (JSON
with an error is `PARSE_ERROR`, text that is not JSON, such as YAML, `UNSUPPORTED`), has
`schema_version` `0.0.0` and is validated against the schema as ode-uq-spec publishes it
(`spec/ode-uq/target.0.0.schema.json`, JSON Schema 2020-12, embedded under `ode-uq/`; not a
Praenora document format, so not in `spec/schemas/` or the schema registry; under that project's
MIT license, whose file is beside it and in every installation). With it the runtime reads the
CSV that `data.href` names (checking `data.sha256`) in the descriptor's dialect and column
mapping, refuses rows of variables or in units that the descriptor does not declare and
duplicates under its `duplicate_policy`, and delivers only the rows of variables whose role is
`response`; rows of other roles, values outside a variable's bounds, columns the descriptor does
not list and a missing `time_unit` are warnings (`TARGET_DATA_INVALID` with severity warning),
one per kind. The input's fingerprint entry gains `descriptor: {digest, schema_version}`, the
digest covering what decides what the runtime does with the data, and the run record's
`execution.inputs.<input>` gains `rows_not_delivered_by_role` and `descriptor_id` (run-record 0.2
and workflow-config 0.1, changed in place). Not built: the aggregating duplicate policies
(`UNSUPPORTED`), remote `data.href` files (the configuration's `path` must name the file), and
routing covariates and time-varying inputs to modules, which is a separate piece of work that is
still undecided; the message types and capabilities of OQ-15 stay open. Verified by the workflow
of [docs/releasing.md](docs/releasing.md), run by hand on the change's branch in a fork of this
repository: on every platform key (`linux-x64-release`, `macos-arm64-release`,
`windows-x64-release` and `windows-x64-debug`) it configured, built and passed every test, the
Python bindings' tests of the descriptor among them (`tests/python/test_workflow.py`, in
`python.unittest`). Also verified on macOS arm64 with AppleClang 17: every test of a Debug build
with both providers and the Python environment, and of the AddressSanitizer and ThreadSanitizer
builds, and on Linux x86-64 with GCC 13.3, without warnings as errors: every test of the
`linux-x64-asan` preset ([docs/platforms.md](docs/platforms.md#verification-status)). Not yet
verified: the `linux-x64-tsan` preset with this change, and a run of the workflow in this
repository.

## Setup and commands

**Dependencies.** CMake 3.24+; Ninja (Linux, macOS) or Visual Studio 2022 (Windows); GCC 9+,
Clang 10+, AppleClang 13+ or MSVC 19.29+; nlohmann/json 3.11+, jsoncons 1.10.0 exactly
(header-only), yaml-cpp 0.8+ (0.7 works through a target shim), spdlog 1.10+, cpp-httplib 0.67
(header-only; 0.67.x only), GoogleTest 1.11+; for the Python bindings SWIG 4.0+ and Python 3.10+
with headers.

- macOS: `brew install cmake ninja swig nlohmann-json yaml-cpp spdlog googletest`
- Ubuntu 24.04+ (not yet verified): `sudo apt install cmake ninja-build g++ nlohmann-json3-dev
  libyaml-cpp-dev libspdlog-dev libgtest-dev swig python3-dev`
- Fedora (not yet verified): `sudo dnf install cmake ninja-build gcc-c++ json-devel yaml-cpp-devel
  spdlog-devel gtest-devel swig python3-devel`
- Windows (not yet verified): Visual Studio 2022 with the libraries from vcpkg or conda-forge.
- jsoncons (the JSON Schema validator, header-only) is needed on every platform at exactly 1.10.0
  (`find_package(jsoncons 1.10.0 EXACT CONFIG)`). A package manager may have no jsoncons package
  or may ship another version than that one; what each had when it was last checked is in
  [docs/platforms.md](docs/platforms.md#jsoncons). So configure with
  `-DPRAENORA_FETCH_DEPENDENCIES=ON`, or list a prefix that holds 1.10.0 in `CMAKE_PREFIX_PATH`:
  one you install it into, or `<bundle>/jsoncons` of a dependency bundle (below), from which the
  `ci-*` presets take it.
- cpp-httplib 0.67 is needed on every platform, header-only, for the runtime's OTLP export, the
  control API and the listener tests. Install it into a local prefix with the commands in
  [docs/platforms.md](docs/platforms.md#cpp-httplib), which clone it outside the checkout, then
  list that prefix in `CMAKE_PREFIX_PATH`, or its `lib/cmake/httplib` in `httplib_DIR`. The
  distributions' and vcpkg's packages are not yet verified, and a package whose header is compiled
  into a library (`HTTPLIB_COMPILE`) stops the configuration. It is not in the dependency bundles.
- Instead of installing packages, configure with `-DPRAENORA_FETCH_DEPENDENCIES=ON`: installed
  packages are still preferred and only missing ones are downloaded, at pinned commits. A default
  build never uses the network.
- jsoncons is header-only, so a sanitizer build instruments it with the rest of the runtime; no
  option is needed.
- Optional, for the roadrunner provider only: an installed libRoadRunner 2.11 (its static library
  `roadrunner-static` and the packages it links) and the LLVM 13 it was built with, never
  downloaded; [docs/platforms.md](docs/platforms.md#the-roadrunner-provider) says what to install
  and how CMake finds it.
- Optional, for the antimony provider only: libAntimony 3.3 built from source as a static library
  (`antimony-static`) against libSBML (with comp), SBMLNetwork and expat, such as libRoadRunner's
  dependencies, never downloaded; [docs/platforms.md](docs/platforms.md#the-antimony-provider) says
  how to build it and how CMake finds it.
- A dependency bundle of praenora-runtime-deps holds nlohmann/json (in its `json-schema-validator`
  directory, with the validator the runtime no longer uses), jsoncons 1.10.0 (in `jsoncons`, since
  0.2.0), and libRoadRunner, LLVM and libAntimony, built; `cmake/PraenoraRuntimeDepsPin.cmake`
  pins its release (0.2.0) and, for each platform key of `PRAENORA_RUNTIME_DEPS_PLATFORMS` (such as
  `macos-arm64-release`), the archive's name and SHA-256.
  `cmake -DPLATFORM=<key> -DDESTINATION=<dir> -P cmake/praenora_fetch_runtime_deps.cmake`
  downloads the archive (up to 3 attempts), checks the pinned SHA-256, unpacks it into `<dir>` and
  prints `PRAENORA_RUNTIME_DEPS=<bundle>`, an absolute path (appended to the file that
  `GITHUB_ENV` names, when set); the local presets then list the bundle's directories
  ([docs/developer-guide.md](docs/developer-guide.md#using-a-dependency-bundle)). Build with the
  bundle's compiler or a newer one of the same family. A download from the release is verified by
  CI, whose jobs download their bundles with it
  ([docs/releasing.md](docs/releasing.md#what-the-runs-verified)).
- Optional, for the Python environment only (`PRAENORA_WITH_PYTHON_ENVIRONMENT=ON`): a Python
  environment bundle of praenora-runtime-pyenv for the platform key (CPython 3.12, the packages its
  lock pins and the CMake package `PraenoraRuntimePyenv`), found through `CMAKE_PREFIX_PATH` or
  `PraenoraRuntimePyenv_DIR`, never downloaded by the build; the package refuses another platform,
  a macOS deployment target older than the bundle's (14.0 for 0.1.0) or an older MSVC toolset.
  `cmake/PraenoraRuntimePyenvPin.cmake` pins its release and, for each key of
  `PRAENORA_RUNTIME_PYENV_PLATFORMS`, the archive's name and SHA-256 (the environment is built in
  Release only, so `windows-x64-debug` names the Windows Release archive).
  `cmake -DPLATFORM=<key> -DDESTINATION=<dir> -P cmake/praenora_fetch_runtime_pyenv.cmake` fetches
  one as the dependency bundle's script does, with which it shares
  `cmake/praenora_fetch_bundle.cmake`, and prints `PRAENORA_RUNTIME_PYENV=<bundle>`
  ([docs/developer-guide.md](docs/developer-guide.md#the-python-environment)). A download from the
  release through the pin is verified locally for `macos-arm64-release`, not yet by CI.
- Optional, for the AsyncAPI parser tests only: Node.js and `@asyncapi/parser` 3.6.6, installed
  with npm into a directory outside the checkout, never downloaded by the build;
  [docs/testing.md](docs/testing.md#the-official-asyncapi-parser) says how.

**Local presets.** Copy `CMakeUserPresets.json.example` to `CMakeUserPresets.json` (git-ignored)
and edit its hidden `dev-local` preset: `CMAKE_PREFIX_PATH` (dependency prefixes, `;`-separated),
`Python3_EXECUTABLE` and `PRAENORA_FETCH_DEPENDENCIES`, and `httplib_DIR` when cpp-httplib's
prefix should stay off `CMAKE_PREFIX_PATH` (it may hold other packages). On macOS, add
`CMAKE_OSX_DEPLOYMENT_TARGET` only when your dependency binaries target a newer macOS than the
project default of 11.0 (Homebrew builds for the running release); otherwise the linker warns
about every such library. The `dev`, `dev-release`, `dev-asan` and `dev-tsan` presets inherit
`macos-arm64-*`; on Linux or Windows, inherit `linux-x64-*` or `windows-x64-*` instead. For the
roadrunner provider, add a hidden `dev-roadrunner-local` preset (the libRoadRunner and LLVM
prefixes in `CMAKE_PREFIX_PATH`, `LLVM_INSTALL_PREFIX`, `PRAENORA_WITH_ROADRUNNER=ON`) and the
presets `dev-roadrunner` and `dev-roadrunner-tsan`, which inherit it before `dev-local`
([docs/developer-guide.md](docs/developer-guide.md#the-roadrunner-provider)). For the antimony
provider, likewise a hidden `dev-antimony-local` preset (the libAntimony and libSBML prefixes,
`PRAENORA_WITH_ANTIMONY=ON`) with the presets `dev-antimony` and `dev-antimony-tsan`, and for both
providers a hidden `dev-engines-local` preset (both prefix lists, `LLVM_INSTALL_PREFIX`, both
options) with the preset `dev-engines`
([docs/developer-guide.md](docs/developer-guide.md#the-antimony-provider)). For the Python
environment, a hidden `dev-python-local` preset (`CMAKE_PREFIX_PATH` with the bundle's directory
beside the other prefixes, `CMAKE_OSX_DEPLOYMENT_TARGET` at least `14.0`,
`PRAENORA_WITH_PYTHON_ENVIRONMENT=ON`) with the presets `dev-python`, `dev-python-release`,
`dev-python-asan` and `dev-python-tsan`, which inherit it before `dev-local`; with both providers
too, a hidden preset that joins the three prefix lists, with `LLVM_INSTALL_PREFIX` and the three
options, and a preset of your own such as `dev-python-engines`
([docs/developer-guide.md](docs/developer-guide.md#the-python-environment)).

**Configure, build, test.** Trees go to `build/<preset>`; installs go to `install/<preset>`.

```bash
cmake --preset dev                             # prints one line per dependency
cmake --build --preset dev
ctest --preset dev                             # output is shown for failing tests
./build/dev/bin/praenora version --json
ctest --preset dev -L unit                     # one label
ctest --preset dev -R '^Version\.'             # one suite (CTest names are Suite.Case)
ctest --preset dev --output-junit junit.xml    # JUnit XML in build/dev/junit.xml
ctest --preset dev -L python -V                # the Python tests, each one listed
PYTHONPATH=build/dev/python python3 -c 'import praenora.runtime as pr; print(pr.version())'
cmake --install build/dev                      # into install/dev; --prefix <dir> for another
cmake --install build/dev --component Examples # the example modules and workflow, and licenses
cmake --build --preset dev --target package    # its archive and .sha256, in build/dev/package
cmake --build --preset dev --target package_examples  # the examples archive, package-examples/
ctest --preset dev -L perf -V                  # the performance probe's JSON reports
ctest --preset dev -L isolation                # process isolation: module hosts, white-box
ctest --preset dev -L docs -V                  # the documentation checked against the tree
ctest --preset dev -L ci                       # the CI tooling: fetch script, workflow checks
ctest --preset dev -L tools -V                 # the developer scripts: the schema migration
ctest --preset dev -L 'server|python'          # listener tests: they skip where none is allowed
PRAENORA_TESTS_REQUIRE_LISTENERS=1 ctest --preset dev -L 'server|python'  # outside any sandbox
./build/dev/bin/praenora providers list --provider-path build/dev/test-providers/test-simulation
./build/dev/bin/praenora serve --listen "unix:${TMPDIR:-/tmp}/praenora.sock" \
    --config-root examples/workflows/estimate-predict --output-root "${TMPDIR:-/tmp}/served" \
    --module-path build/dev/modules            # the control API, until Ctrl+C
./build/dev/bin/praenora status --server "unix:${TMPDIR:-/tmp}/praenora.sock"  # its runs
OTEL_EXPORTER_OTLP_ENDPOINT=http://127.0.0.1:4318 ./build/dev/bin/praenora run <config>  # OTLP
ctest --preset dev-roadrunner                  # with the roadrunner provider (local presets)
ctest --preset dev-roadrunner-tsan -L contract # its concurrency checks under ThreadSanitizer
ctest --preset dev-antimony                    # with the antimony provider (local presets)
ctest --preset dev-antimony-tsan -L 'contract|integration|unit'
ctest --preset dev-engines                     # both providers, in one process too
cmake -DPLATFORM=macos-arm64-release -DDESTINATION="$HOME/praenora-runtime-pyenv" \
    -P cmake/praenora_fetch_runtime_pyenv.cmake  # a Python environment bundle, through the pin
ctest --preset dev-python                      # with the Python environment (local presets)
ctest --preset dev-python -L python -V         # python.unittest, python.sdk, the example's class
ctest --preset dev-python-tsan -L 'contract|negative|integration'
./build/dev-python/bin/praenora providers list # the provider python, without a provider path
./build/dev-python/bin/praenora run examples/workflows/estimate-predict/workflow-python.yaml \
    --module-path build/dev-python/modules --output-dir "${TMPDIR:-/tmp}/python-run" \
    --isolation process                        # the example with its Python predictor
```

**CI.** A build job of `.github/workflows/build.yml` runs these commands for its key, with
`<key>` one of `PRAENORA_RUNTIME_DEPS_PLATFORMS` and `<python>` the Python 3.12 that
`actions/setup-python` set up ([docs/releasing.md](docs/releasing.md#the-workflow)):

```bash
cmake -DPLATFORM=<key> -DDESTINATION=<runner temp>/deps -P cmake/praenora_fetch_runtime_deps.cmake
cmake -DPLATFORM=<key> -DDESTINATION=<runner temp>/pyenv -P cmake/praenora_fetch_runtime_pyenv.cmake
cmake --preset ci-<key> -DPython3_EXECUTABLE=<python>
cmake --build --preset ci-<key> --parallel
ctest --preset ci-<key>
cmake --build --preset ci-<key> --target package      # PACKAGE on the windows-* keys
cmake --build --preset ci-<key> --target package_examples
gh workflow run build.yml --ref main -f publish=true  # by a maintainer: drafts v<version>
```

The Python line needs the interpreter the build found (`Python3_EXECUTABLE`): the extension is
built for one Python version. An installation holds the `praenora` tool, the runtime library,
the headers, the CMake package (`lib/cmake/Praenora`: `find_package(Praenora COMPONENTS Runtime
ModuleSDK)`; `ModuleSDK` alone needs no other package, and holds `praenora_add_python_module()`
and `praenora_python_directory_digest()` too), the schemas and catalog (`share/praenora`), the
license files (`share/praenora/licenses`: `praenora-runtime/LICENSE`, `ode-uq-spec/LICENSE` for
the embedded `spec/ode-uq/` schemas, those of the dependencies
built in the tree and the contents of the directories that `PRAENORA_THIRD_PARTY_LICENSE_DIRS`
names) and, when built, the roadrunner provider (`lib/praenora/providers/roadrunner`) and the
antimony provider (`lib/praenora/providers/antimony`); with `PRAENORA_WITH_PYTHON_ENVIRONMENT`
also the provider `python`, with the Python core, its environment file and `praenora.sdk`
(`lib/praenora/providers/python`), the Python environment the build used, unchanged
(`lib/praenora/python-environment`, about a gigabyte), and a copy of its license files
(`share/praenora/licenses/python-environment`); it can be moved. The example modules
(`example-predictor-python` and `circle-biogears-python` with the Python environment), the example
workflow (`share/praenora/examples/workflows/estimate-predict`, `workflow-python.yaml` with the
Python environment) and a second copy of the license files (but the Python environment's) form the
install component `Examples`, installed only with `PRAENORA_INSTALL_EXAMPLES=ON` or
`--component Examples`; the installed tool runs the installed workflow without `--module-path`.
The installed `README.md` of the workflow is a copy that the configuration writes, whose links to
`../../../docs/` name `PRAENORA_DOCUMENTATION_URL` (cache variable; when empty, the default,
`https://github.com/INFLECT-Praenora/praenora-runtime/blob/v<version>/docs`, `<version>` being
`project(VERSION)` at each configuration), since an installation holds no `docs/`.
The fixture providers of the tests (`build/<preset>/test-providers`) are never installed. The
target `package` (`PACKAGE` with Visual Studio) archives the default install component, so never
the example modules, into
`build/<preset>/package/praenora-runtime-<version>-<os>-<arch>-<compiler>-<config>.tar.xz`
(`.zip` on Windows), `<config>` being the configuration packaged, `release` or `debug`, with a
`.sha256` file in the format of `sha256sum` beside it
([docs/developer-guide.md](docs/developer-guide.md#archiving-an-installation)); with the Python
environment it is about 190 MB. With the example modules, the target `package_examples` (every
generator) archives the component `Examples`, without `circle-biogears-python`, into
`build/<preset>/package-examples/praenora-examples-<version>-<os>-<arch>-<compiler>-<config>.tar.xz`
(`.zip`) with its `.sha256` file, below one directory named as the runtime's archive, so that the
two, unpacked into one directory, give one installation
([docs/developer-guide.md](docs/developer-guide.md#the-examples-archive)). A wheel build
(scikit-build-core) has only the Python package's install rules, and the wheel holds `LICENSE` in
its `.dist-info` (in `licenses/` there with
scikit-build-core 1.1.2; 0.10 not yet verified) and, since `wheel.packages` names
`python/praenora`, `praenora/sdk/` beside `praenora/runtime/` (verified on macOS arm64); it
holds no Python environment and no provider `python`.

Project presets: `linux-x64-{debug,release,asan,tsan}`, `macos-arm64-{debug,release,asan,tsan}` and
`windows-x64-{debug,release}`, each with configure, build and test presets. The CI presets
`ci-linux-x64-release`, `ci-macos-arm64-release`, `ci-windows-x64-release` and
`ci-windows-x64-debug` (configure, build and test; trees in `build/ci-<key>`) inherit the preset of
their key and build against the dependency bundle that the environment variable
`PRAENORA_RUNTIME_DEPS` names and the Python environment bundle that `PRAENORA_RUNTIME_PYENV` names
(`cmake/praenora_fetch_runtime_pyenv.cmake` prints that line, from the release that
`cmake/PraenoraRuntimePyenvPin.cmake` pins), with both providers, the Python environment
(`PRAENORA_WITH_PYTHON_ENVIRONMENT`, its CMake package in `PraenoraRuntimePyenv_DIR`), the Python
bindings and warnings as errors, and with yaml-cpp, spdlog, GoogleTest and cpp-httplib built from
their pinned commits (`CMAKE_DISABLE_FIND_PACKAGE_{yaml-cpp,spdlog,googletest,httplib}`) and
jsoncons required from the bundle (`CMAKE_REQUIRE_FIND_PACKAGE_jsoncons`); a
configuration stops when either variable names no bundle
([docs/developer-guide.md](docs/developer-guide.md#ci-presets)); CI has not yet run them with the
Python environment.
Their test presets set `PRAENORA_TESTS_REQUIRE_LISTENERS=1`, so a refused listener fails a test
there instead of skipping it. The build jobs of `.github/workflows/build.yml` run them, which
verified each on its runner, with yaml-cpp, spdlog, GoogleTest and cpp-httplib downloaded, the
control API and the OTLP export included (run 45165537866). Labels: `unit`,
`protocol`, `contract`, `negative`, `lifecycle`, `isolation`, `integration`, `cli`, `python`,
`server`, `install`, `perf`, `docs`, `ci`, `tools`. Every test runs with `OTEL_SDK_DISABLED=true` (the test
presets, `praenora_add_gtest()`, the CLI, install and perf tests and `python.unittest` set it), so
none exports telemetry to a collector that the caller's environment names; the tests of the OTLP
export set the variables they read themselves. The
`isolation` label holds the white-box tests of process isolation, `ChildProcess.*` and
`Isolation.*` (`praenora_isolation_tests`), which start module hosts
(`praenora-module-host`, from `build/<preset>/libexec/praenora/`) with the fixture modules, some of
which crash on purpose, and the fixture providers, which those module hosts load; runs with steps
in module hosts are tested through the public API in the `integration` label (`IsolationRun.*`,
`EveryCall/IsolationRunCrash.*`, `Fixtures/IsolationRunProviders.*`, `IsolationValidation.*`,
`IsolationExample.*`), the validation of such steps in `negative` (`IsolationValidation.*`), and
the tool's `--isolation` in `cli` (`cli.run.isolation_*`). The tests of the restricted sandbox
profile (in `isolation` and `integration`) need a process outside any sandbox, since macOS applies
no second one: in a sandbox (an agent's or a CI service's own) they skip, saying "nested sandbox:
this process runs in a sandbox already, ...", which the `SKIP_REGULAR_EXPRESSION` of those two
executables names (`praenora_add_gtest(... SANDBOX_SKIP)`), so CTest shows them as skipped; run
`ctest --preset dev -L 'isolation|integration'` from an unsandboxed shell to run them
([docs/testing.md](docs/testing.md#module-hosts)).
The timing profile's tests: `TimingWriter.*`, `TimingReport.*` and `ServiceTiming.*` (label
`unit`, in `praenora_unit_tests`: the profile's writer, a module host's timing report, and the
forwarding tables against fake provider tables), beside the timing cases of `Metrics.*`,
`MetricsJson.*`, `StatusJson.*`, `OtlpJson.*`, `Prometheus.*`, `Channel.*`, `Config.*` and
`RunRecord.*`; `RunTimings.*` and `TimingFile.*` (label `integration`, in
`praenora_integration_tests`: the parts measured in runs, in module hosts too, and the profile's
events, nesting, tracks and failures); `Isolation.MalformedTimingFrameIsDropped`,
`Isolation.TimingFrameMissingIsTolerated` and the other timing cases of `Isolation.*` (label
`isolation`); `cli.run.trace_timings` and `cli.run.help_lists_trace_timings`; the Python
`WorkflowTimingsTest` in `python.unittest`; `perf.timings`; and, with the Python environment,
`PythonModuleRun.ServiceTimeIsCounted`.
The `contract` label also holds the tests of provider libraries as files,
`providers.<provider>.exports` (the library exports only the provider entry point) and
`providers.<provider>.processes` (two fresh processes print the same bytes), for `test-simulation`
and, when it is built, `roadrunner`, with `praenora_simulation_print`, for `test-conversion`
and, when it is built, `antimony`, with `praenora_conversion_print`, and, with the Python
environment, for `python` and `test-python-echo`, with `praenora_python_print` (its provider mode,
`--provider test.echo@0`, for the latter), and `providers.python-core.exports` (the Python core
exports only its entry point). It also holds
`providers.run_twice.shows_first_difference`, which checks how the driver of the `processes` tests
shows two outputs that differ, and a run that fails; and, when the roadrunner provider is built,
`RoadrunnerEngine.*` (`praenora_roadrunner_engine_tests`, the provider's engine code compiled into a
test of its own: models loaded from saved states). The `cli` label
holds the CLI driver tests, named `cli.<command>.<case>`; `cli.driver.passes_empty_arguments`, which
checks that each argument of a command reaches its program, an empty one included, and
`cli.driver.shows_failing_command`, which checks how that driver shows a failing command; and the
`CliTable.*` and `Frontend.*` unit tests of the tool's helpers and of what it shares with the Python
extension (`ctest --preset dev -L cli`). Among the driver tests, the `cli.serve.*` tests, the
`cli.status.*` tests of `--server`, `cli.run.listen_host_name_refused`,
`cli.run.server_flags_need_listen`, `cli.run.help_lists_listen`, `cli.usage.tool_help_lists_serve`
and `cli.usage.tool_help_lists_status_server` check the control API's command lines: their usage,
and those refused before anything listens. The `python` label
holds `python.unittest`, which runs the unittest suite of `tests/python` against the package in
`build/<preset>/python` (its `PythonEnvironmentTest` skips without the Python environment), and
`python.sdk_bindings_interpreter`, which runs the unittest tests of `praenora.sdk`
(`tests/python_sdk`) with the same interpreter, isolated and with the standard library only
(`-I -S -B`); with the Python environment, `python.sdk` (the same tests, run by the environment's
interpreter so) and, with the examples too, `python.example_predictor` (the example Python
module's class with `praenora.sdk.testing`, run by the environment's interpreter, isolated); with
`PRAENORA_SANITIZERS` set `python.unittest` is registered but disabled, because an instrumented
extension does not load into an interpreter that is not instrumented, and
`python.sdk_bindings_interpreter` is not registered. So a label-only run of a sanitizer tree
without the Python environment (`ctest --preset dev-asan -L python`, or `dev-tsan`) runs no test
and exits 8, since the presets set `noTestsAction: error`; a full run of those trees is
unaffected, and so is `python.sdk` in `dev-python-asan` and `dev-python-tsan`.
The `server` label holds the listener tests, which open local listeners under the rules of
[docs/testing.md](docs/testing.md#listeners) (only `127.0.0.1`, `::1` or a Unix socket under the
temporary directory, always port 0, no host name resolved, connections only to their own
listeners): `praenora_otlp_listener_tests` (`OtlpHttp.*`, `OtlpExport.*`, `TelemetryRun.*`: the
OTLP export against a fake collector of the test's own) and `praenora_server_listener_tests`
(`ListenerTest.*`, `ControlClient.*`, `UnixSocketPath.*` and `ToolListen.*`: the control API's
listener and client, and, on POSIX, the tool as a server with `run --listen`, `serve` and
`status --server`). Registered with `praenora_add_gtest(... LISTENER_SKIP)`, they skip where a
listener is refused, as in a sandbox, saying "local listener refused: <reason>", which the
`SKIP_REGULAR_EXPRESSION` of those executables names; with `PRAENORA_TESTS_REQUIRE_LISTENERS=1`,
which every `ci-*` test preset sets, the refusal fails them instead, in other words than the
skip's, and so it fails the Python test of the export, `TelemetryTest.test_export_to_fake_collector`
in `python.unittest`. Run `ctest --preset dev -L 'server|python'` from an unsandboxed shell to run
them ([docs/testing.md](docs/testing.md#listeners)). The control API's tests without sockets are
`praenora_server_tests` (label `unit`: `ControlApi.*`, `HttpStatus.*`, `RunRegistry.*`,
`SingleRun.*`, `ConfigurationRoot.*`, `OutputRoot.*`, `ListenAddress.*`, `TokenFile.*`,
`Credentials.*`, `Scopes.*`, `HostCheck.*`, `Prometheus.*`, `ServerClock.*`) and
`praenora_openapi_tests` (label `protocol`: `OpenApi.*`, which compares the committed
`spec/openapi/praenora-control-api.openapi.json` with the generated document); the OTLP export's
are the `Otlp*` suites of `praenora_unit_tests` (`OtlpSettings`, `OtlpEndpoint`, `OtlpResource`,
`OtlpJson`, `OtlpExporter`, `OtlpHttp`, `OtlpRuntime`: the settings, the encoders, and the
exporter and runs over a fake transport).
The `install` label holds `install.consumer`: its driver, `tests/install/run_install_test.cmake`,
installs the build into `build/<preset>/tests/install/work`, builds the consumer projects next to it
and lists every step it checks, among them the installed module host, the license files (this
project's `LICENSE`, those of the dependencies built in the tree and the files of the directories
that `PRAENORA_THIRD_PARTY_LICENSE_DIRS` names), the installed tool's usage of `serve` and of
`status --server` and `serve` refusing a missing `--config-root` (listening is tested in the build
tree, label `server`), and a step that the installed tool runs in the
module host, before and after the installation is moved; with the roadrunner or the antimony
provider it also checks each installed provider, which the installed tool lists as usable before
and after the installation is moved. In every tree it builds a Python module against the
installation with the installed `praenora_add_python_module()` (`consumer-python-module`), without
Python; with the Python environment it checks the installed environment against the bundle file by
file, the provider `python`'s directory, its relative environment file and run paths (in a
sanitizer build on macOS also the compiler's sanitizer runtime directory), Python steps that the
installed tool runs in its process and in module hosts, before and after the installation is moved
to a directory whose name holds a space and a character that is not ASCII, the example with its
Python predictor, and a spawn pool whose children run the moved installation's interpreter. With
the example modules, the installed tool runs the installed example workflow
(`share/praenora/examples/workflows/estimate-predict/workflow.yaml`, and `workflow-python.yaml`
with the Python environment) without `--module-path`, before and after the installation is moved.
A passing install test removes what is large (with the environment, about a gigabyte each), and a
failing one keeps everything. It also holds `install.package`, whose driver,
`tests/install/check_package.cmake`, makes the archive of the target `package` with `cpack -C`
and checks its name, its `.sha256` file and its files against an installation, byte for byte,
and that there is no source package; and, with the example modules, `install.examples_package`,
whose driver, `tests/install/check_examples_package.cmake`, makes the examples archive with
`cpack -C` and checks its name, its `.sha256` file, its one top-level directory (the runtime
archive's name), its files against an installation of the component `Examples` without
`circle-biogears-python`, byte for byte, and its license files and every other file it shares
with a default installation against that one, then builds the target `package_examples` as CI does
(`cmake --build <build> --target package_examples`, `--config` with a multi-configuration
generator) and checks that the archive it writes holds the same files. Both drivers check the
installed `README.md` of the example workflow, whose links to `../../../docs/` name
`PRAENORA_DOCUMENTATION_URL` (the release tag's `docs/` on GitHub when empty), against the source
README and the source tree's `docs/` (`tests/install/example_readme.cmake`), without fetching
anything. Builds without install rules
(`PRAENORA_INSTALL=OFF`) have none of them. The `perf` label holds `perf.validation_strict` and
`perf.validation_off`, which run `praenora_perf` for 2000 ticks and print its JSON report,
`perf.timings`, the same with validation and the timing profile written (`--trace-timings`), and,
except on Windows,
`perf.process_isolation`, the same with validation and every step in a module host; they fail only
when the probe fails or prints no report, never on timings. Both labels also pass in the sanitizer
trees, whose flags reach the consumer builds. The `docs` label holds `docs.consistency`, the CMake
script `tests/docs/check_docs.cmake`: every `ErrorCode` name is in `docs/specs/error-taxonomy.md`,
every `spec/schemas/*.json` name in `docs/specs/protocol.md`, every ADR in `docs/adr/README.md`,
every relative Markdown link of `README.md`, `AGENTS.md`, `docs/` and the example workflow's
`README.md` resolves, and the open-questions register has its 33 rows. The `ci` label holds
`ci.fetch_runtime_deps`, the CMake script `tests/ci/check_fetch_runtime_deps.cmake`: it runs
`cmake/praenora_fetch_runtime_deps.cmake` on fake bundle archives (`.tar.xz` and `.zip`) from
`file://` URLs, with pin files of its own, and
checks the line it prints and appends to `GITHUB_ENV`'s file, what a second run reuses, that the
leftovers of a stopped run are removed, the retried download, and its errors, and that it accepts
each platform of `cmake/PraenoraRuntimeDepsPin.cmake`; it uses no network. `ci.fetch_runtime_pyenv`
(`tests/ci/check_fetch_runtime_pyenv.cmake`) checks the same of
`cmake/praenora_fetch_runtime_pyenv.cmake`, which shares its implementation,
`cmake/praenora_fetch_bundle.cmake`, with the first, and that it reads only its own pin file's
variables and manifest, against each platform of `cmake/PraenoraRuntimePyenvPin.cmake`. It also
holds `ci.workflow_consistency`, the CMake script `tests/ci/check_workflow_consistency.cmake`, which
reads `.github/workflows/build.yml` as text, in the format its header comment states: its matrix
keys are the platforms of `PRAENORA_RUNTIME_DEPS_PLATFORMS` and of
`PRAENORA_RUNTIME_PYENV_PLATFORMS`, each once and each with configure, build and test presets
`ci-<key>` in `CMakePresets.json`; each key's runner is the label of its operating system
(`ubuntu-24.04`, `macos-26`, `windows-2022`) and each `runs-on` one of these or the matrix's
runner, never a `-latest` label; and each `uses:` names a commit of 40 hexadecimal digits followed
by `# v<version>`. The `tools` label holds `tools.unittest`, the `unittest` suite of `tests/tools`
(standard library only) for the developer scripts in `tools/`: it runs
`tools/migrate_schemas_to_2020_12.py --check`, which fails when a committed runtime-owned schema
(`spec/schemas`, the data schemas in `spec/catalog/messages`) is not what the script writes, so a
draft-07 spelling or a hand edit there fails, and it checks each rewrite rule and each refusal of
the script on small schemas. It is registered only when the configure step finds a Python 3.10
interpreter (`Python3_EXECUTABLE` names one), and says so when it does not
([docs/testing.md](docs/testing.md#labels)).
The Python environment's tests ([docs/testing.md](docs/testing.md#the-python-environment)): every
tree has those that need no Python, `PythonAbi.*` and `PythonModuleAdapter.*` (in
`praenora_unit_tests`), `python.digest_cmake`, `python.module_template_check` and
`python.provider_cmake` (label `unit`, CMake scripts in `tests/cmake/`: the directory digest,
`praenora_add_python_module()`'s refusals, `praenora_add_python_provider()`'s engine object and
refusals), `Frontend.PythonEnvironment*` (label `cli`: the variables that the tool and the module
host set), `ci.fetch_runtime_pyenv` and, with the Python bindings,
`python.sdk_bindings_interpreter`; without the option also
`PythonModuleValidation.WithoutTheProviderPythonIsServiceUnavailable` (label `integration`) and
`cli.providers.list_empty`. The tests that embed Python are registered only with
`PRAENORA_WITH_PYTHON_ENVIRONMENT`, their executables with `praenora_add_gtest(... EMBEDS_PYTHON)`
(on Windows, the tool's application manifest, which allows long paths):
`praenora_python_core_tests` (label `unit`: `PythonCore.*`, the core through its C interface, and
`PythonDigest.*`, its digest against the CMake function's), `praenora_python_provider_tests`
(label `contract`, white-box: `PythonProvider.*`, `PythonEchoProvider.ServesEcho` and
`PythonEchoProvider.EngineHasEnvironment`), `praenora_python_module_check_tests` (label
`contract`: `ModuleCheck.Python*`, the contract checks of Python modules),
`praenora_python_negative_tests` (label `negative`: `PythonEnvironmentFile.*` and
`PythonProviderStart.*`, starts from edited copies of the provider's directory, with the helpers
`praenora_python_start_probe` and `praenora_fake_python_core`) and `praenora_python_module_tests`
(label `integration`, `SANDBOX_SKIP`: `PythonModuleRun.*`, `PythonModuleIsolation.*`,
`PythonChildProcesses.*`, the other `PythonEchoProvider.*`, with the examples
`PythonExample.RunsLikeTheCppPredictor`, and with the roadrunner provider
`PythonRoadrunner.CoexistInOneProcess`); and `cli.providers.list_python`, the `providers.python.*`,
`providers.python-core.exports` and `providers.test-python-echo.*` tests, `python.sdk` and
`python.example_predictor`. `praenora_python_module_tests` also needs the tool
(`PRAENORA_BUILD_CLI`), which some of its tests run.
Build options are in `cmake/PraenoraOptions.cmake`, among them `PRAENORA_WITH_ROADRUNNER` (OFF),
which builds the roadrunner provider; with it, the cache variable `LLVM_INSTALL_PREFIX`
(`cmake/PraenoraRoadrunner.cmake`) names the LLVM that libRoadRunner was built with;
`PRAENORA_WITH_ANTIMONY` (OFF), which builds the antimony provider
(`cmake/PraenoraAntimony.cmake`); `PRAENORA_WITH_PYTHON_ENVIRONMENT` (OFF), which builds what runs
Python (the Python core, the provider `python`, the example Python module and the tests that embed
Python) against a Python environment bundle (`cmake/PraenoraPythonEnvironment.cmake`) and installs
the environment; `PRAENORA_THIRD_PARTY_LICENSE_DIRS` (empty), absolute paths
of directories whose contents every installation holds in `share/praenora/licenses/`, such as a
dependency bundle's `licenses/` (`cmake/PraenoraInstall.cmake`,
[docs/developer-guide.md](docs/developer-guide.md#license-files)); `PRAENORA_ASYNCAPI_SCHEMA`
(empty), the absolute path of a local copy of the official AsyncAPI 3.0.0 JSON Schema, never
downloaded, against which three `GraphExport.*` tests of the `protocol` label then check
`spec/asyncapi/`; and `PRAENORA_ASYNCAPI_PARSER` (empty), the absolute path of a directory into
which the official AsyncAPI parser (`@asyncapi/parser` 3.6.6, from npm) is installed, never
downloaded, with which Node.js then runs two `asyncapi.parser.*` tests of the `protocol` label on
`spec/asyncapi/`; [docs/testing.md](docs/testing.md) has the details.

## Repository map

```
CMakeLists.txt CMakePresets.json CMakeUserPresets.json.example AGENTS.md README.md
LICENSE                       the MIT license of this repository's files (ADR-0040)
.github/workflows/build.yml   the GitHub Actions workflow Build: a build job per platform key
                              against the pinned dependency bundle and Python environment
                              bundle, and the draft release (docs/releasing.md, ADR-0041,
                              ADR-0045)
pyproject.toml                Python distribution praenora-runtime (scikit-build-core):
                              praenora.runtime and praenora.sdk
cmake/                        options, versions, compiler checks, warnings, sanitizers,
                              dependencies, praenora_add_module(), praenora_embed_resources(),
                              install rules and package configuration (PraenoraInstall.cmake,
                              PraenoraConfig.cmake.in); the targets package and
                              package_examples, archives of an installation and of its
                              component Examples (PraenoraPackage.cmake); praenora_add_provider()
                              (PraenoraProvider.cmake, not installed); the roadrunner and
                              antimony providers' dependencies (PraenoraRoadrunner.cmake,
                              PraenoraAntimony.cmake and its probe praenora_antimony_probe.cpp,
                              and what both share, PraenoraEngineDependencies.cmake); the Python
                              environment (PraenoraPythonEnvironment.cmake), the directory digest
                              of Python sources (PraenoraPythonDigest.cmake, installed),
                              praenora_add_python_module() (PraenoraPythonModule.cmake,
                              installed) and praenora_add_python_provider()
                              (PraenoraPythonProvider.cmake, not installed); the pins
                              of the dependency bundles (PraenoraRuntimeDepsPin.cmake) and of the
                              Python environment bundles (PraenoraRuntimePyenvPin.cmake) and the
                              scripts that fetch one (praenora_fetch_runtime_deps.cmake,
                              praenora_fetch_runtime_pyenv.cmake, and what both share,
                              praenora_fetch_bundle.cmake), which the build does not include
include/praenora/runtime/     public C++ API (runtime.hpp, workflow.hpp, version.hpp, error.hpp,
                              status.hpp, options.hpp; export.h is generated)
include/praenora/sdk/         SDK: abi.h, status.h, simulation.h (the simulation service),
                              model_conversion.h (the model conversion service), python.h (the
                              Python service), module.hpp, python_module.hpp (the native side of
                              Python modules), testing.hpp (version.h generated)
src/runtime/                  runtime internals, one directory per component (api/, catalog/,
                              compat/, config/, core/, discovery/, document/, engine/, graph/,
                              instance/ (module instances; service_timing: the forwarding
                              tables that time the public services' calls), io/ (the files of a
                              run; timing_writer: the timing profile's writer; the input
                              sources, and target_descriptor: the ode-uq-spec target descriptor
                              of an observation-csv input), isolation/
                              (process isolation: the channel to a module host, the runtime's
                              side of one, child processes, the module host's own server, a
                              call's timing report, the store of shared compiled models, and
                              the sandbox profiles), loader/, observability/ (logs, metrics,
                              status, the status file, and otlp/: the OTLP export's settings,
                              encoders, HTTP client, exporter and log sink),
                              platform/{posix,windows}/, provider/ (provider manifests, index and
                              loader; the internal provider interface provider_abi.h))
src/module_host/              praenora-module-host, the module host (main.cpp; POSIX only, linked
                              with the runtime's objects), installed in libexec/praenora/
src/providers/                service providers built with the runtime: roadrunner/
                              (libRoadRunner; only with PRAENORA_WITH_ROADRUNNER=ON), antimony/
                              (libAntimony; only with PRAENORA_WITH_ANTIMONY=ON), python/ (only
                              with PRAENORA_WITH_PYTHON_ENVIRONMENT=ON: core/, the Python core,
                              the one library that embeds CPython, with its internal interface
                              python_core.h; common/, the static support library of the
                              providers that run Python: the loader of the core and the service
                              glue, and environment_files.hpp, the header-only readers of the
                              environment's files that the core, the loader and
                              src/frontend/python_environment.hpp share; provider/, the
                              provider python), common/ (what
                              providers share: cancellable_lock.hpp, header-only, never installed)
src/sdk/                      Praenora::ModuleSDK target
src/frontend/                 what the CLI, the Python extension and the control API's server
                              share: frontend.hpp (praenora::frontend; header-only, internal,
                              never installed); python_environment.hpp, the variables that the
                              tool and the module host set from the provider python's
                              environment file
src/server/                   the control API, a third front end (praenora_server, static,
                              internal, linked by the tool only; praenora::server): addresses,
                              tokens and scopes, the routes (ControlApi) over the runs of both
                              modes (RunRegistry, SingleRun), the Prometheus text, the OpenAPI
                              document, and the listener and the client, the only two sources
                              that include httplib.h
src/cli/                      praenora command-line tool: main.cpp, args, output, signals,
                              serving (the listener's flags and the server of run --listen and
                              serve), commands/ (one file per command)
src/python/                   Python extension: SWIG interface praenora_runtime.i and the facade
                              (facade.hpp, facade.cpp) it wraps
python/praenora/runtime/      pure-Python package praenora.runtime (praenora: namespace package)
python/praenora/sdk/          pure-Python package praenora.sdk: Module and what modules use
                              (__init__.py), the adapter (_adapter.py), the Python core's hooks
                              (_runtime.py), the main module of child processes (_child_main.py)
                              and the test kit (testing.py)
spec/                         schemas/, catalog/, asyncapi/ (generated AsyncAPI documents,
                              committed; refreshed with PRAENORA_UPDATE_GOLDEN=1), openapi/ (the
                              control API's generated OpenAPI document, committed; refreshed the
                              same way), ode-uq/ (schemas of the ode-uq-spec that the runtime
                              reads, kept as published and embedded under ode-uq/: the target
                              descriptor's, target.0.0.schema.json; that project's LICENSE; and
                              README.md, which names their source, commit, sha256 and license
                              and says how to update them)
examples/                     modules/estimator/, modules/predictor/ (the example modules),
                              modules/predictor-python/ (the predictor as a Python module, with
                              PRAENORA_WITH_PYTHON_ENVIRONMENT) and workflows/estimate-predict/
                              (configuration, its variant workflow-python.yaml, data, README)
tests/                        unit/, protocol/, negative/ (with, for the Python environment,
                              the helpers praenora_python_start_probe and
                              praenora_fake_python_core), contract/, lifecycle/, isolation/
                              (process isolation, white-box, with the helper programs
                              praenora_isolation_parent_probe, praenora_fake_module_host,
                              praenora_isolation_short_host_probe and
                              praenora_isolation_restricted_probe),
                              integration/, server/ (the control API: the tests without
                              sockets, and the listener tests of its listener, its client and the
                              tool as a server, with listener_fixtures.hpp), telemetry/ (the OTLP
                              export's listener tests, against a fake collector),
                              cli/ (CLI tests and their driver run_cli.cmake), python/ (unittest
                              suite of praenora.runtime), python_sdk/ (python.sdk, the unittest
                              tests of praenora.sdk), cmake/ (the script tests of the Python
                              sources' CMake functions, with the tiny project
                              python-module-template/), install/ (install tests: the driver
                              run_install_test.cmake and the projects consumer-module/,
                              consumer-python-module/ and consumer-app/; the archives' drivers
                              check_package.cmake and check_examples_package.cmake; what both
                              check of the installed README, example_readme.cmake), perf/
                              (performance probe praenora_perf and its driver run_perf.cmake),
                              providers/ (tests of provider libraries:
                              check_exports.cmake, run_twice.cmake, check_run_twice.cmake (its
                              check), praenora_simulation_print, praenora_conversion_print and
                              praenora_python_print),
                              docs/ (documentation test check_docs.cmake), tools/ (unittest suite
                              of the scripts in tools/), ci/ (tests of the
                              bundle fetch scripts, check_fetch_runtime_deps.cmake and
                              check_fetch_runtime_pyenv.cmake, and of the workflow,
                              check_workflow_consistency.cmake), support/ (test
                              helpers, among them listener_support.hpp, the listener tests'
                              skip, ClosedPort, SilentListener and FakeCollector; text_sink.hpp,
                              a sink of the provider and Python core test programs; and
                              run_command.cmake, which the CMake drivers share);
                              fixtures/: modules/ (fixture modules; python/, the Python fixture
                              modules, praenora_add_python_fixture_module(), and fx-python-call,
                              a C++ module that calls the Python service), providers/ (fixture
                              providers, praenora_add_fixture_provider(); test-simulation and
                              test-conversion offer the public services, test-store drives the
                              shared compiled models, test-python-echo implements test.echo@0 in
                              Python), python-core/ (the Python core's fixture classes),
                              python-digest/ (the directory digest's fixture), models/ (sbml/ and
                              test-decay/ models of the simulation service, test-decay-text/
                              sources of the model conversion service, antimony/ Antimony models
                              and the antimony provider's expected outputs), documents/,
                              catalog/, catalog-2020/, catalog-bad/, catalog-shared-id/,
                              manifests/ (bad module and provider manifests, search-path
                              layouts), configs/ (good, bad,
                              CLI and python/ configurations), data/ (target data), golden/
                              (golden outputs)
tools/                        developer scripts (generate_example_data.py,
                              migrate_schemas_to_2020_12.py)
docs/                         index.md, the guides (architecture, user-guide, configuration,
                              developer-guide, module-developer-guide, testing, python,
                              platforms, releasing), specs/ (normative specifications),
                              feasibility/ (feasibility documents), adr/ (decision records),
                              open-questions.md
```

## Architecture in six bullets

- The runtime compiles once into the OBJECT library `praenora_runtime_objects`, linked into the
  shared `praenora_runtime` (only the public API is exported) and into white-box test executables.
  Its front ends, the CLI, the Python extension and the control API's server (`praenora_server`,
  a static library that only the CLI links), use only the public API and share their documents,
  failures and names through the header-only internal `praenora_frontend`.
- Modules are independently built `MODULE` libraries, found through `*.pmm.json` manifests on
  module search paths, loaded with `dlopen`/`LoadLibraryExW` and called only through the ABI v0
  function table returned by `praenora_module_get_api`.
- Each module instance has its own worker thread and calls into it are serialized; calls into a
  library that allows no concurrent calls (`features.concurrency: "module"`) take turns across the
  whole process, at one gate per loaded library. The host enforces timeouts; cancellation is
  cooperative. A step may run its instance in a module host instead (`praenora-module-host`, linked
  with the runtime's objects, started with `posix_spawn()` and reached over a private channel),
  which loads the step's providers too: its crash fails only that step, and a call that outlives
  its deadline and grace is ended by killing it.
- Heavy engines come from service providers: separately built `MODULE` libraries, found through
  `*.provider.json` manifests on provider search paths and loaded on demand, when a run,
  `validate --load` or the contract checks need one of their services; each is started once and
  kept loaded, so a process holds one engine per provider. Modules declare the services they
  require or can use in their manifests (PMM 0.2), reach them only through the host API's
  `get_service` and never link an engine; each service a run uses enters its fingerprint. The
  repository builds three, each only with its build option: `roadrunner` (the simulation service,
  libRoadRunner), `antimony` (the model conversion service, libAntimony) and `python` (the Python
  service, the pinned Python environment). The providers that run Python load one shared Python
  core, the only code that links libpython, so a process holds one interpreter; a Python module is
  a `praenora.sdk.Module` class and a generated module library that calls it through that service.
- A YAML workflow configuration pins a versioned workflow definition from the protocol catalog and
  binds its steps to modules; connections come from the definition, never from the YAML. Every
  document is validated against an embedded JSON Schema (2020-12 for every schema the runtime
  ships; a module's `parameters_schema` may be draft-07 or 2020-12) before anything runs.
- Execution is a sequence of synchronous ticks in deterministic order; feedback uses connections
  with `delay: 1`. Each run has a fingerprint and a run record; status, metrics and logs are
  available from C++, the CLI and Python, from another process over the control API, and to an
  OpenTelemetry collector through the runtime's OTLP export (one exporter thread per `Runtime`).

## Conventions

- **Language.** C++17 without extensions; C99 for the ABI headers. snake_case functions, variables
  and files; PascalCase types; internals in `praenora::detail` under `src/runtime/<component>/`;
  what the front ends share in `praenora::frontend` (`src/frontend/`), never copied into one.
  Format with `.clang-format`; `.clang-tidy` holds the static checks.
- **Errors.** Throw `praenora::Error` with an error-taxonomy code. Validation collects every
  diagnostic in a report instead of stopping at the first.
- **Public headers** use only the standard library and Praenora types (no nlohmann, spdlog,
  yaml-cpp or cpp-httplib types); third-party dependencies link PRIVATE; exports use
  `PRAENORA_RUNTIME_API`.
- **ABI.** Only C types cross the module boundary (fixed-width integers, `size_t`, pointers,
  length-delimited UTF-8); no C++ types, exceptions or allocator ownership. Minor ABI changes only
  append fields and function pointers.
- **Determinism.** No unordered-container iteration reaches an output; no wall-clock time in
  envelopes or reproducibility data; randomness only from seeds derived from the run seed.
  Canonical JSON is nlohmann `dump()` without indentation.
- **Text.** UTF-8 everywhere, LF line endings (`.gitattributes`, `.editorconfig`); paths travel as
  UTF-8 strings. Every `execute_process()` of the CMake code gives `ENCODING UTF-8`: without it,
  CMake on Windows decodes a program's output in the console's or the ANSI code page (CMP0176). A
  CMake script that must write a file with line feeds byte for byte does not use `file(WRITE)` or
  `file(APPEND)`, which write in text mode on Windows, a carriage return before each line feed
  (`tests/providers/check_run_twice.cmake` shows a way).
- **Tests.** Add GoogleTest executables with `praenora_add_gtest()` (`tests/CMakeLists.txt`) and
  fixture modules with `praenora_add_fixture_module()` (`tests/fixtures/modules/CMakeLists.txt`),
  Python fixture modules with `praenora_add_python_fixture_module()`
  (`tests/fixtures/modules/python/CMakeLists.txt`). A test that runs Python in its process is
  registered only with `PRAENORA_WITH_PYTHON_ENVIRONMENT`, its executable with
  `praenora_add_gtest(... EMBEDS_PYTHON)`.
  Tests are named `Suite.Case` in PascalCase, where the suite names the component (for example
  `Loader.LoadsModuleFromUnicodePath`); the case may end in a `_WhenCondition` suffix. Python
  tests are stdlib `unittest` modules `tests/python/test_*.py` (classes `<Topic>Test`, methods
  `test_<what>`), which `python.unittest` discovers; what they share (CTest's environment, fixture
  paths) is in `tests/python/support.py`. A test that opens a listener follows the rules of
  [docs/testing.md](docs/testing.md#listeners), has the label `server` and is registered with
  `praenora_add_gtest(... LISTENER_SKIP)` (a Python test, in `python.unittest`, calls
  `support.listener_refused()` instead). Write temporary files only under the system
  temporary directory or the build tree. Keep the build warning-free
  (`PRAENORA_WARNINGS_AS_ERRORS=ON` enforces it).
- **Licenses.** This repository's files are under the MIT license (`LICENSE`, copyright The
  Praenora developers, [ADR-0040](docs/adr/ADR-0040-mit-license.md); `pyproject.toml` says so for
  the wheel). A third-party dependency linked statically, or compiled in from its headers
  (cpp-httplib), brings its license files into the
  installation (`share/praenora/licenses/`): one built in the tree through the rules of
  `cmake/PraenoraInstall.cmake`, one found installed through `PRAENORA_THIRD_PARTY_LICENSE_DIRS`.
  The Python environment, installed unchanged, brings its own license files, which the
  installation copies to `share/praenora/licenses/python-environment/`. The schemas in
  `spec/ode-uq/` are copies of files of ode-uq-spec, under that project's MIT license (copyright
  ODE-UQ Specification contributors), not this repository's: its `LICENSE` is kept beside them
  (`spec/ode-uq/LICENSE`, with the attribution in `spec/ode-uq/README.md`) and installed as
  `share/praenora/licenses/ode-uq-spec/LICENSE`, since the schemas are embedded in the runtime.
- **Agent standards.** Use `AGENTS.md` (this file) and the `agentskills.io` standard for agent skills.
  Use local symlinks as necessary for support in non-supporting agent tools.

## Change rules

- Schema, catalog and documentation changes travel together.
- **Versions are not bumped for now.** Nothing outside this repository uses the runtime, the SDK,
  the ABI, the document formats or the catalog yet, so compatibility with earlier versions is not a
  concern. Every version stays as it is: the runtime package (but for a release, below), the SDK,
  PMP, the module ABI, the provider interface, the simulation service, the model conversion
  service, the Python service, each document format, each catalog entry and the modules of this
  repository. Make each change within the current version: edit the schema file, header, catalog
  entry, documentation, tests and fixtures it affects. Never raise a version number, and never add
  a schema file or a catalog entry file for a new version. This holds until the maintainers
  decide to bump versions again; until then, the bump rules of
  [docs/specs/compatibility-policy.md](docs/specs/compatibility-policy.md#changing-a-version) and
  the specifications' rules that a change is a new version describe what will apply then, not what
  to do now. One exemption, decided by the maintainer on 2026-11-21: the runtime package's version,
  `project(VERSION)` in `CMakeLists.txt`, is raised when a release is made, by the maintainers'
  decision, following [docs/releasing.md](docs/releasing.md#release-procedure); every other version
  stays. The first release, v0.2.0, was made at the current version without a raise; every later
  release raises it.
- **Dependency bundle pin.** `cmake/PraenoraRuntimeDepsPin.cmake` is changed only after the
  maintainer confirms the change, with every archive name and SHA-256 of the release it names, and
  together with the runner labels of `.github/workflows/build.yml` and
  `tests/ci/check_workflow_consistency.cmake` when that release of praenora-runtime-deps moved its
  jobs to other runner images, following
  [docs/releasing.md](docs/releasing.md#raising-the-deps-pin).
- **Python environment pin.** `cmake/PraenoraRuntimePyenvPin.cmake` is changed only after the
  maintainer confirms the change, with every archive name and SHA-256 of the release of
  praenora-runtime-pyenv it names, as the dependency bundle pin is, following
  [docs/releasing.md](docs/releasing.md#raising-the-python-environment-pin); its platforms stay
  those of the dependency bundle pin and the workflow's matrix, which `ci.workflow_consistency`
  checks.
- An ABI, protocol or document-format change adds an ADR in `docs/adr/`. Once versions are bumped
  again, it also bumps its version (ABI: `include/praenora/sdk/abi.h`; SDK, PMP and document
  formats: `cmake/PraenoraVersions.cmake`; runtime package: `project(VERSION)` in
  `CMakeLists.txt`).
- Resolving an open question needs an Accepted decision, which only the maintainer makes: the
  linked ADR accepted, in full or in part, or an Accepted ADR that is new or supersedes the linked
  one. Its row in `docs/open-questions.md` is then updated as the register's header says; an answer
  that only a Proposed ADR records leaves the row open. Calls made while building go into the
  relevant ADR as "Builder notes" (Proposed): a call and its reasons, never a log of CI runs,
  their failures or the fixes they needed (those go in commit messages), nor what a run verified
  (that goes in [docs/releasing.md](docs/releasing.md#what-the-runs-verified) and
  [docs/platforms.md](docs/platforms.md#verification-status)); a note that a later fact makes
  stale is rewritten, not followed by another ([docs/adr/README.md](docs/adr/README.md#process)).
- Golden files, the committed AsyncAPI documents in `spec/asyncapi/` and the committed OpenAPI
  document in `spec/openapi/` are refreshed only with `PRAENORA_UPDATE_GOLDEN=1`, never
  implicitly; regenerate the AsyncAPI documents whenever a workflow definition, a message type or
  the envelope schema changes, and, with a local copy of the official AsyncAPI 3.0.0 schema at
  hand, check them against it (`PRAENORA_ASYNCAPI_SCHEMA`), and with the official AsyncAPI parser
  installed, through it (`PRAENORA_ASYNCAPI_PARSER`); regenerate the OpenAPI document whenever a
  route of the control API, its schemas, or the status-snapshot, run-record or envelope schema
  changes ([docs/specs/control-api.md](docs/specs/control-api.md#the-openapi-document)).

## Prohibitions

- No vendored dependencies: they come from `find_package` or, opt-in, pinned FetchContent.
- No release, `v*` tag or release asset made by hand: a release is a draft of
  `.github/workflows/build.yml`, which an administrator publishes
  ([docs/releasing.md](docs/releasing.md#release-procedure)).
- No network access in tests or in a default build: a test connects only to listeners it opens
  itself, on a loopback address (127.0.0.1, ::1) or a Unix domain socket, and resolves no host
  names.
- `BUILD_SHARED_LIBS` is never read: the runtime is always SHARED, modules always MODULE.
- Never commit build trees, install trees or `CMakeUserPresets.json`.

## Docs map

- [README.md](README.md): overview and quick start.
- [docs/index.md](docs/index.md): map of all documentation.
- Guides: [architecture](docs/architecture.md), [user guide](docs/user-guide.md),
  [configuration](docs/configuration.md), [developer guide](docs/developer-guide.md),
  [module developer guide](docs/module-developer-guide.md), [testing](docs/testing.md),
  [Python](docs/python.md), [platforms](docs/platforms.md), and
  [releasing](docs/releasing.md) (the CI workflow, the dependency bundle pin, the Python
  environment pin and the release procedure).
- Normative specifications: `docs/specs/` (ABI, protocol, manifest, runtime services and
  providers, the simulation service, the model conversion service, the Python service, workflow
  definitions, compatibility, error taxonomy, threading and ownership, process isolation, time and
  timeouts, observability, the control API, reproducibility, the draft starting workflow), listed
  in [docs/index.md](docs/index.md); the four on services are
  [runtime-services.md](docs/specs/runtime-services.md),
  [simulation-service.md](docs/specs/simulation-service.md),
  [model-conversion-service.md](docs/specs/model-conversion-service.md) and
  [python-service.md](docs/specs/python-service.md) (the Python service, Python modules, the
  Python core and the providers that run Python, the environment file and the process's
  environment, with the decisions of
  [ADR-0044](docs/adr/ADR-0044-python-modules-and-providers-through-an-embedded-environment.md)
  and [ADR-0045](docs/adr/ADR-0045-python-environment-pinned-in-ci-and-installation.md));
  process isolation, module hosts and their configuration are in
  [process-isolation.md](docs/specs/process-isolation.md);
  the control and status API over HTTP, its security rules, modes, routes and OpenAPI document
  in [control-api.md](docs/specs/control-api.md), and the OTLP export in
  [observability.md](docs/specs/observability.md#otlp-export).
- Feasibility documents: [WebAssembly](docs/feasibility/webassembly.md) is a design, nothing of
  which is built; [libRoadRunner](docs/feasibility/libroadrunner.md) holds the upstream facts
  behind the built simulation service and its provider `roadrunner`, and the design of level C
  (future work); [libAntimony](docs/feasibility/libantimony.md) holds the upstream facts behind the
  built model conversion service and its provider `antimony`, and its future work.
- [docs/adr/README.md](docs/adr/README.md): architecture decision records and their process.
- [docs/open-questions.md](docs/open-questions.md): open-questions register.
