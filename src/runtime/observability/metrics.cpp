#include "observability/metrics.hpp"

#include "core/saturating.hpp"
#include "core/time.hpp"
#include "platform/platform.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/runtime/version.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace praenora::detail {

using nlohmann::json;

namespace {

// A duration in nanoseconds, a negative one counted as 0.
std::int64_t non_negative(std::int64_t ns) {
    return std::max<std::int64_t>(ns, 0);
}

std::int64_t non_negative(std::chrono::nanoseconds duration) {
    return non_negative(duration.count());
}

CallTimings clamped(CallTimings timings) {
    timings.duration_ns = non_negative(timings.duration_ns);
    timings.library_wait_ns = non_negative(timings.library_wait_ns);
    timings.transport_ns = non_negative(timings.transport_ns);
    timings.module_ns = non_negative(timings.module_ns);
    timings.services_ns = non_negative(timings.services_ns);
    return timings;
}

bool is_terminal(WorkflowState state) {
    return state == WorkflowState::completed || state == WorkflowState::stopped ||
           state == WorkflowState::failed;
}

} // namespace

void MetricsRegistry::set_run_info(std::string workflow_name, std::string workflow_version,
                                   std::string fingerprint) {
    const std::lock_guard<std::mutex> lock(mutex_);
    state_.workflow_name = std::move(workflow_name);
    state_.workflow_version = std::move(workflow_version);
    state_.fingerprint = std::move(fingerprint);
}

void MetricsRegistry::register_step(const std::string& step, const std::string& module_name,
                                    const std::string& module_version) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = steps_.find(step);
    if (it != steps_.end()) {
        state_.steps[it->second].module_name = module_name;
        state_.steps[it->second].module_version = module_version;
        return;
    }
    StepStatus status;
    status.step = step;
    status.module_name = module_name;
    status.module_version = module_version;
    steps_.emplace(step, state_.steps.size());
    state_.steps.push_back(std::move(status));
}

StepStatus& MetricsRegistry::step_status(const std::string& step) {
    const auto it = steps_.find(step);
    if (it == steps_.end()) {
        throw Error(ErrorCode::INVALID_ARGUMENT, "metrics: step '" + step + "' is not registered");
    }
    return state_.steps[it->second];
}

void MetricsRegistry::set_step_state(const std::string& step, StepState state) {
    const std::lock_guard<std::mutex> lock(mutex_);
    step_status(step).state = state;
}

void MetricsRegistry::record_invocation(const std::string& step, CallOutcome outcome,
                                        std::chrono::nanoseconds duration, std::int64_t at_unix_ns,
                                        std::optional<ErrorRecord> error,
                                        const InvocationTimings& parts) {
    const std::int64_t ns = non_negative(duration);
    const std::lock_guard<std::mutex> lock(mutex_);
    StepStatus& status = step_status(step);
    switch (outcome) {
    case CallOutcome::succeeded:
        ++status.succeeded;
        status.last_success_at_unix_ns = at_unix_ns;
        break;
    case CallOutcome::failed:
    case CallOutcome::refused: // not called: its library has an abandoned call
    case CallOutcome::crashed: // its module host ended during the call
        ++status.failed;
        break;
    case CallOutcome::timed_out:
    case CallOutcome::unresponsive:
        ++status.timed_out;
        break;
    case CallOutcome::cancelled:
        ++status.cancelled;
        break;
    }
    status.min_duration_ns = status.invocations == 0 ? ns : std::min(status.min_duration_ns, ns);
    status.max_duration_ns = status.invocations == 0 ? ns : std::max(status.max_duration_ns, ns);
    ++status.invocations;
    status.last_duration_ns = ns;
    status.total_duration_ns += ns;
    status.mean_duration_ns =
        static_cast<double>(status.total_duration_ns) / static_cast<double>(status.invocations);
    status.last_invocation_at_unix_ns = at_unix_ns;
    // Saturating: the parts of a call into a module host come from its report, which may hold any
    // amount up to 2^63 - 1.
    InvocationTimings& totals = status.timings.invocations;
    const auto add = [](std::int64_t& total, std::int64_t ns) {
        total = saturating_add(total, non_negative(ns));
    };
    add(totals.prepare_ns, parts.prepare_ns);
    add(totals.library_wait_ns, parts.library_wait_ns);
    add(totals.transport_ns, parts.transport_ns);
    add(totals.module_ns, parts.module_ns);
    add(totals.services_ns, parts.services_ns);
    add(totals.check_ns, parts.check_ns);
    add(totals.validation_ns, parts.validation_ns);
    if (error) {
        status.last_error = std::move(*error);
    }
}

