# ADR-0046: Timing profile of a run

- Status: Proposed
- Date: 2026-11-29
- Supersedes: none
- Superseded by: none

## Context

When a run is slow, a person must be able to see where its time went, in enough detail to choose a
targeted optimization: in the modules' own code and in the services they call (compute); in what
the runtime does around each call (building and checking documents, validating payloads, waiting
for a library's turn, handing the call to the step's thread or to its module host and back); or
elsewhere (opening and starting the run, loading providers and modules, starting module hosts, the
lifecycle calls, a tick's own bookkeeping, the teardown). The maintainer asked, on 2026-11-29, for
the durations of `create`, `initialize`, `finalize` and `destroy`, the history of tick durations
and the timing of service lookups, recorded to a file for later analysis.

The status snapshot and the metrics ([ADR-0015](ADR-0015-observability.md)) hold, per step, the
invocations' counts and durations and, per workflow, only the last tick's duration: the metric
`praenora.workflow.tick.duration` is a gauge because the snapshot kept no history of ticks. A
module's time hides that of the services it calls, which for a simulation module is most of it,
and the time a call spends on its way to a module host and back is not told apart from the
module's. The runtime emits no tracing spans (OQ-33), and an OTLP collector is a service, not a
file.

Measuring must change nothing in a run (its outputs, message trace, run record's reproducibility
section and fingerprint) and must not slow a run noticeably when no file is asked for: no
allocation per call, and no lock held across a module call. A file that a killed process leaves
must stay readable. The services' published contracts ([module-abi.md](../specs/module-abi.md),
the three service specifications) must not change: a service's table lives until the process
ends.

## Decision

Proposed. Two choices were made with the maintainer on 2026-11-29: a summary that every run keeps,
and a file in the Chrome trace event format that a run writes when asked. The rest and the builder
notes are Proposed. This decision does not resolve OQ-33: the profile is a file, not tracing spans
in a tracing backend, and no trace context reaches modules (OQ-24).

