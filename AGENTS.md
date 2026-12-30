# AGENTS.md

Guide for coding agents and human contributors working in `praenora-runtime`. Read it before
changing anything. It holds the rules and the short version of everything else; the details are
in the documents it links, all of which [docs/index.md](docs/index.md) lists.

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

The MVP is complete ([README.md](README.md#status)). Built since, each specified in the document
linked:

- Service providers, loaded on demand, and module manifests 0.2 that declare the services a
  module requires ([runtime-services.md](docs/specs/runtime-services.md)); the simulation service
  `praenora.simulation@0` with the optional provider `roadrunner`
  ([simulation-service.md](docs/specs/simulation-service.md)) and the model conversion service
  `praenora.model-conversion@0` with the optional provider `antimony`
  ([model-conversion-service.md](docs/specs/model-conversion-service.md)).
- Process isolation in module hosts, POSIX only
  ([process-isolation.md](docs/specs/process-isolation.md)).
- CI and releases ([releasing.md](docs/releasing.md)).
- The control and status API over HTTP and the OTLP export, accepted
  ([control-api.md](docs/specs/control-api.md),
  [observability.md](docs/specs/observability.md#otlp-export)).
- The Python environment: Python modules and providers through an embedded, pinned environment,
  Proposed ([python-service.md](docs/specs/python-service.md)).
- The timing profile of a run, Proposed
  ([observability.md](docs/specs/observability.md#timing-profile)).
- Target descriptor intake, Proposed
  ([configuration.md](docs/configuration.md#target-descriptor)).
- The simulation core service `praenora.sim-core@0` and its provider `sim-core`, Proposed
  ([sim-core-service.md](docs/specs/sim-core-service.md)).
- The directories of a module: a base for the relative paths of its parameters and a work
  directory of its own for each step, Proposed
  ([protocol.md](docs/specs/protocol.md#create-document)).
- Python modules that call the runtime services `praenora.sim-core@0` and
  `praenora.model-conversion@0` through `praenora.sdk`, Proposed
  ([python-service.md](docs/specs/python-service.md#the-python-package-praenorasdk)).
- Models by `href` (a relative path or a `data:` URI), whose digest the receiver checks, with the
  SDK's helpers `read_href` in C++ and Python, and the input source `model-files`, whose files the
  runtime copies into the work root when a run starts, Proposed
  ([protocol.md](docs/specs/protocol.md#documents-and-schemas),
  [configuration.md](docs/configuration.md#model-files)).
- The array store service `praenora.array-store@0`, arrays read from Zarr v3 stores and published as
  new ones, with the optional provider `tensorstore`, for modules in C, C++ and Python, Proposed
  ([array-store-service.md](docs/specs/array-store-service.md)).

What is verified where: [docs/platforms.md](docs/platforms.md#verification-status) and
[docs/releasing.md](docs/releasing.md#what-the-runs-verified). What is still open:
[docs/open-questions.md](docs/open-questions.md).

## Setup and commands

Dependencies and how to install them on each platform:
[docs/developer-guide.md](docs/developer-guide.md#dependencies) and
[docs/platforms.md](docs/platforms.md). jsoncons must be exactly 1.10.0 and cpp-httplib 0.67.x.
A default build never uses the network; `-DPRAENORA_FETCH_DEPENDENCIES=ON` downloads the missing
ones at pinned commits. libRoadRunner, libAntimony, TensorStore, Eigen (which only tests use) and
the Python environment bundle are never downloaded by the build
([dependency bundles](docs/developer-guide.md#using-a-dependency-bundle),
[the Python environment](docs/developer-guide.md#the-python-environment)).

Copy `CMakeUserPresets.json.example` to `CMakeUserPresets.json` (git-ignored) and edit its hidden
`dev-local` preset; the presets for the optional providers and the Python environment are
described in [docs/developer-guide.md](docs/developer-guide.md#local-presets). Trees go to
`build/<preset>`, installs to `install/<preset>`. Build options are in
`cmake/PraenoraOptions.cmake`.

```bash
cmake --preset dev && cmake --build --preset dev && ctest --preset dev
ctest --preset dev -L unit                     # one label
ctest --preset dev -R '^Version\.'             # one suite (CTest names are Suite.Case)
ctest --preset dev -L docs -V                  # the documentation checked against the tree
PRAENORA_TESTS_REQUIRE_LISTENERS=1 ctest --preset dev -L 'server|python'  # outside any sandbox
ctest --preset dev -L 'isolation|integration'  # the restricted sandbox profile: outside any sandbox
cmake --install build/dev                      # into install/dev
./build/dev/bin/praenora version --json
```

More commands: [docs/developer-guide.md](docs/developer-guide.md#configure-build-and-test) and
[docs/testing.md](docs/testing.md#running-the-tests). The labels (`unit`, `protocol`, `contract`,
`negative`, `lifecycle`, `isolation`, `integration`, `cli`, `python`, `server`, `install`, `perf`,
`docs`, `ci`, `tools`) and what each covers are in [docs/testing.md](docs/testing.md#labels).
Tests that open listeners skip where a listener is refused, saying "local listener refused:", and
tests of the restricted sandbox profile skip inside a sandbox, saying "nested sandbox:"; run them
from an unsandboxed shell ([listeners](docs/testing.md#listeners),
[module hosts](docs/testing.md#module-hosts)). CI (`.github/workflows/build.yml`) builds and tests
the `ci-<key>` presets of each platform key ([docs/releasing.md](docs/releasing.md#the-workflow),
[CI presets](docs/developer-guide.md#ci-presets)).

## Repository map

```
.github/workflows/build.yml   the CI workflow and the draft releases (docs/releasing.md)
cmake/                        options, versions, dependencies, install rules, packages, the
                              CMake helpers (praenora_add_module() and the others) and the
                              bundle pins with their fetch scripts
include/praenora/runtime/     public C++ API
include/praenora/sdk/         SDK: the ABI and service headers, the C++ adapter, the test kit
src/runtime/                  runtime internals, one directory per component
src/module_host/              praenora-module-host (POSIX only)
src/providers/                service providers built with the runtime, and common/, what
                              they share
src/sdk/                      Praenora::ModuleSDK target
src/frontend/                 what the CLI, the Python extension and the server share
src/server/                   the control API (praenora_server, linked by the tool only)
src/cli/                      the praenora tool
src/python/                   the Python extension (SWIG) and its facade
python/praenora/              the pure-Python packages praenora.runtime and praenora.sdk
spec/                         schemas, catalog, generated AsyncAPI and OpenAPI documents, and
                              the ode-uq-spec schemas the runtime reads
examples/                     example modules and the example workflow
tests/                        tests by kind, their drivers, support/ and fixtures/
tools/                        developer scripts
docs/                         guides, specs/, feasibility/, adr/, open-questions.md
```

The components and the build structure: [docs/architecture.md](docs/architecture.md).

## Architecture

- The runtime compiles once into the OBJECT library `praenora_runtime_objects`, linked into the
  shared `praenora_runtime` (only the public API is exported) and into white-box test executables.
  Its front ends (the CLI, the Python extension, the control API's server) use only the public
  API and share what they have in common through `praenora_frontend`.
- Modules are `MODULE` libraries, found through `*.pmm.json` manifests and called only through the
  ABI v0 function table of `praenora_module_get_api`; each instance has its own worker thread, in
  the runtime's process or in a module host.
- Engines come from service providers (`*.provider.json`), loaded on demand, one per process;
  modules reach them only through the host API's `get_service`, and each service a run uses enters
  its fingerprint.
- A YAML workflow configuration pins a versioned workflow definition from the protocol catalog;
  every document is validated against an embedded JSON Schema before anything runs. Execution is a
  sequence of synchronous ticks in deterministic order.

Details: [docs/architecture.md](docs/architecture.md).

## Conventions

- **Language.** C++17 without extensions, but for the one library that includes TensorStore's
  headers (`src/providers/tensorstore/tensorstore_engine.cpp`, C++20 behind a C++17 header); C99
  for the ABI headers. snake_case functions, variables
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
- **Tests.** Add GoogleTest executables with `praenora_add_gtest()` (`tests/CMakeLists.txt`),
  fixture modules with `praenora_add_fixture_module()` and Python fixture modules with
  `praenora_add_python_fixture_module()`; a test that runs Python in its process is registered
  only with `PRAENORA_WITH_PYTHON_ENVIRONMENT`, its executable with `EMBEDS_PYTHON`. Tests are
  named `Suite.Case` in PascalCase, the suite naming the component; Python tests are stdlib
  `unittest` modules `tests/python/test_*.py`. A test that opens a listener follows the rules of
  [docs/testing.md](docs/testing.md#listeners) (a Python test calls `support.listener_refused()`).
  Write temporary files only under the system
  temporary directory or the build tree. Keep the build warning-free
  (`PRAENORA_WARNINGS_AS_ERRORS=ON` enforces it). More in
  [docs/testing.md](docs/testing.md#adding-tests).
- **Licenses.** This repository's files are under the MIT license (`LICENSE`,
  [ADR-0040](docs/adr/ADR-0040-mit-license.md)). A third-party dependency linked statically, or
  compiled in from its headers, brings its license files into the installation
  (`share/praenora/licenses/`): one built in the tree through the rules of
  `cmake/PraenoraInstall.cmake`, one found installed through `PRAENORA_THIRD_PARTY_LICENSE_DIRS`.
  The schemas in `spec/ode-uq/` are ode-uq-spec's, under its own MIT license, kept beside them
  ([license files](docs/developer-guide.md#license-files)).
- **Agent standards.** Use `AGENTS.md` (this file) and the `agentskills.io` standard for agent
  skills. Use local symlinks as necessary for support in non-supporting agent tools.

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