void MetricsRegistry::record_call(const std::string& step, LifecycleCall call,
                                  const CallTimings& timings) {
    const std::lock_guard<std::mutex> lock(mutex_);
    StepTimings& recorded = step_status(step).timings;
    switch (call) {
    case LifecycleCall::create:
        recorded.create = clamped(timings);
        break;
    case LifecycleCall::initialize:
        recorded.initialize = clamped(timings);
        break;
    case LifecycleCall::finalize:
        recorded.finalize = clamped(timings);
        break;
    case LifecycleCall::destroy:
        recorded.destroy = clamped(timings);
        break;
    }
}

void MetricsRegistry::record_load(const std::string& step, std::chrono::nanoseconds duration) {
    const std::lock_guard<std::mutex> lock(mutex_);
    step_status(step).timings.load_ns = non_negative(duration);
}

void MetricsRegistry::add_service_time(const std::string& step, const std::string& key,
                                       const ServiceTimings& delta) {
    const std::lock_guard<std::mutex> lock(mutex_);
    // Saturating, as for the invocations' parts; the counts at kMaxCount, the largest a status
    // snapshot holds.
    ServiceTimings& total = step_status(step).timings.services[key];
    total.calls = add_count(total.calls, delta.calls);
    total.total_ns = saturating_add(total.total_ns, non_negative(delta.total_ns));
    total.lookups = add_count(total.lookups, delta.lookups);
    total.lookup_ns = saturating_add(total.lookup_ns, non_negative(delta.lookup_ns));
}

void MetricsRegistry::set_step_error(const std::string& step, ErrorRecord error) {
    const std::lock_guard<std::mutex> lock(mutex_);
    step_status(step).last_error = std::move(error);
}

void MetricsRegistry::set_workflow_state(WorkflowState state) {
    const std::lock_guard<std::mutex> lock(mutex_);
    state_.state = state;
    if (is_terminal(state) && started_ && !ended_) {
        ended_ = std::chrono::steady_clock::now();
    }
}

void MetricsRegistry::mark_started(std::int64_t unix_ns) {
    const std::lock_guard<std::mutex> lock(mutex_);
    state_.started_at_unix_ns = unix_ns;
    started_ = std::chrono::steady_clock::now();
    ended_.reset();
}

void MetricsRegistry::record_tick(std::uint64_t tick, double logical_time,
                                  std::chrono::nanoseconds duration, const TickParts& parts) {
    const std::int64_t ns = non_negative(duration);
    const std::int64_t inputs = non_negative(parts.inputs);
    const std::int64_t steps = non_negative(parts.steps);
    const std::int64_t outputs = non_negative(parts.outputs);
    const std::lock_guard<std::mutex> lock(mutex_);
    state_.ticks_completed = tick + 1;
    state_.current_tick = tick;
    state_.logical_time = logical_time;
    state_.last_tick_duration_ns = ns;
    state_.min_tick_duration_ns =
        ticks_recorded_ == 0 ? ns : std::min(state_.min_tick_duration_ns, ns);
    state_.max_tick_duration_ns =
        ticks_recorded_ == 0 ? ns : std::max(state_.max_tick_duration_ns, ns);
    ++ticks_recorded_;
    state_.total_tick_duration_ns += ns;
    state_.mean_tick_duration_ns =
        static_cast<double>(state_.total_tick_duration_ns) / static_cast<double>(ticks_recorded_);
    WorkflowTimings& timings = state_.timings;
    timings.tick_inputs_ns += inputs;
    timings.tick_steps_ns += steps;
    timings.tick_outputs_ns += outputs;
    timings.tick_other_ns += std::max<std::int64_t>(ns - inputs - steps - outputs, 0);
}

