# ADR-0051: Python modules call runtime services through praenora.sdk

- Status: Proposed
- Date: 2026-12-16
- Supersedes: none
- Superseded by: none
- Amends: [ADR-0049](ADR-0049-sim-core-service.md) (Python modules get `praenora.sim-core@0`
  through `praenora.sdk`)
- Amended by: [ADR-0054](ADR-0054-array-store-service.md) (Python modules get
  `praenora.array-store@0` as well, a service that hands out objects: sessions, readers, writers
  and buffers)

## Context

A Python module may declare runtime services besides `praenora.python@0.0`
(`REQUIRES_SERVICES` and `OPTIONAL_SERVICES` of `praenora_add_python_module()`), and validation
then resolves each to a provider, a run starts that provider and the run fingerprint records it.
But the module's Python code cannot call the service
([issue #72](https://github.com/INFLECT-Praenora/praenora-runtime/issues/72)): the
`praenora.sdk.Host` it gets offers `log`, `log_enabled` and `cancel_requested` only
([ADR-0044](ADR-0044-python-modules-and-providers-through-an-embedded-environment.md)), and
[ADR-0049](ADR-0049-sim-core-service.md) records as a consequence that Python modules do not get
the simulation core service. A Python module that simulates therefore imports an engine from the
environment itself, and loses what the service gives a native module: its time in the status and
the timing profile ([ADR-0046](ADR-0046-timing-profile-of-a-run.md)), its provider and engine in
the fingerprint, the checks that every provider of the service shares, and the rule for engines
that cannot share a process.

Facts that shape the decision:

- A service is a typed C table. A native module calls its functions; Python code cannot, unless
  something that knows the table's layout calls it for it. `praenora.sdk` imports nothing outside
  the standard library, and it runs in any interpreter, outside the runtime too.
- `praenora.sim-core@0` and `praenora.model-conversion@0` take documents and bytes and return
  documents, and hand out no objects. `praenora.simulation@0` hands out sessions, plans and
  kernels, objects with lifetimes and threads of their own, and a kernel is compiled code that a
  module calls in its own loops ([ADR-0027](ADR-0027-simulation-service-v0.md)).
- The Python core already knows, on each thread, the host of the call that runs there: `log` and
  `cancel_requested` of `praenora.sdk.Host` act for it.
- The provider `sim-core` is implemented in Python, in the same interpreter: its glue takes the
  interpreter's lock on the calling thread to run its Python object.
- A Python module's whole call is a forwarded call of `praenora.python@0`
  (`praenora.python.call`). A service call made inside it, on the same thread, would be timed
  twice: once as its own and once as part of the module's call.

## Decision

- **Scope.** A Python module calls `praenora.sim-core@0` and `praenora.model-conversion@0`, and no
  other service. `praenora.python@0` stays out (a module's Python code imports Python directly),
  and so does every other service, a test service's or a third party's: its table is typed C that
  `praenora.sdk` cannot know. `praenora.simulation@0` is left to a later decision (below).
- **`Host.get_service(name, major)`**, both arguments required. A `name` that is not a `str`
  raises `TypeError`, a `major` that is not an `int` (a `bool` is refused) `TypeError`, a negative
  one `ValueError`. A pair other than (`"praenora.sim-core"`, 0) and
  (`"praenora.model-conversion"`, 0) raises `Error(Status.UNSUPPORTED)`, naming the two, without
  a lookup. Otherwise the host's backend looks the service up through the host API of the call that
  runs on the calling thread (the lookup is counted, timed and traced as a native module's is) and
  returns a `SimCore` or a `ModelConversion`, or `None` when the host has no table for it (one the
  module does not declare, an optional one that did not resolve, or one withdrawn from the
  instance). A table that cannot be used (its `abi_major` not the major, its `reserved` not 0, its
  `struct_size` below the v0.0 table's, a NULL function) raises `Error(Status.UNSUPPORTED)` with
  the reason; a thread on which no call runs, or a call that has no module host (an object created
  without one, called without one), raises `Error(Status.INVALID_STATE)`: there is no host to ask.
- **The service objects.** `SimCore` has `describe() -> dict` and
  `simulate(request, model=None) -> dict`; `ModelConversion` has `describe() -> dict` and
  `convert(options, source) -> (text, report)`. A request or options document is a JSON-able
  dict, written as compact JSON; a model or source is a `str` (written as UTF-8) or a bytes-like
  object (passed as it is), and a model may be `None` (empty, for the kinds `composite` and
  `curated`). Results are read from JSON; `text` is a `str`.
- **Errors.** A function that fails raises `Cancelled` for `CANCELLED` and otherwise `Error`, its
  `code` the status the function returned, its `message` and `details` those of the service's
  error document when it is a JSON object that has them, else a message that names the function
  and the status, and `details` `None`. A module that lets the error propagate fails its call with
  the service's code, message and details (whose `service` names the service), as a native module
  that returns them. A request or options that JSON cannot hold, or a lone surrogate in a `str`,
  raises `Error(Status.INVALID_ARGUMENT)` before the call; a result that is not JSON, or a text
  that is not UTF-8, raises `Error(Status.INTERNAL)`.
- **Threads and lifetime.** A table lives as long as the process, so a service object stays valid:
  a module gets it once, in `__init__`, keeps it, and hands it to no other module's code. Each call
  passes the service the host of the call that runs on the calling thread, whichever call the
  object was got in, so the provider's records and its polls of the cancel flag are that call's; on
  a thread where no call runs it passes NULL (no records, no cancellation). The objects refuse
  pickling (`TypeError`): a table means nothing in another process.
- **The native side.** The core's native module `praenora.sdk._native` gains `get_service`, which
  reports what the call's host has as a kind and a value (no call, no table, an unusable table with
  its reason, or a capsule of the table), and one function per table function, which takes and
  returns bytes. `praenora.sdk` (`Host` and the new `praenora.sdk._services`) does every check and
  raises every error; the package stays standard-library only, and outside the runtime its null
  backend's `get_service` returns `None`. The core releases the interpreter's lock around the host's
  `get_service` and around every table function, as it does around the host's callbacks: held, it
  would deadlock a provider implemented in Python, whose glue takes it on the same thread, and
  would stop every other Python thread during a simulation. The provider's call nests in the
  module's call on the core's per-thread stacks of call targets and hosts, and the module's call
  goes on with its own host once it returns.
- **Timing: a nested call counts once.** A forwarded call's time leaves out the forwarded calls and
  the `get_service` lookups made inside it on the same thread
  ([runtime-services.md](../specs/runtime-services.md#timing)). Each service's `total_ns` is then
  its own time, a service call made inside another one on the same thread counts once in a call's
  `services_ns`, call counts are unchanged, and the timing profile's events keep their whole
  spans, nested in time. The rule lives in the forwarding tables, which module hosts share, so it
  holds in both modes and for any service.
- **The fingerprint does not change.** The manifest's declaration already puts the service, its
  provider and its engine in the run record; a Python module's calls reach the provider the run
  resolved, as a native module's do.
- **The test kit.** `FakeHost(cancel_after=None, services=None)`: `services` maps
  `"praenora.sim-core@0"` and `"praenora.model-conversion@0"` to fake objects with the methods of
  `SimCore` and `ModelConversion`. `get_service` returns a `SimCore` or `ModelConversion` that
  calls the fake, or `None` for a key that `services` lacks; each argument and each result goes
  through JSON on the way, as in a run. `FakeHost` answers alike on every thread.
- **No version changes.** No ABI, header, schema, catalog, SDK or service version moves; the C
  headers are unchanged. The specification is
  [python-service.md](../specs/python-service.md#the-python-package-praenorasdk).

### Builder notes (Proposed)

- **A nested call ends the outer call's unfinished output line.** The core ends a thread's
  unfinished line of standard output or standard error at the end of every call on it
  (`exit_call()`). When a provider implemented in Python runs inside a module's call on the same
  thread, its call's end also ends what the module printed without a final line feed before the
  service call, as a record of the same host, since the provider's call is passed the module's
  host. The record reaches the same step; only the line is cut where the nested call ended. Lines
  kept per call would need a stack of them per thread for a difference of where one line breaks.
- **The test kit passes a fake the bytes a provider gets.** `FakeHost` hands a fake's `simulate` the
  model, and its `convert` the source, as bytes: a `str` written as UTF-8, a bytes-like object's
  bytes, and `b""` for a model of `None`. The kit sends what the runtime sends, so a fake written
  against it reads what a provider reads.
- **A wrong type is a `TypeError`.** A model or source that is neither a `str` nor a bytes-like
  object (nor `None`, for a model) raises `TypeError`, as a wrong `name` or `major` of `get_service`
  does: it is a mistake in the module's code. A request or options that JSON cannot hold, and a
  lone surrogate in a `str`, raise `Error(Status.INVALID_ARGUMENT)`, the refusal the runtime and
  the test kit make for a document they cannot write.
- **`FakeHost(services=...)` refuses other keys** with `ValueError`, so that a misspelt key fails
  where the test builds its host rather than as a `None` at the call, as `Host.get_service` refuses
  other pairs.
- **The native `get_service` reads major 0 only.** It raises `ValueError` for another major (and
  another name): the Python layer refuses those pairs first, and the checks it makes of a table
  are those of the v0 tables.
- **A lookup inside a forwarded call stays the module's time.** A Python module's `get_service`
  runs inside a forwarded call of `praenora.python@0` (`praenora.python.create_object` when made in
  `__init__`). The lookup is left out of that call's time, so that it stays in the module's own
  time, in no call's `services_ns`, as a native module's lookup does.
- **`praenora.simulation@0` is left to a later decision.** Its sessions and plans could be handed
  to Python as objects with lifetimes, a follow-up to this decision; its kernels never: a kernel is
  compiled code for a module's own loops, which a Python call per evaluation defeats.

## Alternatives considered

- **Every service now, `praenora.simulation@0` with its handles included.** Sessions, plans and
  batches have lifetimes, owners and threads of their own, which Python objects would have to map
  (closing, finalizers, use from another thread), and kernels do not fit Python at all. The two
  document services cover what Python modules need first; the simulation service can follow on
  this mechanism.
- **A generic document service**, one Python call that takes a service name, a function name and
  documents for any service. The tables are typed C with functions of different shapes (bytes
  beside documents, several sinks, handles); a generic call would need a description of each
  table that no header carries, and would reach services that the SDK cannot check, a test
  service's or a third party's.
- **Importing engines from the environment directly**, as Python modules do today. It needs
  nothing new, but the module's simulations are then not timed as service calls, its engine is not
  in the fingerprint as a service's provider, the shared checks and the rule for engines do not
  apply, and the module cannot use another provider of the service, the fixture providers among
  them.

## Consequences

- A Python module simulates and converts models through the runtime's providers, with the same
  timing, fingerprint, checks and results as a native module, in the runtime's process and in a
  module host; its unit tests use the test kit's fake services.
- A provider implemented in Python, `sim-core`, serves a Python module in the same interpreter, on
  the module's thread: the core releases the interpreter's lock for the service call, and the
  provider's glue takes it again to run its Python object.
- A service object is valid on every thread, but only a call's thread has a host: code on a thread
  that the module starts cannot get a service, and the calls it makes there pass no host, so the
  provider's records do not reach the step and it sees no cancellation.
- The time of a forwarded call made inside another one counts once, for every service, which
  changes the per-service totals of a run in which a service's call calls another service.
- Open: Python modules do not get `praenora.simulation@0` (sessions and plans, not kernels); a
  follow-up decides whether and how.

## References

- [Issue #72](https://github.com/INFLECT-Praenora/praenora-runtime/issues/72): Python modules call
  runtime services
- [docs/specs/python-service.md](../specs/python-service.md#the-python-package-praenorasdk): the
  package `praenora.sdk`, the test kit, threading and the core's native module, normative
- [docs/specs/sim-core-service.md](../specs/sim-core-service.md),
  [docs/specs/model-conversion-service.md](../specs/model-conversion-service.md): the two services
- [docs/specs/runtime-services.md](../specs/runtime-services.md#timing),
  [docs/specs/observability.md](../specs/observability.md): the timing of nested calls
- [docs/module-developer-guide.md](../module-developer-guide.md#runtime-services-from-python): how a
  Python module calls a service
- [ADR-0021](ADR-0021-runtime-services-through-host-api.md),
  [ADR-0026](ADR-0026-runtime-service-providers.md),
  [ADR-0027](ADR-0027-simulation-service-v0.md),
  [ADR-0035](ADR-0035-model-conversion-service-v0.md),
  [ADR-0044](ADR-0044-python-modules-and-providers-through-an-embedded-environment.md),
  [ADR-0046](ADR-0046-timing-profile-of-a-run.md),
  [ADR-0049](ADR-0049-sim-core-service.md)
