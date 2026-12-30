# Observability

- **Version:** runtime 0.4.1; document format `status-snapshot` 0.1.0
- **Status:** Normative, MVP. Proposed ([ADR-0015](../adr/ADR-0015-observability.md)).
- **Requirement keywords:** MUST, MUST NOT, SHOULD, SHOULD NOT and MAY are used as described in
  [RFC 2119](https://www.rfc-editor.org/rfc/rfc2119).

The runtime reports what a run is doing through structured logs, in-process metrics, status
snapshots with a health value, an optional status file that other processes can read, an optional
message trace, and an optional [timing profile](#timing-profile) of where the run's time went
([ADR-0046](../adr/ADR-0046-timing-profile-of-a-run.md)). Logs and metrics follow the names of
the OpenTelemetry log data model and metric conventions, and the runtime can export both to an
OpenTelemetry collector over OTLP/HTTP with the JSON encoding ([OTLP export](#otlp-export));
tracing spans are not exported. Everything here is available from C++, the CLI and Python.

## Logs

The runtime logs through spdlog loggers of its own. It never registers them in spdlog's global
registry and never changes spdlog's default logger, so an application that uses spdlog itself is
unaffected.

| Logger | What it records | Events |
|---|---|---|
| `praenora.runtime` | The `Runtime`. | `runtime.ready` (module and provider search paths, number of modules, providers and catalog entries: `praenora.module_search_paths`, `praenora.provider_search_paths`, `praenora.modules`, `praenora.providers`, `praenora.catalog_entries`); the OTLP export's `telemetry.setting_ignored` (warn, with `praenora.variable` and `praenora.reason`) and `telemetry.export_failed` (warn, with `praenora.signal`, `praenora.failures` and `praenora.reason`) ([OTLP export](#otlp-export)) |
| `praenora.engine` | A run. | `run.started` (with `praenora.workflow`, `name@version`), `step.ready`, `invocation.completed`, `tick.completed` (with `praenora.logical_time`), `run.completed`, `run.stopped`, `run.failed` (with `praenora.code`, the name of the error code, unless the run failed while it was being ended), `run.output_failed`, `trace.skipped` (warn: a message trace or a timing profile asked for, which a run without an output directory does not write; with `praenora.trace`, `messages` or `timings`), `trace.failed` (warn: the [timing profile](#timing-profile) could not be written and ends there; with `praenora.trace` `timings`), `run.work_directory_left` (warn: the private temporary directory that held the steps' work directories of a run without an output directory could not be removed completely, and what is left stays; with `praenora.path`, that directory; [protocol.md](protocol.md#create-document)), `teardown.finalize_failed`, `teardown.destroy_failed` (a `destroy` that did not return within its deadline plus the cancellation grace, or whose module host crashed), `teardown.skipped` (an instance left as it is: kept, or gone with the module host that a stop ended before it took a call; with `praenora.state`, the instance's state) |
| `module.<step>` | The messages a step's module logs through the host API, and events about the step's instance. | `call.deadline`, `instance.unresponsive`, `call.refused`, `call.failed`, `library.refused` (a call not made: an abandoned call may still be running in the library), `instance.kept` (an instance kept because its `finalize` or `destroy` was refused), `service.lookup`, `service.untimed` (debug, once per step and service: a provider table of `praenora.simulation@0`, `praenora.model-conversion@0`, `praenora.python@0`, `praenora.sim-core@0` or `praenora.array-store@0` handed out as it is, because its header is not the one this runtime was built with, so that its calls count as the module's own time; [runtime-services.md](runtime-services.md#timing)); for an instance in a module host ([process-isolation.md](process-isolation.md)), with the attributes `praenora.module` and `praenora.pid`: `module_host.started` (debug), `module_host.exited` (debug), `module_host.terminated` (warn: killed after a call that never returned, after it did not exit when asked, when a stop came during its start, its load or the write of a call, or when it broke the channel's protocol while it was being ended), `module_host.crashed` (error: how it ended, or how it broke the channel's protocol), `module_host.directory_left` (warn: its temporary directory, under the restricted sandbox profile, could not be removed, and is left), `module_host.timing_dropped` (debug: a call's timing report that was not one, came twice, after its result or for no call in flight, or did not fit the call's window, dropped, the call's module time unknown), `module_host.timing_missing` (debug: a call answered without its timing report, its module time unknown; [process-isolation.md](process-isolation.md#timing-reports)); for a module host that shares compiled models ([process-isolation.md](process-isolation.md#shared-compiled-models)), with the attributes `praenora.module`, `praenora.pid`, `praenora.provider` and `praenora.key`: `compiled_models.hit` (debug, with `praenora.size`), `compiled_models.miss` (debug), `compiled_models.saved` (debug, with `praenora.size` and `praenora.evicted`), `compiled_models.refused` (debug: over a limit, with `praenora.key_size` and `praenora.size`) |
| `module.check` | Module messages during the contract checks, and events about the checks' instances. | the events of `module.<step>` |
| `provider.<name>` | The messages a service provider logs through its host, with the attribute `praenora.provider` (`name@version`), and events about it, in the logs of the run (or, for `validate --load` and the contract checks, of the `Runtime`) that loaded it last ([runtime-services.md](runtime-services.md#loading)); from a provider in a step's module host too, with the same attributes ([process-isolation.md](process-isolation.md#service-providers)). | `provider.loaded` (once per process, a module host's included, with `praenora.library_sha256`) |

Records go to standard error, without colors, unless `RuntimeOptions::logging.to_stderr` is false;
and, when a log file is set, also to that file, which is appended to, created with its parent
directories and written in binary mode. Every record is flushed at once, so the log survives a crash
inside a module.

### Formats

`text` (the default) writes one line per record:

```text
<timestamp> <LEVEL, padded to 5> <logger> [<key>=<value> ...] <message>
2026-11-11T16:59:35.006413000Z DEBUG praenora.engine [praenora.run.fingerprint=4664e72704c1c728dea594dfc214e4494d51a852d79e2bb36d6ba61a098ec918 praenora.event=invocation.completed praenora.tick=0 praenora.step=estimate praenora.module=example-estimator@0.1.0 praenora.duration_ns=232375] invocation completed
```

Attribute values consisting only of `A-Z a-z 0-9 . _ : / @ + -` are written as they are, and other
values as JSON; without attributes the brackets are left out.

`json` writes one JSON object per line, with the field names of the OpenTelemetry log data model:
`{"timestamp", "severity_text", "severity_number", "body", "attributes"}`, where `attributes` starts
with `logger`. Bytes that are not UTF-8 are replaced.

| Level | `severity_text` | `severity_number` |
|---|---|---:|
| `trace` | `TRACE` | 1 |
| `debug` | `DEBUG` | 5 |
| `info` | `INFO` | 9 |
| `warn` | `WARN` | 13 |
| `error` | `ERROR` | 17 |
| `critical` | `CRITICAL` | 21 |

The level `off` records nothing. Timestamps are RFC 3339 UTC with nine fractional digits. Every
attribute key that the runtime writes carries the prefix `praenora.`
([ADR-0043](../adr/ADR-0043-otlp-export-of-metrics-and-logs.md)). Common attributes are
`praenora.run.fingerprint` (every record of a run), `praenora.event`, `praenora.tick`,
`praenora.step`, `praenora.module` (`name@version`) and `praenora.duration_ns`; the others are
named with their events above. The attribute name `logger`, the logger's name, is reserved and has
no prefix. A provider's records that a module host passes on keep the keys they were logged with
there ([process-isolation.md](process-isolation.md#service-providers)).

### Settings

Each logging setting is resolved on its own, from the first source that sets it:

| Setting | Sources, in order |
|---|---|
| Level | The run's option (`--log-level`, `WorkflowOptions::log_level`); `PRAENORA_LOG_LEVEL`; the configuration's `observability.log_level`; `RuntimeOptions::logging.level` (default `info`). |
| Format | The run's option (`--log-format`, `WorkflowOptions::log_format`); `PRAENORA_LOG_FORMAT`; `observability.log_format`; `RuntimeOptions::logging.format` (default `text`). |
| File | The run's option (`--log-file`, `WorkflowOptions::log_file`, where an empty value means none); `observability.log_file`; `RuntimeOptions::logging.file` (default none). |

- The environment variables are read once, when the `Runtime` is constructed, and only when
  `RuntimeOptions::use_environment` is set. An empty variable counts as unset; an invalid value is
  `CONFIG_INVALID`. In documents and the environment, level and format names are lower case.
- A step's `log_level` in the configuration sets the level of that step's module logger, whatever
  the run's level: it can make one module quieter or more verbose than the rest.
- A run's log file MUST NOT lie at or under a file or directory that the run's output directory
  manages (`CONFIG_INVALID`), because an overwrite would remove it
  ([reproducibility.md](reproducibility.md#output-files)).
- Logging never affects the run fingerprint.

## Metrics

Each run keeps an in-process metrics registry:

- per step: the module, the state, invocation counts by outcome (`succeeded`, `failed`, `timed_out`,
  `cancelled`; an unresponsive call counts as `timed_out`, a crashed one as `failed`), the last,
  total, minimum, maximum and
  mean invocation durations, the times of the last invocation and the last success, and the last
  error. An invoke that never reached the module is not an invocation: one refused because an
  abandoned call may still be running in its library is only the step's last error, and one stopped
  while it waited for its turn at the library is not counted at all
  ([threading-and-ownership.md](threading-and-ownership.md#concurrency-across-instances)). Beside
  them, where the time went: the invocations' time by part, the duration of each lifecycle call
  made, the time to load the module and what the step used of each service (all of it is in the
  step's `timings` of the [status snapshot](#status-snapshot));
- per workflow: the state, the start time, the uptime (on the steady clock, frozen when the run
  ends), the ticks completed, the current tick and its logical time, the ticks' durations (the
  last, the total, the minimum and the maximum), the last error and, as for a step, where the time
  went: the ticks' time by part, and the time to start and to tear down.

`Workflow::metrics_json()` (Python `Workflow.metrics()`) exports them as points named in
OpenTelemetry style, every attribute key with the prefix `praenora.`,
`{"metrics": [{"name", "unit", "kind", "attributes", "value" | "summary"}, ...]}`:

| Name | Kind | Unit | Attributes | Value |
|---|---|---|---|---|
| `praenora.step.invocations` | counter | `{invocation}` | `praenora.step`, `praenora.module`, `praenora.outcome` | The step's invocations with that outcome; one point per outcome, zeros included. |
| `praenora.step.invocation.duration` | summary | `ns` | `praenora.step`, `praenora.module` | `{count, sum, min, max, last}`. |
| `praenora.step.invocation.time` | counter | `ns` | `praenora.step`, `praenora.module`, `praenora.part` (`prepare`, `library_wait`, `transport`, `module`, `services`, `check`, `validation`) | The part's total over the invocations; one point per part, zeros included. |
| `praenora.step.call.duration` | gauge | `ns` | `praenora.step`, `praenora.module`, `praenora.call` (`create`, `initialize`, `finalize`, `destroy`) | The call's duration; one point per call made, none for a call not made yet. |
| `praenora.step.load.duration` | gauge | `ns` | `praenora.step`, `praenora.module` | The time to load the step's module; no point until measured. |
| `praenora.step.service.calls` | counter | `{call}` | `praenora.step`, `praenora.module`, `praenora.service` (`name@major`) | The calls through the service's functions; one point per service in the step's `timings.services`, in the order of the keys. |
| `praenora.step.service.time` | counter | `ns` | `praenora.step`, `praenora.module`, `praenora.service` | The time of those calls; one point per service, as `praenora.step.service.calls` has. |
| `praenora.workflow.ticks` | counter | `{tick}` | `praenora.workflow` (`name@version`) | The ticks completed. |
| `praenora.workflow.tick.duration` | summary | `ns` | `praenora.workflow` | `{count, sum, min, max, last}` over the ticks: `count` is the ticks completed, and all five are 0 before the first tick. |
| `praenora.workflow.uptime` | gauge | `ns` | `praenora.workflow` | The uptime. |
| `praenora.workflow.tick.time` | counter | `ns` | `praenora.workflow`, `praenora.part` (`inputs`, `steps`, `outputs`, `other`) | The part's total over the ticks; one point per part, zeros included. |
| `praenora.workflow.start.duration` | gauge | `ns` | `praenora.workflow` | The time to start the run; no point until measured. |
| `praenora.workflow.teardown.duration` | gauge | `ns` | `praenora.workflow` | The time to tear the run down; no point until measured. |

The points come in this order: per step, in schedule order, the invocation counters, the duration
summary, the time by part, the calls, the load and the services; then the workflow's, in the order
of the table. The snapshot's `open_ns` and `providers_ns` are in no point.

## Status snapshot

A status snapshot (`kind: status-snapshot`,
[`status-snapshot.0.1.schema.json`](../../spec/schemas/status-snapshot.0.1.schema.json)) is a
consistent copy of the metrics at one moment. `Workflow::status()` and `status_json()` (Python
`Workflow.status()`) return one, and the status file holds one. A snapshot is taken under a mutex
from a copy of the metrics, so it never waits for a module call.

| Field | Content |
|---|---|
| `kind`, `format_version` | `status-snapshot`, `0.1.0`. |
| `generated_at` | When the snapshot was taken. |
| `runtime_version`, `pid` | The runtime's version and the process id. |
| `workflow` | `name`, `version`, `fingerprint`, `state`, `health`, `started_at`, `uptime_ns`, `ticks_completed`, `current_tick` (the last completed tick), `logical_time`, `last_tick_duration_ns`, `total_tick_duration_ns`, `min_tick_duration_ns`, `max_tick_duration_ns`, `mean_tick_duration_ns`, `timings`, `last_error`. |
| `steps[]` | Per step, in schedule order: `step`, `module_name`, `module_version`, `state`, `invocations`, `succeeded`, `failed`, `timed_out`, `cancelled`, `last_duration_ns`, `total_duration_ns`, `min_duration_ns`, `max_duration_ns`, `mean_duration_ns`, `last_invocation_at`, `last_success_at`, `timings`, `last_error`. |

- Durations are integers of nanoseconds on the steady clock, never below 0 (a negative duration
  counts as 0), and `mean_tick_duration_ns` is a number. The four tick statistics
  (`total_tick_duration_ns`, `min_tick_duration_ns`, `max_tick_duration_ns` and
  `mean_tick_duration_ns`) are over the ticks completed and are 0 before the first tick, as the
  step's own statistics are; `last_tick_duration_ns` is the last tick's.
- The workflow's `timings` is `{open_ns, start_ns, providers_ns, teardown_ns, tick_inputs_ns,
  tick_steps_ns, tick_outputs_ns, tick_other_ns}`. `open_ns` is the time to open the workflow
  (reading and validating the configuration, discovery, the digests and the fingerprint, until the
  run's engine is built), `start_ns` the whole start (the output directory, the providers, and
  every step's load, create and initialize, until the run is ready, or until it ends while it
  starts), `providers_ns` the part of the start that loaded the providers in the process, and
  `teardown_ns` the whole teardown (finalize and destroy of every step, and the module hosts'
  exits); each is null until measured. The last four are totals over the ticks: reading the
  workflow's inputs and making and validating their envelopes (`tick_inputs_ns`), the steps'
  invocations, the sum of their whole times (`tick_steps_ns`), recording the workflow's outputs
  and flushing the output files and the message trace (`tick_outputs_ns`) and what is left of each
  tick's duration, never below 0 (`tick_other_ns`: the tick's bookkeeping, among it the metrics
  and logs of each invocation once its time is measured).
- A step's `timings` is `{load_ns, calls, invocations, services}`. `load_ns` is the time to load the
  step's module (below), null until measured. `calls` is `{create, initialize, finalize, destroy}`,
  each null until that call is made, then `{outcome, duration_ns, library_wait_ns, transport_ns,
  module_ns, services_ns}`: `outcome` is `succeeded`, `failed`, `timed_out`, `cancelled`,
  `unresponsive`, `refused` or `crashed`, and `duration_ns` is the whole time the caller spent on
  the call, with the wait for the library's gate. `invocations` is `{prepare_ns, library_wait_ns,
  transport_ns, module_ns, services_ns, check_ns, validation_ns}`, the invocations' time by part
  added up over the run (all 0 before the first), every invocation that is counted included,
  whatever its outcome. The parts of one invocation add up to its whole time on the run's thread:
  `prepare_ns` gathers the step's inputs, builds the invocation document and writes the message
  trace's `in` records, until the call comes to the library's gate; `library_wait_ns` is the wait
  for the library's gate
  ([threading-and-ownership.md](threading-and-ownership.md#concurrency-across-instances)), next to
  nothing when it was free; `transport_ns` is the hand-off to the instance's thread and back, as the
  run's thread sees it: the time from the end of the wait until the call is back with the engine,
  less the module's own time (so the bookkeeping before the call is posted and the caller's wake-up
  after the module returned are in it, besides the passage to and from the instance's thread);
  `module_ns` is the module's own time, inside its function, less `services_ns`, never below 0;
  `services_ns` is the time inside the services' functions during the call; `validation_ns` is the
  validation of the outputs' data against their message types and of their envelopes against
  `pmp-envelope`, 0 with validation `off`; and `check_ns` is the rest, from the call's return to the
  engine: reading and checking the result, building the output envelopes, writing the message
  trace's `out` and lookup records and routing the messages. Where the module's own time is unknown,
  the whole time from the end of the wait until the call is back counts as `module_ns` (less
  `services_ns`) and `transport_ns` is 0: an unresponsive call, a crashed or killed module host,
  and a call into a module host whose timing report was missing or dropped. A call into a module
  host takes the module's own time and its services from the module host's report
  ([process-isolation.md](process-isolation.md#timing-reports)); its `transport_ns` holds the
  channel both ways and the module host's own work too. `services_ns` of a call is the time inside
  the forwarding tables' functions ([runtime-services.md](runtime-services.md#timing)) during the
  call: what the module's calls through them took while the call was in flight, from any thread of
  the module, until the call returned to the instance (or was abandoned); in a module host, those it
  measured until the call returned there. The call's lookups through `get_service` are not in it:
  their time stays in `module_ns`, and each service's `lookups` and `lookup_ns` below count them.
  A forwarded call's time leaves out the forwarded calls and the `get_service` lookups made inside
  it on the same thread (a Python module's `praenora.python.call` that calls
  `praenora.sim-core.simulate`), so that their time counts once: each service's `total_ns` holds its
  own time, the calls are counted as they are, and the timing profile's spans keep their whole
  durations, nested.
  The invocation's duration above (from posting the call to the instance's thread until the module
  returned) is not one of the parts. A lifecycle call's parts have the same meaning and add up to
  its `duration_ns`, the wait and the time after it until the call is back (which holds the call's
  duration from posting it until the module returned); a call that was refused, or stopped while it
  waited for its library, has the wait and, as its `transport_ns`, the time until its refusal is
  back with the engine (the module is not called). `load_ns` is the time to load the module's
  library in the runtime's process (near 0 when another step loaded it already), or to start the
  step's module host until it has loaded its providers and the module. `services` maps the service
  keys (`<name>@<major>`, sorted) to `{calls, total_ns, lookups, lookup_ns}`: the calls through the
  service's forwarding table and their own time (less the calls and lookups made inside them on the
  same thread, as for `services_ns` above), and the lookups of the service through the host API's
  `get_service` and their time, over the whole run, calls and lookups made between the calls into
  the module (from its own threads, or by a call that never returned) included, which are in no
  call's `services_ns` (they join the step's totals at the end of each tick and at the teardown). It
  lists, from the start, every service of the step's of the five timed kinds
  (`praenora.simulation@0`, `praenora.model-conversion@0`, `praenora.python@0`,
  `praenora.sim-core@0` and `praenora.array-store@0`) that resolved for the run, at zero until
  used, and every other key the module looked up, as it asked for it (a name of at most 256 bytes;
  at most 64 such keys per step, beyond which a lookup of a new key is not counted); so it is an
  empty object only for a step that has none of those services and looked nothing up. A step in a
  module host counts them as one in the runtime's process does, from the module host's reports,
  under the same caps across all of them
  ([process-isolation.md](process-isolation.md#timing-reports)): what its module used
  between its calls joins the step's totals with the next call's report, and what it used after its
  last report (after its `destroy`), or during a call that crashed its module host or was killed,
  is not counted. The totals stop at 2^63 - 1 ns and 2^53 - 1 calls or lookups instead of
  overflowing, which only a module host's reports can reach. Every key is always written.
- Workflow states: `created`, `starting`, `ready`, `running`, `stopping`, `completed`, `stopped`,
  `failed`. `stopping` is shown only while a stop or a failure winds the run down.
- Step states are the instance states of the [module ABI](module-abi.md#lifecycle), `busy` during
  each call; a step whose call failed is shown as `failed` from then on. A step whose module host
  crashed ([process-isolation.md](process-isolation.md#crashes)) is `crashed`, for good.
- An error record is `{code, name, message, tick, at, cause, location, details}`. `cause` is the
  module's error document (one that is not a JSON object is kept as `{"text": ...}`), or null.
  `location` and `details` are those of the error, as `praenora::Error` and the CLI's error
  document hold them: `location` has the parts that are set (`file`, `line`, `column`, `pointer`;
  a column only with a line), or is null when none is, and `details` is the error's details object
  (for a run failure the `step`, `module`, `phase`, `tick`, `cause` and `diagnostics` of
  [error-taxonomy.md](error-taxonomy.md#how-errors-are-reported), and for a step's last error from
  the teardown its `phase`, `finalize` or `destroy`, beside those of its code), or null when it has
  none (text that is not a JSON object is kept as `{"text": ...}`). Every key is always written. A
  record that does not come from an error, such as `RUN_STOPPED`, has a null `location` and null
  `details`. A step's last error stays until a later error replaces it; a stop sets no error.
- A snapshot's error records come in two path forms (`praenora::PathForm`). In the form
  `absolute` they hold absolute paths: those of the snapshots that stay in the process
  (`Workflow::status()`, `status_json()`, `status_json(PathForm::absolute)`,
  `StatusSnapshot::to_json()`, Python `Workflow.status()` and
  `Workflow.status(path_form="absolute")`). In the form `placeholders` they name the directories
  the run knows by placeholders ([below](#known-directories-in-the-files-of-a-run)), as those of
  the status file and of the run record do. `Workflow::status_json(PathForm::placeholders)`
  (Python `Workflow.status(path_form="placeholders")`) gives a snapshot in this form, made by the
  code that writes the status file: a status file written at the same moment holds the same
  document. Python refuses another name with `INVALID_ARGUMENT`.
- Instants are RFC 3339 strings, and an unset instant is `null` (except `generated_at`, which is
  always set). The document is compact JSON.

### Known directories in the files of a run

The status file and the run record ([reproducibility.md](reproducibility.md#run-record)) are
written for others to read. In their error records, every directory that the run knows is named by
a placeholder, so they name neither the machine's directories nor, through the home directory, the
user. What stays in the process (the thrown `praenora::Error`, `RunSummary`, the snapshots above
in the form `absolute`, the CLI's error output and the logs) keeps absolute paths.

| Placeholder | Directory |
|---|---|
| `<output>` | The run's output directory. |
| `<configuration>` | The directory of the configuration file. |
| `<modules:ORIGIN:INDEX>`, `<modules:installation>` | A module search path of the run, named as the run record's `execution.manifests` names it ([reproducibility.md](reproducibility.md#where-a-manifest-was-found)): ORIGIN `caller`, `configuration` or `environment` and INDEX its position among the non-empty entries of its origin, or the installation's directory. |
| `<providers:ORIGIN:INDEX>`, `<providers:installation>` | A provider search path, named the same way. |
| `<home>` | The user's home directory: `HOME` (when it is unset or empty, the user's entry in the password database) on POSIX systems, `USERPROFILE` on Windows. |

- The directories are fixed when the workflow is opened. Each matches in its lexical, normalized
  form, without a trailing separator, and in its form with symbolic links resolved (on macOS
  `/var/folders/...` and `/private/var/folders/...`); both give its placeholder. A root directory
  (`/`, `C:\`) and an empty or relative path are never matched, so a home directory that is unset,
  empty, relative or a root is skipped.
- A directory is replaced, and the rest of the path kept (`<output>/run-record.json`,
  `<modules:caller:0>/fx-echo/fx-echo.pmm.json`, `<home>/data/x.csv`), only where it is a whole
  path: preceded by the start of the string or by a character that does not continue a path
  segment, and followed by the end of the string, a separator, a character that does not continue
  a path segment, or a run of `.` that is followed by the end of the string or by a character that
  neither continues a segment nor is a separator, as at the end of a sentence. ASCII letters and
  digits, `.`, `_`, `-`, `~`, bytes outside ASCII and separators continue a segment; every other
  character does not, among them quotes, whitespace, `(`, `)`, `,`, `:`, `;`, `=`, `[` and `]`.
  So `/out` is replaced in `'/out/x'` and in `written to /out.`, but not in `/out2`, `/out-old`,
  `/out.d`, `/out./x`, `/out...x` or `/a/out`.
- On macOS, a directory that directly follows `/System/Volumes/Preboot/Cryptexes/<one segment>`,
  that prefix itself beginning at such a boundary, is replaced too, and the prefix is kept: dyld
  (macOS 13 and later) names a library it could not open a second time behind the OS cryptex's
  prefix, as in `'/System/Volumes/Preboot/Cryptexes/OS<modules:caller:0>/fx/lib.dylib' (no such
  file)`.
- Where several directories match at one place, the longest wins (an output directory in the home
  directory gives `<output>`). Of the placeholders of one directory, the first in the table's order
  wins, the search paths in search order.
- A string is scanned from left to right, and replaced text is never scanned again.
- On Windows `/` and `\` are both separators, either matching the other, and letters are compared
  without regard to ASCII case.
- Directories are replaced in the parts of an error record that can name files: its `message`,
  the `file` of its `location`, and every string of its `details` and of its `cause`, however
  deeply nested. Its `name`, `code`, `tick` and `at` and the `pointer` of its `location` (a JSON
  pointer, which can read like a path under a directory at the root, as `/library/path` does
  under a search path `/library`) are left as they are, and so are object keys and values that are
  not strings. Nothing outside the error records changes.
- The diagnostics of the validation that opened a run (`Workflow::diagnostics()`, warnings and
  notes) stay in the process with absolute paths, and the tool prints them so. As a document for
  others to read, `Workflow::diagnostics_json(PathForm::placeholders)`, which the control API
  answers ([control-api.md](control-api.md#the-diagnostics-of-a-run)), each diagnostic names the
  directories by the same placeholders in the same parts: its `message`, the `file` of its
  `location` and every string of its `details`; `diagnostics_json(PathForm::absolute)` is
  `diagnostics().to_json()`.
- This is best effort: a path under none of these directories is written as it is, for example a
  data file under `/scratch/<user>` or a user name that a module writes into its error document.
  The boundary rules have two edges: a directory whose name extends a known one by a character
  that does not continue a segment and more is taken for the known one (`/runs/out (old)` gives
  `<output> (old)` for the output directory `/runs/out`), and so is a directory literally named
  like a known one followed by dots, at the end of a text or before a character that ends a path
  (a quote, a space, a parenthesis): `/runs/out.` gives `<output>.`.

## Health

The workflow's `health` is decided by the first rule that applies:

| Health | Rule |
|---|---|
| `unhealthy` | The run failed, or an instance is `failed`, `unresponsive` or `crashed`. |
| `unknown` | The run has not started (states `created` and `starting`). |
| `degraded` | A timeout, a cancellation or a failure was counted; or the run is `stopping` or `stopped`; or the workflow has a last error, for example a status file that could not be written. |
| `healthy` | Otherwise. |

These rules are provisional (OQ-23).

## Status file

When the configuration's `observability.status_file` or the run's option names a file (the run's
`--status-file`, `WorkflowOptions::status_file` or Python `status_file`, which wins over the
configuration and, when empty, means none, as for the log file), a writer keeps a status snapshot
there for other processes:

- It writes the file when the run is opened, then, on a background thread named `praenora:status`,
  after every change of the workflow state and every `status_interval` after the previous write
  (only on changes when the interval is 0), and once more when the run is closed.
- Each write replaces the file atomically: it writes `<file>.tmp-<pid>-<n>` and renames it over the
  file, so a reader never sees a partial document. The data is not flushed to the disk.
- A failed write never stops the run: it becomes the workflow's last error (`IO_ERROR`), which makes
  the health `degraded`, and the writer keeps going.
- Its error records name the run's directories by placeholders
  ([above](#known-directories-in-the-files-of-a-run)), so they differ from those of
  `Workflow::status_json()`, which keep absolute paths;
  `Workflow::status_json(PathForm::placeholders)` gives the file's form.
- `praenora status <file> [--json]` and `Runtime::read_status_file()` read it; a file of another kind
  is `DOCUMENT_KIND_MISMATCH`. Over the network, the control API answers a run's status in the
  file's form, `GET /v0/runs/{id}` ([control-api.md](control-api.md)).

## OTLP export

The runtime exports its metrics and log records to an OpenTelemetry collector over OTLP/HTTP with
the JSON encoding, when an endpoint is configured; without one, nothing is exported (there is no
default endpoint). The exporter is the runtime's own (no OpenTelemetry SDK)
([ADR-0043](../adr/ADR-0043-otlp-export-of-metrics-and-logs.md), Accepted). Tracing
spans are not exported (OQ-33, [open-questions.md](../open-questions.md)).

### Settings

`RuntimeOptions::telemetry` (`TelemetryOptions`, C++ only) sets `metrics_endpoint` and
`logs_endpoint` (full URLs such as `http://127.0.0.1:4318/v1/metrics`; empty: none), `headers`
(sent with every export), `service_name` (default `praenora-runtime`), `resource_attributes`,
`metric_export_interval_ms` (default 60000) and `export_timeout_ms` (default 10000). With
`RuntimeOptions::use_environment`, the `Runtime` constructor reads these variables once and puts
them over the options; the CLI and Python configure the export through them only:

| Variable | Effect |
|---|---|
| `OTEL_SDK_DISABLED` | `true` (in any case): nothing is exported, and no other variable is read. |
| `OTEL_EXPORTER_OTLP_ENDPOINT` | A base URL: metrics go to `<base>/v1/metrics`, logs to `<base>/v1/logs` (one `/` between). |
| `OTEL_EXPORTER_OTLP_METRICS_ENDPOINT`, `OTEL_EXPORTER_OTLP_LOGS_ENDPOINT` | That signal's URL, as it is; it wins over the base URL. |
| `OTEL_EXPORTER_OTLP_PROTOCOL`, `OTEL_EXPORTER_OTLP_METRICS_PROTOCOL`, `OTEL_EXPORTER_OTLP_LOGS_PROTOCOL` | `http/json` only. |
| `OTEL_EXPORTER_OTLP_HEADERS`, `OTEL_EXPORTER_OTLP_METRICS_HEADERS`, `OTEL_EXPORTER_OTLP_LOGS_HEADERS` | `k=v,k=v`, values percent-decoded; a signal's list replaces the general one, which replaces `TelemetryOptions::headers`. |
| `OTEL_EXPORTER_OTLP_TIMEOUT`, `OTEL_EXPORTER_OTLP_METRICS_TIMEOUT`, `OTEL_EXPORTER_OTLP_LOGS_TIMEOUT` | Milliseconds, 1 to 2147483647. |
| `OTEL_METRICS_EXPORTER`, `OTEL_LOGS_EXPORTER` | `otlp` (the default) or `none`, which exports nothing of that signal. |
| `OTEL_METRIC_EXPORT_INTERVAL` | Milliseconds, 100 to 2147483647. |
| `OTEL_SERVICE_NAME`, `OTEL_RESOURCE_ATTRIBUTES` | The resource (`k=v,k=v`, percent-decoded); `OTEL_SERVICE_NAME` wins over a `service.name` in the attributes, which wins over `TelemetryOptions::service_name`. |

- An endpoint MUST be `http://<host>[:<port>][/<path>]`: a host name (letters, digits, `-` and
  `.`), an IPv4 address or an IPv6 address in brackets, a port from 1 to 65535 (default 80), and a
  path of printable ASCII characters. `https`, another scheme, credentials, a query or a fragment
  are refused.
- Unlike a `PRAENORA_*` variable, an `OTEL_*` value that is invalid or unsupported never throws, as
  OpenTelemetry's specification of its environment variables asks: it is ignored with a warning,
  event `telemetry.setting_ignored` (warn, on `praenora.runtime`, with `praenora.variable`, the
  variable's or option's name such as `TelemetryOptions::metrics_endpoint`, and
  `praenora.reason`), which never repeats the value. The same holds for the values of
  `TelemetryOptions`. An empty variable counts as unset; enumerated values are compared in any
  case.
- Each setting comes from the first source that sets it. A refused endpoint or protocol leaves its
  signal without an export (it does not fall back to a source below it); any other refused value
  falls back to the next source, or to the default.

### Resource and identity

- The resource's attributes are `service.name`, `service.version` (the runtime's version),
  `service.instance.id` (a random UUID v4 drawn once per `Runtime` from `std::random_device`,
  unless the configured attributes set one: the only random value the runtime draws outside the
  run seed, and never part of outputs, run records, snapshots or fingerprints), `process.pid`
  (the runtime's process; an integer), then the configured attributes. Nothing names the host or
  the user unless the configured attributes do.
- The instrumentation scope of a log record is its logger's name (`praenora.engine`,
  `module.<step>`, ...; the attribute `logger` of the text and JSON lines is not repeated), that of
  the metrics `praenora.runtime`; each scope's version is the runtime's.
- Every metric point and log record of a run carries `praenora.run.number` (its workflow's
  `run_number()`) and `praenora.run.fingerprint` after its own attributes (a record that has its
  own `praenora.run.fingerprint` keeps it, once). The `Runtime`'s own records carry neither.

### Lifetime

- One exporter per `Runtime`, in the state that copies of the `Runtime` and its workflows share:
  it is created by the `Runtime` constructor when a signal has an endpoint, and lives until the
  last copy and the last workflow are gone. It has one thread, `praenora:otlp`.
- The module host never creates one: it constructs no `Runtime`. The records that a module host
  passes on are exported by the runtime's process, so every record of a run, a step's in a module
  host included, carries the runtime's `process.pid`.
- When it is destroyed, the exporter sends what is left, the metrics of the finished runs and of
  those still open and every queued record, each signal in one request, with one attempt and no
  wait between attempts, all of it within one export timeout (the largest of the signals') from
  the start of its end. A request still in flight then ends within that time; when it fails, it
  was its signal's attempt and is not sent again. Each attempt that follows gets what is left of
  the time, and none is made once it is spent. A request that is not sent is dropped and counted as
  a failed export. So a collector that is down or never answers holds up the end of a process by
  about one export timeout, not one per signal or retry.

### Metrics

Every `metric_export_interval_ms`, the status snapshot of each open workflow is encoded; a
workflow's final state is exported once more when it is closed (`Workflow::close()` hands it to the
exporter and does not wait), and the queued log records are sent then too.

| Point of `metrics_json()` | OTLP |
|---|---|
| `praenora.step.invocations` counter | `sum`, `isMonotonic: true`, cumulative (`aggregationTemporality` 2), `asInt` |
| `praenora.step.invocation.duration`, `praenora.workflow.tick.duration` summaries | `summary`: `count`, `sum`, and `quantileValues` 0 (the minimum) and 1 (the maximum), left out when the count is 0 |
| their `last` | `gauge` `praenora.step.invocation.last_duration` and `praenora.workflow.tick.last_duration`, unit `ns`, `asInt` |
| `praenora.workflow.ticks`, `praenora.step.invocation.time`, `praenora.step.service.calls`, `praenora.step.service.time` and `praenora.workflow.tick.time` counters | `sum`, monotonic, cumulative, `asInt` |
| `praenora.workflow.uptime`, `praenora.step.call.duration`, `praenora.step.load.duration`, `praenora.workflow.start.duration` and `praenora.workflow.teardown.duration` gauges | `gauge`, `asInt` |

- Each name is one metric of the request, with the points of every run in it. Sums and summaries
  start at the run's `started_at` (its open time before it starts); every point is stamped with the
  snapshot's `generated_at`. Units are those of `metrics_json()`.
- The exporter's own metrics, with the scope `praenora.runtime` and without run attributes, go
  with every export of metrics: `praenora.telemetry.exports.failed` (a cumulative sum, unit
  `{export}`, one point per exported signal with `praenora.signal` `metrics` or `logs`) and
  `praenora.telemetry.log_records.dropped` (a cumulative sum, unit `{record}`).

### Logs

- A sink is added to the `Runtime`'s log hub and to every workflow's, so it receives whatever the
  hub's level lets through. It only appends the record, as it came, to the exporter's queue under
  a short lock; the exporter takes it apart on its own thread. The queue holds at most 2048
  records; a record beyond them is dropped and counted.
- The exporter sends records in batches of at most 512, as soon as 512 wait and at the latest 1 s
  after the oldest one was queued.
- A record has `timeUnixNano` and `observedTimeUnixNano` (the event's time), `severityNumber` and
  `severityText` (those of the JSON lines, [above](#formats)), `body.stringValue` (the message)
  and `attributes` (the event's, in their order, then the run's). JSON values map to
  `stringValue`, `intValue` (a decimal string; an unsigned value beyond the range of a signed 64-bit
  integer becomes a `stringValue`), `doubleValue` (`"NaN"`, `"Infinity"` and `"-Infinity"` for the
  values JSON has no number for), `boolValue`, `arrayValue` and `kvlistValue`; null is the empty
  value `{}`.

### Encoding and transport

- Each export is a `POST` with `Content-Type: application/json` and the configured headers, of a
  request in OTLP's JSON encoding: lowerCamelCase field names, 64-bit integers (`timeUnixNano`,
  `asInt`, `count`, `intValue`) as decimal strings, enumerations as integers, canonical JSON
  (nlohmann `dump()` without indentation). Bytes that are not UTF-8 are replaced, so a module's log
  message that is not UTF-8 still makes a valid request.
- Each request uses a connection of its own and gives up after about the export timeout
  (connecting, writing and reading together). A host name is resolved with the system's resolver,
  which the timeout does not bound.
- Writes never raise `SIGPIPE`, whatever the process's disposition of it: a collector that closes
  or resets the connection while a request is written fails that request (a connection failure,
  retried as one), never the process, also in a process that keeps `SIGPIPE` at its default, as
  `praenora run` and an application that embeds the runtime do (`SO_NOSIGPIPE` on macOS,
  `MSG_NOSIGNAL` on other POSIX systems; Windows has no `SIGPIPE`).
- 200 is success; a partial-success body is ignored. A connection failure (or a timeout), 429, 502,
  503 and 504 are retried: up to 3 attempts, 1 s and then 2 s apart, or after the `Retry-After`
  delay-seconds of the answer when it has them (at most 30). Anything else, or the last failed
  attempt, drops the request and counts a failure.

### Failures and health

A failed export never changes a run, its health or any snapshot. It is counted
(`praenora.telemetry.exports.failed`) and logged as event `telemetry.export_failed` (warn, on
`praenora.runtime`, with `praenora.signal`, `praenora.failures`, the failures since the last such
warning of that signal, and `praenora.reason`): the first failure, then at most once a minute per
signal. The reason is `HTTP status <n>`; `no answer:` and the client's error (a connection that
failed or timed out); `not sent: the request in flight at the end failed` or `not sent: the end's
export timeout is spent`, for a request that the end of the exporter does not make
([Lifetime](#lifetime)); or `the request could not be made`, for an error on the exporter's own
thread, which drops that export. Export never holds up a tick, and outputs, run records'
reproducibility sections, fingerprints and the message trace are byte-identical with and without
it.

## Prometheus text

The points of `metrics_json()` are also served as Prometheus text, by the control API that the
`praenora` tool serves: `GET /metrics` answers the points of every run the server holds in the
text exposition format 0.0.4, `text/plain; version=0.0.4; charset=utf-8`
([control-api.md](control-api.md#prometheus-text), which is normative for the route;
[ADR-0043](../adr/ADR-0043-otlp-export-of-metrics-and-logs.md), Accepted). The runtime library
itself serves nothing; the same text comes from `praenora::server::prometheus_text()` over each
run's `metrics_json()` document.

| Point | Prometheus |
|---|---|
| `praenora.step.invocations` | `praenora_step_invocations_total`, a counter |
| `praenora.step.invocation.duration` | `praenora_step_invocation_duration_nanoseconds`, a summary: `{quantile="0"}` the minimum and `{quantile="1"}` the maximum (both left out at count 0), `_sum` and `_count` |
| its `last` | `praenora_step_invocation_last_duration_nanoseconds`, a gauge (also at count 0) |
| `praenora.workflow.ticks` | `praenora_workflow_ticks_total`, a counter |
| `praenora.workflow.tick.duration` | `praenora_workflow_tick_duration_nanoseconds`, a summary, as the step's (the quantiles left out at count 0) |
| its `last` | `praenora_workflow_tick_last_duration_nanoseconds`, a gauge (also at count 0) |
| `praenora.workflow.uptime` | `praenora_workflow_uptime_nanoseconds`, a gauge |
| `praenora.step.invocation.time` | `praenora_step_invocation_time_nanoseconds_total`, a counter |
| `praenora.step.call.duration` | `praenora_step_call_duration_nanoseconds`, a gauge |
| `praenora.step.load.duration` | `praenora_step_load_duration_nanoseconds`, a gauge |
| `praenora.step.service.calls` | `praenora_step_service_calls_total`, a counter |
| `praenora.step.service.time` | `praenora_step_service_time_nanoseconds_total`, a counter |
| `praenora.workflow.tick.time` | `praenora_workflow_tick_time_nanoseconds_total`, a counter |
| `praenora.workflow.start.duration` | `praenora_workflow_start_duration_nanoseconds`, a gauge |
| `praenora.workflow.teardown.duration` | `praenora_workflow_teardown_duration_nanoseconds`, a gauge |

- The metrics come in the order of the table, each with one `# HELP` and one `# TYPE` line, then
  the samples of every run, in id order; a metric without samples is left out, so a server
  without runs answers an empty body.
- A sample's labels are its point's attributes, each key with every character but
  `A-Z a-z 0-9 _` replaced by `_` (`praenora_step`, `praenora_module`, `praenora_outcome`,
  `praenora_part`, `praenora_call`, `praenora_service`, `praenora_workflow`), in the order of
  `metrics_json()` (sorted), then `praenora_run_number` (the
  workflow's `run_number()`) and `praenora_run_fingerprint`, then the summary's `quantile`. Label
  values escape `\` as `\\`, `"` as `\"` and the line feed as `\n`.
- Points of other names, and points that lack the fields they map, are left out.

## Message trace

With `outputs.trace_messages: true` (or `praenora run --trace`) and an output directory, a run writes
every message that goes into or comes out of a step, and the runtime services each step looked up,
to `trace/messages.jsonl`:

- Each line is the canonical JSON of one record followed by `\n`: a message record or a lookup
  record. Message records have `direction`, lookup records `phase`.
- A message record is `{"tick", "step", "direction", "port", "envelope"}`, plus `"diagnostics"` when
  the step's result had a diagnostics object. An `in` record is written, before the call, for each
  envelope a step receives; workflow inputs appear there with source `inputs.<name>`. An `out`
  record is written for each envelope a step produces. A result with diagnostics but no outputs
  gets an `out` record with `port` and `envelope` null.
- A lookup record is `{"tick", "step", "phase", "service", "major", "provided", "count"}`: the
  lookups of runtime service `service` at major version `major` (`get_service`,
  [module-abi.md](module-abi.md#host-api)) that one call into the step's instance made. `phase`
  names the call (`create`, `initialize`, `invoke`, `finalize`, `destroy` or `diagnostics`), `tick`
  is the invocation's tick and null for every other call, `provided` says whether a table was
  returned and `count` how many lookups the record stands for. A call has one record per service,
  major version and outcome, in the order of each one's first lookup. A service name that is not
  valid UTF-8 is written with what is not UTF-8 replaced by U+FFFD.
- A call's lookup records are written as soon as it returns: for an invocation, after its `in`
  records and before its `out` records; for `create` and `initialize`, before tick 0, in schedule
  order; for `finalize` and `destroy`, at the end, in teardown order. The lookups of a call that
  does not succeed (an invocation whose result is invalid included), and of the `diagnostics` call
  that a failure makes, are written when the teardown starts, which is the same place, since
  nothing is written in between: a trace that cannot be written never hides how a call ended. Only
  lookups made while a call is in flight are traced, from any thread of the module (a call that
  never returns has those it made before it was abandoned); lookups between calls are only logged.
- The trace is byte-deterministic like the recorded outputs, for modules that are deterministic
  themselves: lookups that a module makes from several threads during one call are recorded in the
  order they happen. A tick cut short by a stop keeps the lines already written. The run record's
  `execution.trace` gives the file, its SHA-256 and the number of envelopes in it (lookup records
  and records with diagnostics only are not counted).
- Without an output directory no trace is written, and a warning (event `trace.skipped`, with
  `praenora.trace` `messages`) says so.
- Every runtime-service lookup is also logged (event `service.lookup`, debug, on the step's
  logger), traced or not, whether the service is a provider's or built in. Which provider serves
  each service of a run is recorded in the run record's reproducibility section (`services`), not
  in the trace or the logs ([reproducibility.md](reproducibility.md#run-fingerprint)).

## Timing profile

With `outputs.trace_timings: true` (`WorkflowOptions::trace_timings`, which wins over the
configuration; `praenora run --trace-timings`; Python `Workflow(..., trace_timings=True)`; the
control API's `POST /v0/runs` field `trace_timings`) and an output directory, a run writes where its
time went, as a timeline, to `trace/timings.json`. It holds the instants that the
[status snapshot](#status-snapshot)'s timings add up, each run's in the Chrome trace event format's
JSON array form, which [Perfetto](https://ui.perfetto.dev) opens as a timeline (its trace processor
answers SQL over it) and plain JSON tools read. Without an output directory no profile is written,
and a warning (event `trace.skipped`, with `praenora.trace` `timings`) says so; the snapshot's
timings are kept either way.

- **Lines.** The file starts with `[` and a line feed. Each event is one line: its JSON, compact,
  followed by `,` and a line feed, written whole. When the run ends, the last event, the `run`
  span, is written without the comma, then `]` and a line feed. The runtime writes the profile on
  the run's thread only, between the calls into modules: it keeps the lines in memory and hands
  them to the operating system, whole lines in one write, at the end of the start, of every tick
  and of the run, and whenever more than 1 MiB is kept. A file cut short (the process was killed)
  ends after a complete line and without `]`, which the format allows; dropping its last comma and
  adding `]` gives a JSON array of the events written so far.
- **Fields.** Every event has `name`, `cat`, `ph`, `ts`, `pid` and `tid`, in that order, a complete
  event (`ph` `X`) also `dur` after `ts`, and `args` last where it has any. `ts` and `dur` are
  microseconds written with exactly three fractional digits, from whole nanoseconds on the steady
  clock (never through a floating-point number's shortest form); `ts` counts from the instant the
  workflow was opened, so the `open` span starts at `0.000`.
- **Tracks.** `pid` is the process id: the runtime's (the snapshot's `pid`), or a module host's
  (below). In the runtime's process, `tid` 1 is the run's thread and `tid` 1 + i the worker thread
  of the i-th step in schedule order, the first step's `tid` being 2. Metadata events (`ph` `M`, `cat` `__metadata`, `ts` `0.000`) name the
  process (`process_name`, args `name`: `praenora <workflow name>@<version>`) and each thread
  (`thread_name`: `praenora:run`, and `praenora:<step>`, as the threads are named), and order them
  (`process_sort_index` and `thread_sort_index`, args `sort_index`: the run's thread 1, then the
  steps in schedule order). A step in a module host has no worker in the runtime's process: its
  calls are on the run's thread, and its module host's process has a track of its own, `tid` 1 of
  the module host's `pid`, named `praenora:<step>`, the process named
  `praenora-module-host <step>` and ordered as the step's worker would be, with the `module` and
  `service` spans that the module host reported.
- **Complete events of the run's thread** (`cat` `run`, `step` or `tick`):

  | Name | Category | Args | Span |
  |---|---|---|---|
  | `open` | `run` | | Opening the workflow, the snapshot's `open_ns`; the first span. |
  | `start` | `run` | | The whole start, `start_ns`. |
  | `providers` | `run` | `provider` (`name@version`) | Loading one provider in this process, one span each; together the snapshot's `providers_ns`. |
  | `load` | `step` | `step` | Loading the step's module, or starting its module host: `load_ns`. |
  | `create`, `initialize`, `finalize`, `destroy` | `step` | `step`, `outcome` | A lifecycle call, from its wait for the library on: its `duration_ns`. `finalize` and `destroy` lie within `teardown`. |
  | `tick` | `tick` | `tick`, `logical_time` | One tick, its duration; a tick cut short by a stop or a failure until it ended. |
  | `inputs`, `outputs` | `tick` | | A tick's parts `tick_inputs_ns` and `tick_outputs_ns`. |
  | `invoke` | `step` | `step`, `tick`, `outcome` | A counted invocation, its whole time on the run's thread, from the step's turn to the end of its check, whatever its outcome. |
  | `prepare`, `library_wait`, `call`, `check` | `step` | | The parts of an `invoke`, one after the other: `prepare_ns`, `library_wait_ns`, the call (`transport_ns`, `module_ns` and `services_ns` together: from the end of the wait until the call is back), and the check (`check_ns` and `validation_ns`). |
  | `validation` | `step` | | Each validation of an output's data or envelope, within the `check` where it happened (so the parts stay exclusive in the snapshot, while the spans nest). |
  | `teardown` | `run` | | The whole teardown, `teardown_ns`. |
  | `run` | `run` | `fingerprint`, `final_state` | From the start to the end of the teardown, holding every other span of the thread but `open`; the last event. |

- **Complete events of a step's worker** (or of its module host's track): `module` (`cat` `step`,
  args `call`, the call's name, and `tick` for an invocation, `dropped` when the call had more
  service events than are written, and, in a module host's track, `clock` `estimated` when its
  instants were placed by their durations): the module's own time inside its function, within the
  window of its call on the run's thread; one for each call that returned with its own time
  measured. The steady clock of macOS and Linux is the system's, so a module host's instants are
  written as they are when the module's span lies within the call's window; otherwise the span
  keeps its duration and ends where the window ends, its `service` spans moved with it, and says
  `clock` `estimated` ([process-isolation.md](process-isolation.md#timing-reports)). Within it,
  `cat` `service`:

  | Name | Args | Span |
  |---|---|---|
  | the function's, `<service name>.<function>`: `praenora.simulation.simulate`, `praenora.model-conversion.convert`, `praenora.python.call`, `praenora.sim-core.simulate`, ... | `service` (the key, `<name>@<major>`) | One call through a service's forwarding table ([runtime-services.md](runtime-services.md#timing)), inside the provider's function. |
  | `service.lookup` | `service` (the name as the module gave it), `major`, `provided` (whether a table was returned) | One lookup through the host API's `get_service`. |

  Both kinds carry `thread`: `other` when the call was made on another thread of the module than
  the step's worker, since the profile has no track per thread of a module; such a span need not
  lie within the `module` span. At most 4096 of them are written per call (beyond them they are
  counted in the `module` span's `dropped`); the snapshot's totals count every one. The spans of a
  call that never returned are written too, without a `module` span.
- **Run record.** The run record's `execution.timings` is `{"file": "trace/timings.json", "sha256",
  "events"}`, the SHA-256 of the file's bytes and its number of events (metadata events included),
  written at the end, outside the reproducibility section; it is `null` when no profile was
  written ([reproducibility.md](reproducibility.md#run-record)).
- **Failures.** A profile that cannot be written is not the run's failure: it ends there (the file
  keeps what was written), the error (`IO_ERROR`) becomes the workflow's last error, as a status
  file that cannot be written does, so the run's health is `degraded`, and a warning (event
  `trace.failed`, with `praenora.trace` `timings`) says so. `execution.timings` is then `null`.
- **Determinism and privacy.** The profile holds instants and process ids, so it differs from run
  to run; it never enters an envelope, an output, the message trace, the reproducibility section
  or the fingerprint, which are byte for byte the same with it and without it. It holds the
  workflow's identity, the fingerprint, step ids, provider identities and outcomes; no paths, host
  or user names.
- **Overhead.** Without the profile, the runtime does no work of its own for it; the forwarding
  tables of the services, which feed the snapshot, read the clock twice and add to a few atomic
  counters per call whether the profile is written or not. With it, each service call or lookup
  also appends its event to its call's list, under a short lock. With it, each span
  is one line formatted on the run's thread from instants the snapshot's timings already read; no
  span is written while a module call runs. Measured on macOS arm64 (a Debug build), 1000 ticks of
  two fixture modules that do next to nothing (19030 events, about 2 MB) took 0.63 s with the
  profile and 0.50 s without (medians of 7 runs): about 7 µs per event, the write at the end of
  each tick included (about 55 µs a tick).
- **Reading it.** Open the file in Perfetto (ui.perfetto.dev, *Open trace file*): each process and
  thread is a track, the spans nest by time, and selecting a span shows its args. Perfetto's trace
  processor and plain JSON tools (`jq`, Python's `json`) read the same file.

## Debug aids

- A module's `diagnostics()` output, added to a failure's details when the manifest declares
  `features.diagnostics`.
- The message trace.
- The [timing profile](#timing-profile), where a run's time went, which Perfetto opens.
- `praenora graph` (text, JSON, DOT and AsyncAPI) for a workflow's schedule and connections.
- Named threads: `praenora:<step>` for each instance, `praenora:status` for the status file,
  `praenora:otlp` for the OTLP exporter.
- `PRAENORA_DEBUG_KEEP_LIBRARIES=1`, which keeps every module library loaded for debuggers and leak
  checkers.

## References

- [ADR-0015](../adr/ADR-0015-observability.md): observability.
- [ADR-0043](../adr/ADR-0043-otlp-export-of-metrics-and-logs.md): the prefix `praenora.` of
  attribute keys, and the OTLP export.
- [ADR-0046](../adr/ADR-0046-timing-profile-of-a-run.md): where a run's time went, in the status
  snapshot, the metrics and the timing profile, and the ticks' duration as a summary.
- [OTLP specification](https://opentelemetry.io/docs/specs/otlp/) and
  [OpenTelemetry environment variable specification](https://opentelemetry.io/docs/specs/otel/configuration/sdk-environment-variables/).
- [ADR-0020](../adr/ADR-0020-message-envelope-and-asyncapi.md): the message trace's records.
- [ADR-0032](../adr/ADR-0032-service-lookups-in-the-message-trace.md): service lookups in the
  message trace.
- [OpenTelemetry logs data model](https://opentelemetry.io/docs/specs/otel/logs/data-model/).
- [error-taxonomy.md](error-taxonomy.md): the codes in error records.
- [user-guide.md](../user-guide.md#status-and-health): status files and health.
- [developer-guide.md](../developer-guide.md#logging): logging and tracing.