void MetricsRegistry::set_run_part(RunPart part, std::chrono::nanoseconds duration) {
    const std::int64_t ns = non_negative(duration);
    const std::lock_guard<std::mutex> lock(mutex_);
    switch (part) {
    case RunPart::open:
        state_.timings.open_ns = ns;
        break;
    case RunPart::start:
        state_.timings.start_ns = ns;
        break;
    case RunPart::providers:
        state_.timings.providers_ns = ns;
        break;
    case RunPart::teardown:
        state_.timings.teardown_ns = ns;
        break;
    }
}

void MetricsRegistry::set_last_error(ErrorRecord error) {
    const std::lock_guard<std::mutex> lock(mutex_);
    state_.last_error = std::move(error);
}

StatusSnapshot MetricsRegistry::snapshot() const {
    StatusSnapshot copy;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        copy = state_;
        if (started_) {
            const auto end = ended_ ? *ended_ : std::chrono::steady_clock::now();
            copy.uptime_ns = std::max<std::int64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(end - *started_).count(), 0);
        }
    }
    copy.generated_at_unix_ns = now_unix_ns();
    copy.runtime_version = version_info().runtime;
    copy.pid = current_process_id();
    copy.health = compute_health(copy);
    return copy;
}

Health compute_health(const StatusSnapshot& snapshot) {
    const bool broken_instance =
        std::any_of(snapshot.steps.begin(), snapshot.steps.end(), [](const StepStatus& step) {
            return step.state == StepState::failed || step.state == StepState::unresponsive ||
                   step.state == StepState::crashed;
        });
    if (snapshot.state == WorkflowState::failed || broken_instance) {
        return Health::unhealthy;
    }
    if (snapshot.state == WorkflowState::created || snapshot.state == WorkflowState::starting) {
        return Health::unknown;
    }
    const bool trouble_counted =
        std::any_of(snapshot.steps.begin(), snapshot.steps.end(), [](const StepStatus& step) {
            return step.timed_out > 0 || step.cancelled > 0 || step.failed > 0;
        });
    if (trouble_counted || snapshot.state == WorkflowState::stopping ||
        snapshot.state == WorkflowState::stopped || snapshot.last_error.has_value()) {
        return Health::degraded;
    }
    return Health::healthy;
}

