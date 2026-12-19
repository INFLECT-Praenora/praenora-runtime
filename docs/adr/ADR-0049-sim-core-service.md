# ADR-0049: Simulation core service v0 and the provider sim-core

- Status: Proposed
- Date: 2026-12-14
- Supersedes: none
- Superseded by: none
- Amended by: [ADR-0051](ADR-0051-python-modules-call-runtime-services.md) (Python modules get
  the service through `praenora.sdk`)

## Context

[inflect-sim-core](https://github.com/INFLECT-Praenora/inflect-sim-core) is a Python library that
runs one simulation of a model and checks it: its `simulate()` takes a model (SBML or Antimony
text, the id of a composite, or the slug of a curated model) and a request (duration, interval,
observables, parameters, engine, the checks to run, bounds, a second engine and a tolerance), and
returns the time series of the observables with a structured verification: whether the engine ran,
whether every value is finite, whether the values lie within their bounds, whether a second engine
agrees and, in later commits, whether a curated model reproduces its card. It offers a choice of
engines. It also ships an HTTP service, `runtime_service`, that serves the same call over HTTP.

The Python environment that praenora-runtime-pyenv builds
([ADR-0044](ADR-0044-python-modules-and-providers-through-an-embedded-environment.md),
[ADR-0045](ADR-0045-python-environment-pinned-in-ci-and-installation.md)) holds the library. The
release that `cmake/PraenoraRuntimePyenvPin.cmake` pins, 0.3.1, holds inflect-sim-core `9a05cf5`
(distribution `simulation-core` 0.0.0), in which every run is a process-bigraph Composite run. It
has the newer shape that the commit `3a5ef6c` brought, which differs from the older shape of
`9a10a27`, held by the environment 0.1.0: it tells which kinds of model each engine runs and
refuses an engine that does not apply before it runs, records a failed cross-engine run in its
notes instead of among its results, and reports whether a curated model reproduces its card. The
provider's adapter tells the two shapes apart by what each has, never by a version, and handles
both.

Native modules need that capability without linking an engine or Python. The existing services do
not fit it: the simulation service ([ADR-0027](ADR-0027-simulation-service-v0.md)) hands out
sessions, plans and compiled kernels of one engine, and the Python service (ADR-0044) creates and
calls Python objects with a calling convention of its own.

Facts about the library that shape the decision:

- Its import takes seconds.
- Its engines keep state that threads share.
- Two of its exact SBML engines link the same SBML library statically, and the library states that
  they cannot share a process. The providers `roadrunner` and `antimony` link that library too.
- It translates an Antimony model, and the Antimony card of a curated model, with the engine
  `tellurium`, in the calling process, before the requested engine runs it.
- It runs the engine of a cross-engine check in a child process, with the environment's
  interpreter.
- It resolves a composite from a `workspace.yaml` in the process's working directory or in the
  directory that `WORKSPACE_DIR` names, and imports what that file lists.
- Its result holds the wall-clock duration of the run (`wall_s`), a record of the request under a
  name of its own, numbers that may be NaN or infinite and, in the older shape (`9a10a27`), the
  error of a failed cross-engine run among the results.
- It simulates only the observables that a request names; for a curated model, the card names the
  observables of a request that names none.
- The environment's lock records the library as a source from a path, without a commit, so the
  lock's digest does not change when the library's code does.

## Decision

- **A service of its own.** `praenora.sim-core@0`, version 0.0, is a public C99 table declared in
  [`include/praenora/sdk/sim_core.h`](../../include/praenora/sdk/sim_core.h), installed with the
  module SDK (0.2.0, unchanged), and specified in
  [sim-core-service.md](../specs/sim-core-service.md). It follows the conventions of the module ABI
  and of the other services: fixed-width integers, pointers, length-delimited UTF-8 and
  module-owned sinks; no exception crosses it. It has two functions and hands out no objects:
  `describe` writes the provider's identity, model kinds and engines; `simulate` takes a request
  document and, for a model that is text, the text as raw bytes, and writes one canonical result
  document, `{"engine", "results", "settings", "verification"}`. The model kinds are `sbml`,
  `antimony`, `composite` and `curated`; a provider offers a subset of them.
- **Checks that every provider shares.** The checks of the arguments, the size limits, the
  request's structure, the model's bytes, the rules of the model's text that read it alone and the
  size of the time grid (steps 1 to 5 of the order of work) are one internal header,
  `src/providers/common/sim_core_request.hpp`, never installed, so that every provider refuses the
  same request with the same status and `details.pointer`.
  What a provider does not offer is `UNSUPPORTED`; the order of the checks is fixed, so the same
  input always gets the same error. The limits are 1 MiB for the request, 8 MiB for the model and
  1,000,000 points for the time grid.
- **The provider `sim-core` calls the library in the process.** It offers the service with
  inflect-sim-core, calling `simulate()` in the process's one embedded interpreter, the Python core
  of ADR-0044. It is the first product provider implemented in Python: built with
  `praenora_add_python_provider()`, only with `PRAENORA_WITH_PYTHON_ENVIRONMENT`, at the runtime's
  version, installed in `lib/praenora/providers/sim-core`. Its native glue, which links no Python,
  does steps 1 to 5 with the shared checks and writes every document; its Python object,
  `praenora_sim_core:Service`, does the rest with the library. inflect-sim-core's `runtime_service`
  is not used, started or mounted: the provider opens no listener, uses no network and starts no
  process of its own (the child process of a cross-engine check, below, is the library's).
- **The import is part of the provider's start.** The start creates the object, which imports the
  library, and calls its `describe` once; the table's `describe` document is kept from then on. A
  provider's load has no deadline, so the slow import never makes a module's call time out, and
  no module's call waits for it.
- **One simulation at a time per process.** The object runs one simulation at a time behind a
  lock, since the library's engines keep shared state; a call waits for the one before it. Steps
  that simulate at the same time run in parallel only in module hosts of their own.
- **Engines that cannot share a process.** Every provider of the service applies one rule, so that
  a step's behavior does not depend on which provider serves it: the first engine that runs a
  model of the kind `sbml`, `antimony` or `curated` in a process is recorded, and a later request
  for another engine is refused, `INVALID_STATE` with `details.reason` `"engine-clash"`, its
  message naming a module host (`isolation: process`) as the remedy. For a model of the kind
  `antimony` or `curated`, the engine that translates it is in use together with the request's
  engine: in `sim-core` that is `tellurium`, so such a request with another engine is refused as a
  clash from the start. An engine is recorded only after every check has passed, right before the
  library is called; an engine used only for `cross_engine` does not count, and composites are not
  guarded. So a run gets a clean error where two such engines would otherwise meet in one process.
- **Module hosts.** A step that uses the provider `sim-core` should run in a module host
  ([ADR-0037](ADR-0037-process-isolation-of-module-instances.md)): a crash of an engine then ends
  only that step, a call that outlives its deadline is ended by killing the module host (a
  simulation in progress is not interruptible), and a step that needs another engine for SBML
  models, or runs beside the providers `roadrunner` or `antimony`, gets a process of its own.
- **Cross-engine checks run in a child process**, started by the library. A process that may start
  no other, a module host with the restricted sandbox profile
  ([ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md)), cannot run the check: it
  is not an error of the call, but a note, `verification.cross_engine` `null` and
  `verification.passed` `false`, as for every cross-engine check that cannot run.
- **Determinism.** A result is a function of the request, the model's bytes and the engine's
  identity and environment: canonical JSON, no time measured on a clock (the library's `wall_s`
  and its record of the request are not passed on; the runtime's timing profile measures the call,
  [ADR-0046](ADR-0046-timing-profile-of-a-run.md)), and `null` for a number that is not finite.
  `verification.finite` says that a value was not.
- **The engine object names the library's commit.** The engine object of `sim-core` is
  `{"name": "inflect-sim-core", "version", "commit", "environment"}`: the version of the
  distribution `simulation-core` and the commit of inflect-sim-core, both read from the
  environment's manifest when the build is configured (a manifest without them stops the
  configuration), and the environment with the digest of its lock, as for every provider that runs
  Python. The commit is there because the lock does not follow the library's code; with it, a
  run's fingerprint, which records each service with its provider's engine object, does.
- **`settings` says what the run used**, composed from the request: the request's model kind,
  engine, cross engine, duration and interval with the defaults written out, observables and
  parameters. The library's record of the request, under its own name, is not part of the
  service, so the service's documents do not change when the library renames or extends it.
- **The verification has the service's meaning.** `admissible` covers only the observables that
  the request's `bounds` names: a library's own bounds for a variable it knows by name are not
  applied, since the meaning of a result must not depend on an observable's name. `ran`, `finite`
  and `passed` are recomputed by the service's rules from the values, the admissible entries, the
  cross-engine comparison and the card's report.
- **One meaning whichever library is installed.** The service fixes the newer library's meaning:
  `results` holds `time` and the observables only, a cross-engine check that cannot run is a note
  `cross-engine check (<cross_engine>) could not run: <text>` with `passed` `false`, a
  `cross_engine` equal to the engine never reaches the library, and a member that the library does
  not report is `null`. The adapter tells the library's shapes apart by what they have
  (`dataclasses.fields` of the library's request, `hasattr` of its engine functions,
  `inspect.signature` of `simulate`), never by a version number: the distribution's version need
  not change between commits.
- **No default observables of the provider's choice.** The library simulates only the observables
  that a request names, or, for a curated model, those its card names when the request names none,
  and the provider adds none of its own choice. A request for an `sbml` or `antimony` model without
  `observables` gets `results` with `time` alone and `verification.ran` and `passed` `false`; it is
  not an error of the call. A module names the observables it needs.
- **`sim-core` does not offer `composite` in this version.** The library resolves a composite from
  a file in the process's working directory or in the directory that `WORKSPACE_DIR` names, which
  is not part of the request, so a result would depend on where the process runs and the
  fingerprint would not show it. Composites of other packages load engines outside the rule above,
  and the pinned library's own composites read model files that the environment does not hold.
  The service keeps the kind, which the fixture provider offers; `sim-core` may offer it once the
  library resolves composites without the working directory.
- **The pin stays.** The environment stays at the release that its pin names, 0.3.1, until a
  release with a later library is accepted under
  [releasing.md](../releasing.md#raising-the-python-environment-pin). Where feature detection
  covers a later library's shapes, it is used without a change to the provider's code; tests of
  behavior that only the newer library has skip with a message that names the missing feature.
- **Windows.** Windows has no module hosts in this version, so there a process uses one engine for
  SBML models, and a step that needs another one cannot run beside it.
- **A test provider and service checks.** The fixture provider `test-sim-core` (C++, no Python and
  no engine) offers the kinds `sbml` and `composite` with two engines that agree, so that the
  service, its rule for engines and modules that use it run in every build. A parameterized suite
  of service checks, `SimCoreService`, tests every provider against the specification, taking
  another engine from `describe`, never by name.
- **The runtime treats it as the other public services.** A step's module gets the runtime's
  forwarding table of the provider's, which times `describe` and `simulate` for the status and the
  timing profile, in the runtime's process and in module hosts. Resolution, visibility and the
  fingerprint are generic, and their code is unchanged.
- **No version changes.** The service starts at `praenora.sim-core@0.0`; the SDK, the ABI, PMP and
  the document formats keep their versions.

### Builder notes (Proposed)

- **The limit of the time grid.** A grid has `max(2, round(duration / interval) + 1)` points, with
  `round` taking a half to the even neighbor as Python's `round` does, which is how the library
  counts them. More than `PRAENORA_SIM_CORE_MAX_POINTS`, 1,000,000, is refused
  (`RESOURCE_EXHAUSTED`, `details.limit` `"points"`) before the engine is called, so a request
  such as a duration of 1e12 and an interval of 1 never makes an engine allocate its grid. The
  limit is in the header, so that every provider and every module reads the same number;
  `details.size` is left out when the count is too large to be exact as a double.
- **Numbers the parser cannot hold.** A number that no double can hold, such as `1e999`, and the
  literals `NaN` and `Infinity` are refused when the request is parsed, as JSON that is not valid,
  at `""`, before any member is checked.
- **Duration and interval.** `interval` is compared with `duration` only when both are given; a
  lone member is not compared with the other's default.
- **The model's size.** The model's limit, 8 MiB, is half the Python service's document limit, so
  that the document the glue hands to Python, the request and the model's text escaped as JSON,
  fits for the text of an ordinary model. A result over 16 MiB of canonical bytes is
  `RESOURCE_EXHAUSTED` with `details.limit` `"result"`, whether the glue or the Python core
  detects it first.
- **A text model never names a file.** The library and its engines read a text in ways that reach
  files: they take a one-line text for a composite's id or, when such a file exists, for a path,
  and an SBML text that is not a document for a path or a URI; Antimony's `import`, an XML text
  handed over as Antimony and an SBML document's comp external model definitions name other
  documents. So the rules that every provider shares refuse an `sbml` text that is not a document
  or that has a document type declaration, and an `antimony` text that is XML, imports a file or
  leaves a comment, a string or a block open (the check of imports is the antimony provider's, in
  `src/providers/common/antimony_import_check.hpp`, which both providers use, so that both
  services refuse the same sources); and the provider `sim-core` reads an `sbml` text with the
  environment's `libsbml` and refuses a document that uses comp in any form or requires a package,
  as the roadrunner provider does with libSBML. The codes and details are those of the simulation
  service and the model conversion service for the same text (`DATA_INVALID`, `details.reason`
  `"model"`, `details.rule`), so a refusal has one meaning across the services. The header reads
  the text alone, with no parser; the parser is the Python object's, which imports `libsbml` when
  the provider starts, and refuses every `sbml` model when it cannot (`UNSUPPORTED`,
  `"model-check"`) rather than pass one unchecked. The SBML into which `tellurium` translates
  Antimony is made inside the library, where the adapter has no place to read it; an Antimony text
  that passes the rules names no other document, and the translation is flat SBML. The adapter
  still appends a line feed to a text that has none, so that the library never takes a one-line
  text for a composite's id.
- **The poll of cancellation comes when a call's turn has come.** The object polls once, right after
  it takes its lock, before it reads an `sbml` text and before the rule for engines: a call that
  waited behind a long simulation still ends when it was cancelled while it waited, and a call
  still polls exactly once.
- **The document for Python has a limit of its own.** The request and the model's text, escaped as
  JSON, can exceed the Python service's document limit for a model under 8 MiB (control
  characters escape to six bytes each); the glue refuses that document with `details.limit`
  `"arguments"`, never `"model"`, so that `"model"` always means the model's bytes over their
  limit.
- **The note texts are the newer library's.** A cross-engine check that does not apply has the
  note of a check that cannot run, with the newer library's own texts:
  `cross-engine checks apply to SBML models only; a composite runs its own engine` and
  `cross engine equals primary engine (<engine>), so it is not an independent check`. The older
  library's error of a failed cross-engine run, which it keeps among the results, becomes such a
  note. So a module reads the same notes whichever library is installed.
- **`admissible` when no observable has bounds** is `{}` when `verify` holds `admissible`, as the
  library returns it, and `null` only when `verify` leaves `admissible` out.
- **`settings.model_kind`** is the request's `model.kind`, never the kind the library resolves the
  model to, so it does not depend on the provider.
- **A `curated` model counts as `antimony`.** The library translates a curated model's card from
  Antimony with `tellurium` in the process, so the kind joins both the rule for engines and the
  check of the translating engine. The specification makes the check of the translating engine a
  MUST for every provider that offers `antimony` or `curated`, whatever the number of its engines.
- **Engines of the pinned library.** `describe.engines` lists the library's available engines.
  `sbml_engines` is the library's list of the engines that apply to SBML when it has one, else the
  available engines that its table of runners holds (a private table, read only in this
  fallback), else `null`. An engine is checked before any run with the library's own answer when
  it has one; without it, an engine not in `engines` is `engine-not-installed` and one not in a
  known `sbml_engines` is `engine-not-applicable`. `default_engine` is the default of the
  library's request when it runs SBML models, else the first of them.
- **Which failures are refusals.** An exception that comes out of the library's call and is a
  `ValueError`, a `RuntimeError` or a `LookupError` (but `NotImplementedError` and
  `RecursionError`), or of exactly the type `Exception`, which is what the Antimony translator
  raises for a text it cannot parse, is a model the library refused: `DATA_INVALID` with
  `details.engine_error`. `MemoryError` is `RESOURCE_EXHAUSTED`. Every other exception, and every
  exception of the adapter's own code whatever its type, is `INTERNAL` with the traceback.
- **The split of `describe`.** The Python object describes what the library offers (the model
  kinds, the engines, those for SBML and the default); the glue composes the table's document with
  the service's name and version and the manifest's engine object, which it compiles in, once, at
  the start, so the engine of `describe` is byte for byte the manifest's.
- **Short host APIs.** The service accepts a module's host API shorter than one of ABI v0, which
  the Python core refuses. The glue passes such a host to the core as a full-size copy that holds
  the callbacks the module's host covers and NULL for the others, which the core never calls.
- **Cancellation** is polled once, after the checks of what the library offers and before the rule
  for engines, so that a cancelled call records no engine. A simulation in progress is not
  interrupted.
- **Errors** of the Python object keep their status and gain `details.service`, and the glue writes
  them again as canonical JSON.
- **Tests do not name engines.** Engine names other than `tellurium` and the fixture's appear in no
  test: a test takes another engine from `describe`, so the tests do not depend on which engines an
  environment holds. Tests that start the provider each start the interpreter and import the
  library, so their executables get a timeout of their own (`praenora_add_gtest(... TIMEOUT)`).

## Alternatives considered

- **A service of its own, offered by a provider implemented in Python that calls the library in
  the process (chosen).** It keeps the library's engine choice, verification and model kinds; native
  modules get a typed table; the service is timed and fingerprinted like every public service; and
  no listener, port or extra process is added.
- **inflect-sim-core's HTTP `runtime_service`.** The runtime library opens no listener: the
  control API, which only the `praenora` tool serves, is the only one
  ([ADR-0042](ADR-0042-control-and-status-api-over-http.md)). Tests make no network connection to
  anything they do not open themselves. A server would be one more process and port to start,
  watch and stop, with an environment of its own, and a whole result as JSON over HTTP adds
  nothing that the call in the process lacks.
- **A second provider of `praenora.simulation@0`.** A run uses one provider per service name and
  major, the first in search order, so it would compete with `roadrunner`; the simulation service's
  sessions, plans, batches and kernels have no counterpart in the library; and the choice of
  engine and the verification would have to travel in its options document. The mapping would
  lose part of what the library does.
- **Calls through `praenora.python@0`.** Each native module would ship a wrapper class as Python
  sources of its own; the contract would be a Python calling convention, not a typed table; every
  module would repeat the checks of the request; and the simulation would have no service of its
  own in the fingerprint or in the timing profile.
- **Checking the library's version.** The distribution's version need not change between commits,
  and the shapes the adapter needs (a request member, an engine function, the card's report) are
  what decides its behavior; checking those reads the installed library directly.
- **Offering `composite` from `sim-core` now.** Rejected for the reasons in the decision: a result
  would depend on the process's working directory.
- **Default observables chosen by the provider**, such as every species of the model. The provider
  would choose what the library leaves to the caller, and its result would differ from the
  library's for the same request.

## Consequences

- Native modules run verified simulations of SBML and Antimony models, and of curated models where
  the environment has their database, with a choice of engine, without linking an engine or
  Python, through the same provider mechanism, search paths and fingerprint as the other services.
  The fixture provider lets the service, its checks and modules that use it run in every build.
- Python modules get the service through `praenora.sdk`, `Host.get_service("praenora.sim-core", 0)`
  ([ADR-0051](ADR-0051-python-modules-call-runtime-services.md)), with the timing and fingerprint
  of a native module's calls. They may still import the environment's packages, the library among
  them, but what they run so is not the service's: not timed as its calls, and without its checks.
- A process that starts the provider pays the library's import once, in the runtime's process or
  in each module host that loads it.
- A process runs one simulation at a time and uses one engine for SBML models; another engine, or a
  step beside the providers `roadrunner` or `antimony`, needs a module host. On Windows, where
  there are none, a process uses one engine.
- Under the restricted sandbox profile a cross-engine check cannot run, and such a result does not
  pass.
- A result of the service can differ from the bare library's: `admissible` follows only the
  request's `bounds`, `passed` is recomputed, there are no default observables for `sbml` and
  `antimony` models, and the library's run duration and record of the request are left out. The
  library never sees a text that the rules of the model's text refuse.
- The fingerprint changes with the library's commit and the environment's lock.
- With the pinned library, `curated` is not offered (the environment holds no database of curated
  models), `reproduces_card` is `null` and `sbml_engines` comes from the library's table of
  runners. A later library within the shapes the adapter detects needs no change of the provider;
  one beyond them needs the adapter read again.
- Open: composites from `sim-core`; Linux and Windows, where the Python environment is not yet
  verified ([platforms.md](../platforms.md#verification-status)).

## References

- [sim-core-service.md](../specs/sim-core-service.md): the service and the provider `sim-core`,
  normative.
- [python-service.md](../specs/python-service.md) and
  [ADR-0044](ADR-0044-python-modules-and-providers-through-an-embedded-environment.md): the Python
  core and the providers implemented in Python.
- [ADR-0045](ADR-0045-python-environment-pinned-in-ci-and-installation.md) and
  [releasing.md](../releasing.md#raising-the-python-environment-pin): the pinned Python
  environment.
- [ADR-0021](ADR-0021-runtime-services-through-host-api.md),
  [ADR-0026](ADR-0026-runtime-service-providers.md) and
  [runtime-services.md](../specs/runtime-services.md): runtime services and service providers.
- [ADR-0027](ADR-0027-simulation-service-v0.md) and
  [ADR-0035](ADR-0035-model-conversion-service-v0.md): the services whose conventions this service
  shares.
- [ADR-0036](ADR-0036-describe-and-manifest-agree-on-every-field-they-share.md): `describe` and the
  manifest agree on the engine.
- [ADR-0037](ADR-0037-process-isolation-of-module-instances.md),
  [ADR-0039](ADR-0039-restricted-sandbox-profile-for-module-hosts.md) and
  [process-isolation.md](../specs/process-isolation.md): module hosts and the restricted sandbox
  profile.
- [ADR-0046](ADR-0046-timing-profile-of-a-run.md): the forwarding tables that time the calls.
- [reproducibility.md](../specs/reproducibility.md): canonical JSON and the fingerprint.
- [inflect-sim-core](https://github.com/INFLECT-Praenora/inflect-sim-core) and
  [praenora-runtime-pyenv](https://github.com/INFLECT-Praenora/praenora-runtime-pyenv).
