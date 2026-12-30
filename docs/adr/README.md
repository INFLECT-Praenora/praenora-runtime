# Architecture decision records

This directory holds the architecture decision records (ADRs) of `praenora-runtime`. Each ADR is its own document with a unique label, named `ADR-NNNN-<kebab-title>.md`. Start from [template.md](template.md). Labels are never reused.

## Statuses

| Status | Meaning |
|---|---|
| Proposed | A provisional decision. The project proceeds on it, and it remains open to maintainer review. |
| Accepted | A settled decision, either required by the project or confirmed by review. |
| Superseded | Replaced by a later ADR. The text is kept; the header names the replacement. |
| Deprecated | No longer applies, with no replacement. |

Some ADRs have a split status, for example "Accepted (shape) / Proposed (details)". Their metadata says `Status: Accepted (scope noted in Decision)` and the Decision section marks which parts are Proposed.

## Process

- **Writing an ADR.** Copy the template, take the next free label, fill every section, and add a row to the index below.
- **Superseding an ADR.** Write a new ADR that states what it replaces, set `Supersedes:` in the new header, set the old header's status to Superseded and its `Superseded by:` to the new label. Do not delete or rewrite the old decision.
- **Proposed decisions** stay open to maintainer review. Reviewing one means either changing its status to Accepted or superseding it.
- **Builder notes.** Calls made while building that do not change what gets built are appended as a "Builder notes" subsection under Decision, with status Proposed. A note records a call and its reasons, not events: no account of CI runs, their failures or the fixes they needed, which belong in commit messages, and no verification status, which belongs in the document that tracks it ([../releasing.md](../releasing.md#what-the-runs-verified), [../platforms.md](../platforms.md#verification-status)). When a later fact makes a note stale, rewrite that note rather than appending another.
- **Open questions.** Questions that remain unresolved are tracked in [../open-questions.md](../open-questions.md) and link to the relevant ADRs. Only an Accepted decision resolves one: accepting a Proposed ADR, in full or in part, resolves the questions it answers, as does a new or superseding Accepted ADR. The deciding ADR says which questions it resolves, and their rows are updated as the register's header says.

## Index

| Label | Title | Status | Date |
|---|---|---|---|
| [ADR-0001](ADR-0001-record-architecture-decisions.md) | Record architecture decisions | Accepted | 2026-11-10 |
| [ADR-0002](ADR-0002-repository-scope.md) | Repository scope: runtime, SDK and protocol here; modules in separate repositories | Accepted | 2026-11-10 |
| [ADR-0003](ADR-0003-native-module-abi-v0.md) | Native module ABI v0: single entry point returning a versioned function table | Accepted (shape) | 2026-11-10 |
| [ADR-0004](ADR-0004-lifecycle-functions-and-documents.md) | Lifecycle functions and documents of ABI v0 | Proposed | 2026-11-10 |
| [ADR-0005](ADR-0005-ownership-and-allocation-across-the-abi.md) | Ownership and allocation across the ABI: borrowed inputs, host-owned sinks | Proposed | 2026-11-10 |
| [ADR-0006](ADR-0006-threading-model.md) | Threading: per-instance worker threads, serialized calls, thread-safe host callbacks | Proposed | 2026-11-10 |
| [ADR-0007](ADR-0007-json-messages-for-v0.md) | JSON messages for v0; nlohmann/json; binary encodings deferred | Accepted | 2026-11-10 |
| [ADR-0008](ADR-0008-json-schema-draft-07-embedded-schemas.md) | JSON Schema draft-07 for all Praenora schemas; schemas embedded in the runtime | Superseded | 2026-11-10 |
| [ADR-0009](ADR-0009-module-manifests.md) | Module manifests as separately discoverable documents; identity cross-check | Accepted (discovery) / Proposed (details) | 2026-11-10 |
| [ADR-0010](ADR-0010-workflow-definitions-as-catalog-data.md) | Workflow definitions as versioned catalog data; YAML config binds steps to modules | Accepted | 2026-11-10 |
| [ADR-0011](ADR-0011-tick-based-synchronous-execution.md) | Tick-based synchronous execution; deterministic schedule; feedback by delayed connections | Proposed | 2026-11-10 |
| [ADR-0012](ADR-0012-time-timeouts-and-cancellation.md) | Time representation, timeouts and cooperative cancellation | Proposed | 2026-11-10 |
| [ADR-0013](ADR-0013-error-taxonomy-and-status-codes.md) | Error taxonomy and status codes | Proposed | 2026-11-10 |
| [ADR-0014](ADR-0014-versioning-and-compatibility-policy.md) | Versioning and compatibility policy | Accepted (SemVer, independent ABI) / Proposed (rules) | 2026-11-10 |
| [ADR-0015](ADR-0015-observability.md) | Observability: spdlog, OpenTelemetry-aligned logs and metrics, status snapshots and status file | Proposed | 2026-11-10 |
| [ADR-0016](ADR-0016-reproducibility.md) | Reproducibility: run fingerprint, run record, seed derivation, determinism contract | Proposed | 2026-11-10 |
| [ADR-0017](ADR-0017-dependency-management.md) | Dependency management: find_package first, opt-in pinned FetchContent | Accepted | 2026-11-10 |
| [ADR-0018](ADR-0018-python-bindings-with-swig.md) | Python bindings with SWIG over a narrow facade; scikit-build-core; namespace package | Proposed | 2026-11-10 |
| [ADR-0019](ADR-0019-platform-loading-rpath-dll-search.md) | Platform loading, RPATH and Windows DLL search policy | Proposed | 2026-11-10 |
| [ADR-0020](ADR-0020-message-envelope-and-asyncapi.md) | Message envelope modeled on CloudEvents; AsyncAPI generated from workflow definitions | Proposed | 2026-11-10 |
| [ADR-0021](ADR-0021-runtime-services-through-host-api.md) | Runtime services through the host API; libRoadRunner simulation service deferred | Accepted (mechanism) / plans amended by ADR-0026, ADR-0027, ADR-0035 | 2026-11-10 |
| [ADR-0022](ADR-0022-target-data-intake.md) | Target data intake through runtime-provided replay and document sources | Proposed | 2026-11-10 |
| [ADR-0023](ADR-0023-public-cpp-api.md) | Public C++ API: exceptions, pimpl, no third-party types in public headers | Proposed | 2026-11-10 |
| [ADR-0024](ADR-0024-contract-checks-and-test-vectors.md) | Contract checks and test vectors as the module acceptance gate | Proposed | 2026-11-10 |
| [ADR-0025](ADR-0025-webassembly-strategy.md) | WebAssembly strategy: separate runtime models, design only for the MVP | Proposed | 2026-11-10 |
| [ADR-0026](ADR-0026-runtime-service-providers.md) | Runtime service providers: one engine per process, loaded on demand | Accepted (providers) / Proposed (provider interface) | 2026-11-16 |
| [ADR-0027](ADR-0027-simulation-service-v0.md) | Simulation service v0 and the libRoadRunner provider | Accepted (service) / Proposed (roadrunner provider) | 2026-11-16 |
| [ADR-0028](ADR-0028-error-records-keep-location-and-details.md) | Error records keep the location and details of their error | Proposed | 2026-11-16 |
| [ADR-0029](ADR-0029-run-record-says-where-manifests-were-found.md) | The run record says where each manifest was found, without an absolute path | Proposed | 2026-11-16 |
| [ADR-0030](ADR-0030-library-gate-across-runs.md) | One gate per module library for the whole process | Proposed | 2026-11-16 |
| [ADR-0031](ADR-0031-raise-the-reserved-error-codes.md) | Raise MESSAGE_TYPE_INCOMPATIBLE and TARGET_DATA_UNAVAILABLE | Proposed | 2026-11-17 |
| [ADR-0032](ADR-0032-service-lookups-in-the-message-trace.md) | Service lookups in the message trace | Proposed | 2026-11-17 |
| [ADR-0033](ADR-0033-describe-and-manifest-agree-on-the-sdk-version.md) | describe() and the manifest agree on the SDK version | Superseded | 2026-11-17 |
| [ADR-0034](ADR-0034-error-records-in-files-name-directories-by-placeholders.md) | Error records in the files of a run name known directories by placeholders | Proposed | 2026-11-17 |
| [ADR-0035](ADR-0035-model-conversion-service-v0.md) | Model conversion service v0 and the libAntimony provider | Proposed | 2026-11-17 |
| [ADR-0036](ADR-0036-describe-and-manifest-agree-on-every-field-they-share.md) | describe() and the manifest agree on every field they share | Proposed | 2026-11-18 |
| [ADR-0037](ADR-0037-process-isolation-of-module-instances.md) | Process isolation of module instances | Accepted (module hosts per step) / Proposed (mechanism, platforms) | 2026-11-19 |
| [ADR-0038](ADR-0038-shared-compiled-models-between-module-hosts.md) | Shared compiled models between module hosts | Accepted (opt-in store) / Proposed (interfaces, roadrunner) | 2026-11-20 |
| [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md) | A restricted sandbox profile for module hosts | Accepted (macOS profile) / Proposed (signed programs) | 2026-11-20 |
| [ADR-0040](ADR-0040-mit-license.md) | MIT license | Accepted | 2026-11-21 |
| [ADR-0041](ADR-0041-ci-and-releases-against-pinned-dependency-bundles.md) | CI and releases against pinned dependency bundles | Accepted | 2026-11-21 |
| [ADR-0042](ADR-0042-control-and-status-api-over-http.md) | Control and status API over HTTP | Accepted | 2026-11-22 |
| [ADR-0043](ADR-0043-otlp-export-of-metrics-and-logs.md) | OTLP export of metrics and logs | Accepted | 2026-11-22 |
| [ADR-0044](ADR-0044-python-modules-and-providers-through-an-embedded-environment.md) | Python modules and providers through an embedded Python environment | Proposed | 2026-11-24 |
| [ADR-0045](ADR-0045-python-environment-pinned-in-ci-and-installation.md) | The Python environment bundle pinned in CI and shipped in the installation | Proposed | 2026-11-24 |
| [ADR-0046](ADR-0046-timing-profile-of-a-run.md) | Timing profile of a run | Proposed | 2026-11-29 |
| [ADR-0047](ADR-0047-json-schema-dialects-and-validator.md) | JSON Schema dialects (draft-07 and 2020-12) and the schema validator | Proposed | 2026-11-24 |
| [ADR-0048](ADR-0048-target-descriptor-intake.md) | Target descriptor intake | Proposed | 2026-11-25 |
| [ADR-0049](ADR-0049-sim-core-service.md) | Simulation core service v0 and the provider sim-core | Proposed | 2026-12-14 |
| [ADR-0050](ADR-0050-module-directories.md) | Directories of a module: a base for relative paths and a work directory per step | Proposed | 2026-12-16 |
| [ADR-0051](ADR-0051-python-modules-call-runtime-services.md) | Python modules call runtime services through praenora.sdk | Proposed | 2026-12-16 |
| [ADR-0052](ADR-0052-model-hrefs-and-model-files.md) | The forms of a model href, and model files as workflow inputs | Proposed | 2026-12-17 |
| [ADR-0053](ADR-0053-module-host-removes-its-temporary-directory.md) | A module host removes its temporary directory when its runtime is gone | Proposed | 2026-12-24 |
| [ADR-0054](ADR-0054-array-store-service.md) | Array store service v0 and the provider tensorstore | Proposed | 2026-12-30 |