The normative text is [observability.md](../specs/observability.md) (the
[metrics](../specs/observability.md#metrics), the
[status snapshot](../specs/observability.md#status-snapshot), the
[OTLP](../specs/observability.md#otlp-export) and
[Prometheus](../specs/observability.md#prometheus-text) mappings and the
[timing profile](../specs/observability.md#timing-profile)),
[runtime-services.md](../specs/runtime-services.md#timing) (the forwarding tables) and
[process-isolation.md](../specs/process-isolation.md#timing-reports) (the module host's timing
reports). In short:

- **Two products.** A summary that every run keeps, cheap enough to measure always: in the status
  snapshot, so in `Workflow::status()`, the status file, the control API, the run record's
  `execution.final_status` and Python, and as metric points (`metrics_json()`, OTLP, Prometheus).
  And a timing profile, `<output>/trace/timings.json`, a timeline of every tick, call, service call
  and lookup, written only when asked for.
- **The parts of a run's time.** On the run's thread, a counted invocation's whole time splits into
  seven exclusive parts that add up to it: `prepare` (the inputs, the invocation document, the
  message trace's `in` records), `library_wait` (the library's gate), `transport` (the hand-off to
  the instance's thread or module host and back), `module` (the module's own time, less its
  services, never below 0, its lookups through `get_service` included), `services` (the time inside
  the forwarding tables' functions during the call, from any thread of the module), `check` (the
  result, the envelopes, routing, the trace's `out` and lookup records) and `validation` (payloads
  and envelopes against their schemas). Where the module's own time is unknown (an unresponsive
  call, a crashed or killed module host, a module host's report missing or dropped), the call's time
  counts as the module's and `transport` is 0.
  Each lifecycle call has `{outcome, duration_ns, library_wait_ns, transport_ns, module_ns,
  services_ns}` (null until made), each step its module's `load_ns`, each tick the parts `inputs`,
  `steps`, `outputs` and `other`, the run `open_ns`, `start_ns`, `providers_ns` and `teardown_ns`,
  and each step, per service key, `{calls, total_ns, lookups, lookup_ns}` over the whole run.
- **The status snapshot** (`status-snapshot` 0.1.0, edited in place) gains the workflow's
  `total_tick_duration_ns`, `min_tick_duration_ns`, `max_tick_duration_ns`,
  `mean_tick_duration_ns` and `timings`, and each step's `timings`; the public structs
  `StepTimings`, `CallTimings`, `InvocationTimings`, `ServiceTimings` and `WorkflowTimings`
  (`status.hpp`) hold them.
- **Metric points.** New, every attribute key with the prefix `praenora.`
  ([ADR-0043](ADR-0043-otlp-export-of-metrics-and-logs.md)): the counters
  `praenora.step.invocation.time` (attribute `praenora.part`), `praenora.step.service.calls`,
  `praenora.step.service.time` (attribute `praenora.service`) and `praenora.workflow.tick.time`
  (`praenora.part`), and the gauges `praenora.step.call.duration` (`praenora.call`),
  `praenora.step.load.duration`, `praenora.workflow.start.duration` and
  `praenora.workflow.teardown.duration`. Counters map to OTLP monotonic cumulative sums and to
  Prometheus counters named `..._total`, gauges to gauges.
- **`praenora.workflow.tick.duration` becomes a summary**, `{count, sum, min, max, last}` over the
  ticks, as `praenora.step.invocation.duration` is. OTLP maps it as that one is mapped: a `summary`
  and the gauge `praenora.workflow.tick.last_duration`; Prometheus as the summary
  `praenora_workflow_tick_duration_nanoseconds` and the gauge
  `praenora_workflow_tick_last_duration_nanoseconds`. The builder note of
  [ADR-0015](ADR-0015-observability.md) on the metrics export, which called it a gauge of the last
  tick's duration, was rewritten in place to say so. This amends the Accepted text of
  [ADR-0043](ADR-0043-otlp-export-of-metrics-and-logs.md): the row of its OTLP table
  "`praenora.workflow.tick.duration`, `praenora.workflow.uptime` gauges", mapped to `gauge`, and
  the row of its Prometheus table mapping `praenora.workflow.tick.duration` to the gauge
  `praenora_workflow_tick_duration_nanoseconds`. ADR-0043's text is left as it is: only the
  maintainer edits an Accepted decision.
- **The profile's format is the Chrome trace event format**, its JSON array form, which Perfetto
  opens as a timeline, its trace processor queries with SQL, and plain JSON tools read. The format
  is not the project's, so it has no JSON Schema of the project's; observability.md fixes the
  subset written: the fields, the tracks (the real process ids; in the runtime's process `tid` 1
  the run's thread and `tid` 1 + i the i-th step's worker; a step in a module host on `tid` 1 of
  its module host's process), the metadata events and the spans. The file starts with `[` and a
  line feed and holds one event per line, each followed by `,`, but the last, the `run` span,
  followed by `]`: a file cut short ends after a complete line, which the format allows. `ts` and
  `dur` are microseconds with three fractional digits, made from integer nanoseconds, `ts` counted
  from the workflow's open.
- **Turning it on.** `outputs.trace_timings` (`workflow-config` 0.1.0, edited in place, default
  false), `WorkflowOptions::trace_timings` (which wins over the configuration),
  `praenora run --trace-timings`, Python `Workflow(..., trace_timings=...)` and the control API's
  `POST /v0/runs` field `trace_timings`, as `trace_messages` travels. Without an output directory
  no profile is written and a warning (`trace.skipped`, `praenora.trace` `timings`) says so. The
  run record's `execution.timings` (`run-record` 0.2.0, edited in place) names the file, its
  SHA-256 and its number of events, or is null; it is outside the reproducibility section. A
  profile that cannot be written is not the run's failure: it ends there, and its error is the
  workflow's last error.
- **Service calls are timed by forwarding tables.** For `praenora.simulation@0`,
  `praenora.model-conversion@0` and `praenora.python@0`, and only when the provider's table header
  is exactly the one this build's header describes, the host API's `get_service` hands a module the
  runtime's table of the same type, whose every function calls the provider's and reads the clock
  around it; otherwise the provider's table, whose calls then count as the module's time. Lifetimes
  keep the published contract: one forwarding table per provider table and process, made on first
  use and never freed; the handles it returns (sessions, plans, Python objects) wrap the provider's
  and live exactly as long as they do. The kernel of `open_kernel` is the provider's, and its
  functions are not timed: they run in tight loops, where two clock reads per call would distort
  what is measured. A call is charged to the step whose call into the module is in flight on the
  calling thread, else to the step that the `host` argument names or that made the handle, else to
  none. A module in a module host is served the module host's forwarding tables, under the same
  rules. The contract checks keep handing out the providers' tables.
- **Module hosts report.** A module host measures each call into its module and the services it
  used, and sends a timing report (the channel's frame `timing`, within channel protocol 1) just
  before the call's result; the `load` frame says whether to send the per-event detail. A report
  is untrusted input: one that is malformed, comes twice or out of place, or exceeds its bounds is
  dropped, with a debug record, and the call goes on with its module time unknown. On macOS and
  Linux the steady clock is the system's, so the runtime takes a module host's instants as they are
  when the module's span lies within the call's window as it saw it, and otherwise keeps the
  durations, ends the span at the window's end and marks it `clock` `estimated`.
- **Determinism and privacy.** Nothing measured enters an envelope, an output, the message trace,
  the reproducibility section or the fingerprint: they are byte for byte the same with the profile
  and without it. The profile holds process ids, the workflow's identity, the fingerprint, step ids,
  service keys, provider identities and outcomes; no paths, host or user names.
- **Not part of this decision:** OTLP tracing spans and trace context into modules (OQ-33, OQ-24);
  a viewer or a `praenora` command for the profile; timing the kernel's functions (level B of the
  simulation service); timing services other than the three public ones (their time counts as the
  module's); timing inside the contract checks; percentiles in the summary (the profile holds every
  tick); CPU time and memory.

### Builder notes (Proposed)

- **Placement.** The forwarding tables and each instance's timing state are
  `src/runtime/instance/service_timing.{hpp,cpp}`, the timing of one call
  `src/runtime/instance/call_timing.hpp`, the profile's writer
  `src/runtime/io/timing_writer.{hpp,cpp}` (`TimingWriter`), the module host's report
  `src/runtime/isolation/timing_report.{hpp,cpp}` (encoded by the module host, checked and placed
  by the runtime) and the saturating sums `src/runtime/core/saturating.hpp`.
- **The open part.** `Runtime::open()` reads the clock before it validates the configuration and
  hands that instant, and the time until the engine is built, to the engine
  (`EngineSettings::opened`, `open_duration`), which takes the instant as the profile's origin and
  records the open part when it is constructed: the engine cannot measure what comes before it.
- **A lifecycle call's `duration_ns`** is its wait for the library plus the run's thread's window,
  from the end of the wait until the call is back with the engine, rather than the call's own
  duration (from posting it until the module returned) plus the wait: so its parts add up to it,
  and the caller's wake-up after the module returned, which the caller spends too, is in it.
- **`transport` is the whole rest of the window**: the window less the module's own time, which
  holds the bookkeeping before the call is posted and the caller's wake-up after the module
  returned, besides the passage to and from the instance's thread (or the channel and the module
  host's own work). Telling these apart would take more clock reads per call, and all of them are
  the cost of handing a call over. A call that never reached the module (refused, or stopped while
  it waited) has its whole window as `transport` and no `module`.
- **`check` takes the remainder.** An invocation's `check_ns` is its time since the call came back,
  less its validation, so the seven parts add up to the invocation's whole time with nothing left
  over. The metrics and logs of an invocation, recorded once its time is closed, are in the tick's
  `other`.
- **Unknown module time** counts as the window less the services measured during the call, never
  below 0, with `transport` 0: the forwarding tables time the services independently of the
  module's instants, so what is known of them stays known when the module's own time is not.
- **The writer keeps whole lines in a buffer of its own** and hands them to its stream in one write
  followed by a flush: at the end of the start, of every tick and of the run, and whenever more
  than 1 MiB is kept. A standard stream hands its buffer to the operating system when it fills,
  possibly in the middle of a line, which a killed process would leave cut; with whole lines, a
  file cut short ends after a complete one. The 1 MiB bounds what a long tick keeps in memory.
- **Forwarding tables are never freed; a handle's wrapper lives as long as its handle.** A
  service's table lives until the process ends, so a module may keep one in a static; a forwarding
  table freed earlier would break that. Each wrapper holds the provider's handle, the provider's
  table and a shared reference to the timing state of the instance that made it, so a handle used
  after that instance is gone, or by another instance of the library, reaches no freed memory
  (outside a call into a module, a handle whose instance is gone counts nowhere); its close or
  release function frees it. The wrapper is made before the provider is
  called, and one that cannot be made is `RESOURCE_EXHAUSTED` without calling the provider, so no
  provider handle is ever left without a wrapper; a NULL handle is refused by the forwarding table
  itself with `INVALID_ARGUMENT`, as the provider would refuse it.
- **The step's lookup caps** (a name of at most 256 bytes, at most 64 keys besides those of the
  timed services) are shared by the step's lookups in the runtime's process and every timing
  report of its module host. A module can look up any name and a module host's reports are
  untrusted, so the step's map of services stays bounded; with the caps shared, a module host
  cannot pass them by spreading keys over its reports. A module host writes each byte of a name
  that is not UTF-8 as U+FFFD, which counts as the one byte it stands for, so a name counts the
  same in both processes.
- **Counts stop at 2^53 - 1 and times at 2^63 - 1 ns** instead of overflowing. 2^53 - 1 is the
  largest count of the status snapshot's and the run record's schemas, the largest integer every
  JSON implementation reads exactly; a module host's reports may each hold amounts up to those
  limits, and a signed overflow would be undefined behaviour.
- **Events per call** are capped at 4096 (service calls and lookups together); beyond them they are
  counted in the `module` span's `dropped`. A timing report has a limit of 1 MiB, like every frame
  kind the module host sends; the module host leaves out the events that would not fit and counts
  them as dropped, so that a report never breaks the channel's protocol.
- **The `timing` frame's members.** Besides the call's `module` (its instants), `services`,
  `events` and `dropped`, it carries `between`: what the module used between its calls since the
  module host's last report, kept apart from the call's so that it joins the step's totals and no
  call's `services_ns`. An event is `[name, service, start_ns, end_ns, other_thread, provided]`:
  the last two are the profile's `thread` `other` and a lookup's `provided`. `module` is null when
  the module host refused the call without calling the module, which the runtime tells apart from a
  missing report. Every member is always written and no other is allowed, so a report is checked
  strictly; one whose module span is longer than the call's window is dropped, since no clock can
  give it.
- **Use between calls joins the step's totals** at the end of each tick and at the teardown in the
  runtime's process (one take under the timing state's lock per tick, not per call), and with the
  next call's report in a module host.
- **The performance probe** takes `--trace-timings`, which gives its run an output directory in the
  probe's scratch directory and writes the profile there, and its report says `timings`, `true` or
  `false`; the perf test `perf.timings` runs it with validation `strict` in the runtime's process,
  on every platform, so that beside `perf.validation_strict` it shows what the profile costs
  within the ticks. Their durations then hold the formatting of each tick's spans into the
  writer's buffer and a line of the workflow's output per tick, which the profile's output
  directory brings; not the tick's own span or the write of the profile's lines of the tick,
  which the engine makes after it has measured the tick, nor the profile's start and end.
  Like the other perf tests, it fails only when the probe fails or prints no report.

## Alternatives considered

- **A JSON Lines file of the project's own, with a schema and a summary command.** It fits the
  conventions of `trace/messages.jsonl`, but gives no timeline without building a viewer.
- **OTLP tracing spans.** They need a collector rather than a file, and are OQ-33.
- **Providers timing themselves and reporting through their host.** Every provider and the
  provider interface would change, and a third-party provider could not be relied on to report.
- **No service timing.** The module's time would hide the service's, which for a simulation module
  is most of it.
- **Wrapping the kernel's functions.** They are called in tight loops; two clock reads per call
  would distort what they measure.
- **Measuring only with the profile on.** The run record, the status and the metrics would then
  never say where a run's time went; the summary costs a few clock reads per call.

## Consequences

Easier: every run's status, run record and metrics say where its time went, per step and per
tick; a slow run's profile opens as a timeline in Perfetto, its trace processor answers SQL over
it, and plain JSON tools read it; a step's time in a module host is split into the module's own
and the channel's; a simulation or Python step's services are told apart from its own code.

Harder: every call reads the steady clock a few more times, and every call through a public
service's functions twice more; a module's calls through a timed service go through one more
function; the profile, which holds instants and process ids, differs from run to run and is never
compared byte for byte. Consumers of `praenora.workflow.tick.duration` read a summary instead of a
gauge (nothing outside this repository reads it yet).

Open: tracing spans and trace context into modules (OQ-33, OQ-24); timing the kernel's functions;
services other than the three public ones; the contract checks; process isolation and so module
hosts' reports on Windows (OQ-31).

## References

- [observability.md](../specs/observability.md): the metrics, the status snapshot, the OTLP and
  Prometheus mappings and the timing profile
- [runtime-services.md](../specs/runtime-services.md#timing): the forwarding tables
- [process-isolation.md](../specs/process-isolation.md#timing-reports): the module host's timing
  reports
- [reproducibility.md](../specs/reproducibility.md), [configuration.md](../configuration.md),
  [user-guide.md](../user-guide.md#profiling-a-slow-run)
- [ADR-0015](ADR-0015-observability.md): observability;
  [ADR-0043](ADR-0043-otlp-export-of-metrics-and-logs.md): the OTLP export and the Prometheus text;
  [ADR-0037](ADR-0037-process-isolation-of-module-instances.md): process isolation;
  [ADR-0021](ADR-0021-runtime-services-through-host-api.md) and
  [ADR-0026](ADR-0026-runtime-service-providers.md): runtime services and their providers
- [docs/open-questions.md](../open-questions.md) (OQ-24, OQ-31, OQ-33)
- [Trace Event Format](https://docs.google.com/document/d/1CvAClvFfyA5R-PhYUmn5OOQtYMH4h6I0nSsKchNAySU/),
  [Perfetto](https://perfetto.dev/docs/)
