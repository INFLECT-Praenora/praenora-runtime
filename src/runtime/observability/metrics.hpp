// The in-process metrics of a run: per-step invocation counts and durations, where the time of the
// steps and of the run went, the workflow's state and progress, and the status snapshot, health
// and metrics export built from them.
#ifndef PRAENORA_RUNTIME_OBSERVABILITY_METRICS_HPP
#define PRAENORA_RUNTIME_OBSERVABILITY_METRICS_HPP

#include "instance/module_instance.hpp"

#include <praenora/runtime/status.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace praenora::detail {

// The lifecycle calls of a module instance that MetricsRegistry::record_call() records.
enum class LifecycleCall { create, initialize, finalize, destroy };

// The parts of the run that MetricsRegistry::set_run_part() records.
enum class RunPart { open, start, providers, teardown };

// How a tick's duration splits: reading the workflow's inputs, the steps' invocations and
// recording the workflow's outputs. What is left of the duration is the tick's remainder.
struct TickParts {
    std::chrono::nanoseconds inputs{0}, steps{0}, outputs{0};
};

// Thread-safe: every method takes one mutex for a short copy or update, so status queries from
// other threads never hold up the run for long.
class MetricsRegistry {
public:
    void set_run_info(std::string workflow_name, std::string workflow_version,
                      std::string fingerprint);

    // Adds a step (state `loaded`), or updates the module of one already added. Steps are
    // reported in the order they were first added.
    void register_step(const std::string& step, const std::string& module_name,
                       const std::string& module_version);

    // The calls below throw praenora::Error(INVALID_ARGUMENT) for a step never registered.
    void set_step_state(const std::string& step, StepState state);

    // One finished invocation: its outcome (unresponsive counts as timed_out; crashed and refused
    // count as failed), duration (negative counts as 0) and wall-clock time. last_success_at
    // changes only on success; `error`, when given, becomes the step's last error, which stays
    // until a later error. `parts` (a negative part counts as 0) is added to the step's totals of
    // where its invocations' time went.
    void record_invocation(const std::string& step, CallOutcome outcome,
                           std::chrono::nanoseconds duration, std::int64_t at_unix_ns,
                           std::optional<ErrorRecord> error, const InvocationTimings& parts = {});

    // The step's create, initialize, finalize or destroy call, made once: where its time went
    // (a negative duration counts as 0). A later record of the same call replaces the earlier.
    void record_call(const std::string& step, LifecycleCall call, const CallTimings& timings);

    // How long loading the step's module took (a negative duration counts as 0).
    void record_load(const std::string& step, std::chrono::nanoseconds duration);

    // Adds `delta`, field by field (a negative duration counts as 0), to what the step used of
    // the service `key` (`<name>@<major>`).
    void add_service_time(const std::string& step, const std::string& key,
                          const ServiceTimings& delta);

    // A failure of the step outside an invocation (loading its module, create, initialize,
    // finalize): `error` becomes the step's last error; nothing is counted.
    void set_step_error(const std::string& step, ErrorRecord error);

    // Uptime runs from mark_started() until the state becomes completed, stopped or failed.
    void set_workflow_state(WorkflowState state);
    void mark_started(std::int64_t unix_ns);

    // Tick `tick` (numbered from 0) is complete: ticks_completed becomes tick + 1, current_tick
    // `tick`, and logical_time the tick's logical time. The duration (negative counts as 0) is
    // the last tick's and enters the total, minimum, maximum and mean over the ticks; `parts` (a
    // negative part counts as 0) and what is left of the duration, never below 0, are added to
    // the workflow's totals of where the ticks' time went.
    void record_tick(std::uint64_t tick, double logical_time, std::chrono::nanoseconds duration,
                     const TickParts& parts = {});

    // How long a part of the run took (a negative duration counts as 0); it stays null until
    // recorded.
    void set_run_part(RunPart part, std::chrono::nanoseconds duration);

    // The workflow's last error (a run failure, or a problem that degrades the run, such as a
    // failed status-file write).
    void set_last_error(ErrorRecord error);

    // A consistent copy of everything, stamped with the current wall-clock time, the runtime's
    // version and the process id, with the health computed by compute_health().
    StatusSnapshot snapshot() const;

private:
    StepStatus& step_status(const std::string& step);

    mutable std::mutex mutex_;
    StatusSnapshot state_;
    std::map<std::string, std::size_t> steps_; // step id -> index in state_.steps
    std::uint64_t ticks_recorded_ = 0;          // the ticks that enter the tick statistics
    std::optional<std::chrono::steady_clock::time_point> started_, ended_;
};

// The health rules, in order:
//   unhealthy: the run failed, or an instance is failed, unresponsive or crashed;
//   unknown:   the run has not started (created, starting);
//   degraded:  a timeout, cancellation or failure was counted, the run is stopping or stopped,
//              or the workflow has a last error (for example a failed status-file write);
//   healthy:   otherwise.
Health compute_health(const StatusSnapshot& snapshot);

// The snapshot's metrics as points named in OpenTelemetry style:
//   {"metrics": [{"name", "unit", "kind": "counter"|"gauge"|"summary", "attributes": {...},
//                 "value": N | "summary": {"count", "sum", "min", "max", "last"}}, ...]}
// Every attribute key carries the prefix "praenora."; per step (attributes praenora.step,
// praenora.module "<name>@<version>"):
//   praenora.step.invocations (counter, unit {invocation}; one point per outcome, attribute
//     praenora.outcome succeeded|failed|timed_out|cancelled, zeros included);
//   praenora.step.invocation.duration (summary, unit ns);
//   praenora.step.invocation.time (counter, unit ns; one point per part of where the invocations'
//     time went, attribute praenora.part prepare|library_wait|transport|module|services|check|
//     validation, zeros included);
//   praenora.step.call.duration (gauge, unit ns; one point per lifecycle call made, attribute
//     praenora.call create|initialize|finalize|destroy);
//   praenora.step.load.duration (gauge, unit ns; once the module's load is measured);
//   praenora.step.service.calls (counter, unit {call}) and praenora.step.service.time (counter,
//     unit ns): one point of each per service the step used or looked up, attribute
//     praenora.service "<name>@<major>", in the order of the keys.
// Per workflow (attribute praenora.workflow "<name>@<version>"): praenora.workflow.ticks
// (counter, unit {tick}), praenora.workflow.tick.duration (summary, unit ns: its count the ticks
// completed, its sum, minimum and maximum over them and its last the last tick's duration),
// praenora.workflow.uptime (gauge, unit ns), praenora.workflow.tick.time (counter, unit ns; one
// point per part of where the ticks' time went, attribute praenora.part inputs|steps|outputs|
// other, zeros included), and praenora.workflow.start.duration and
// praenora.workflow.teardown.duration (gauges, unit ns; once measured).
std::string metrics_json(const StatusSnapshot& snapshot);

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_OBSERVABILITY_METRICS_HPP