std::string metrics_json(const StatusSnapshot& snapshot) {
    json points = json::array();
    const auto point = [&](const char* name, const char* unit, const char* kind, json attributes) {
        return json{
            {"name", name}, {"unit", unit}, {"kind", kind}, {"attributes", std::move(attributes)}};
    };
    const auto add_value = [&](const char* name, const char* unit, const char* kind,
                               json attributes, const auto& value) {
        json added = point(name, unit, kind, std::move(attributes));
        added["value"] = value;
        points.push_back(std::move(added));
    };
    const auto add_summary = [&](const char* name, json attributes, std::uint64_t count,
                                 std::int64_t sum, std::int64_t min, std::int64_t max,
                                 std::int64_t last) {
        json added = point(name, "ns", "summary", std::move(attributes));
        added["summary"] = {{"count", count}, {"sum", sum}, {"min", min}, {"max", max},
                            {"last", last}};
        points.push_back(std::move(added));
    };
    for (const StepStatus& step : snapshot.steps) {
        const std::string module = step.module_name + "@" + step.module_version;
        const json of_step = {{"praenora.step", step.step}, {"praenora.module", module}};
        const std::pair<const char*, std::uint64_t> outcomes[] = {{"succeeded", step.succeeded},
                                                                  {"failed", step.failed},
                                                                  {"timed_out", step.timed_out},
                                                                  {"cancelled", step.cancelled}};
        for (const auto& [outcome, count] : outcomes) {
            json attributes = of_step;
            attributes["praenora.outcome"] = outcome;
            add_value("praenora.step.invocations", "{invocation}", "counter",
                      std::move(attributes), count);
        }
        add_summary("praenora.step.invocation.duration", of_step, step.invocations,
                    step.total_duration_ns, step.min_duration_ns, step.max_duration_ns,
                    step.last_duration_ns);

        const StepTimings& timings = step.timings;
        // Where the time of the invocations went: every part, zeros included.
        const InvocationTimings& parts = timings.invocations;
        const std::pair<const char*, std::int64_t> invocation_parts[] = {
            {"prepare", parts.prepare_ns},     {"library_wait", parts.library_wait_ns},
            {"transport", parts.transport_ns}, {"module", parts.module_ns},
            {"services", parts.services_ns},   {"check", parts.check_ns},
            {"validation", parts.validation_ns}};
        for (const auto& [part, ns] : invocation_parts) {
            json attributes = of_step;
            attributes["praenora.part"] = part;
            add_value("praenora.step.invocation.time", "ns", "counter", std::move(attributes), ns);
        }
        // What is not measured yet, or never made, has no point.
        const std::pair<const char*, const std::optional<CallTimings>*> calls[] = {
            {"create", &timings.create},
            {"initialize", &timings.initialize},
            {"finalize", &timings.finalize},
            {"destroy", &timings.destroy}};
        for (const auto& [call, made] : calls) {
            if (*made) {
                json attributes = of_step;
                attributes["praenora.call"] = call;
                add_value("praenora.step.call.duration", "ns", "gauge", std::move(attributes),
                          (*made)->duration_ns);
            }
        }
        if (timings.load_ns) {
            add_value("praenora.step.load.duration", "ns", "gauge", of_step, *timings.load_ns);
        }
        for (const auto& [key, service] : timings.services) {
            json attributes = of_step;
            attributes["praenora.service"] = key;
            add_value("praenora.step.service.calls", "{call}", "counter", attributes,
                      service.calls);
            add_value("praenora.step.service.time", "ns", "counter", std::move(attributes),
                      service.total_ns);
        }
    }
    const json workflow = {
        {"praenora.workflow", snapshot.workflow_name + "@" + snapshot.workflow_version}};
    add_value("praenora.workflow.ticks", "{tick}", "counter", workflow, snapshot.ticks_completed);
    add_summary("praenora.workflow.tick.duration", workflow, snapshot.ticks_completed,
                snapshot.total_tick_duration_ns, snapshot.min_tick_duration_ns,
                snapshot.max_tick_duration_ns, snapshot.last_tick_duration_ns);
    add_value("praenora.workflow.uptime", "ns", "gauge", workflow, snapshot.uptime_ns);
    const WorkflowTimings& run = snapshot.timings;
    const std::pair<const char*, std::int64_t> tick_parts[] = {{"inputs", run.tick_inputs_ns},
                                                               {"steps", run.tick_steps_ns},
                                                               {"outputs", run.tick_outputs_ns},
                                                               {"other", run.tick_other_ns}};
    for (const auto& [part, ns] : tick_parts) {
        json attributes = workflow;
        attributes["praenora.part"] = part;
        add_value("praenora.workflow.tick.time", "ns", "counter", std::move(attributes), ns);
    }
    if (run.start_ns) {
        add_value("praenora.workflow.start.duration", "ns", "gauge", workflow, *run.start_ns);
    }
    if (run.teardown_ns) {
        add_value("praenora.workflow.teardown.duration", "ns", "gauge", workflow,
                  *run.teardown_ns);
    }
    return json{{"metrics", std::move(points)}}.dump(-1, ' ', false,
                                                     json::error_handler_t::replace);
}

} // namespace praenora::detail
