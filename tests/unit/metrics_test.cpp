// The metrics registry, status snapshots, health, the status-snapshot JSON document and the
// metrics export.
#include "observability/metrics.hpp"
#include "observability/status_json.hpp"

#include "core/semver.hpp"
#include "core/time.hpp"
#include "document/schema_registry.hpp"
#include "instance/module_instance.hpp"
#include "platform/platform.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/version.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using nlohmann::json;
using praenora::CallTimings;
using praenora::ErrorCode;
using praenora::ErrorRecord;
using praenora::Health;
using praenora::InvocationTimings;
using praenora::ServiceTimings;
using praenora::StatusSnapshot;
using praenora::StepState;
using praenora::StepStatus;
using praenora::WorkflowState;
using praenora::detail::CallOutcome;
using praenora::detail::compute_health;
using praenora::detail::LifecycleCall;
using praenora::detail::metrics_json;
using praenora::detail::MetricsRegistry;
using praenora::detail::RunPart;
using praenora::detail::TickParts;

namespace {

const std::string kFingerprint(64, 'a');

// A registry for test.chain with steps a (fx-echo) and b (fx-slow).
void prepare(MetricsRegistry& metrics) {
    metrics.set_run_info("test.chain", "0.1.0", kFingerprint);
    metrics.register_step("a", "fx-echo", "0.1.0");
    metrics.register_step("b", "fx-slow", "0.1.0");
}

const StepStatus& step(const StatusSnapshot& snapshot, const std::string& id) {
    for (const auto& status : snapshot.steps) {
        if (status.step == id) {
            return status;
        }
    }
    throw std::runtime_error("no step " + id);
}

ErrorRecord error_record(ErrorCode code, std::string message, std::optional<std::uint64_t> tick,
                         std::int64_t at, std::string cause = {}) {
    ErrorRecord record;
    record.code = code;
    record.message = std::move(message);
    record.tick = tick;
    record.at_unix_ns = at;
    record.cause_json = std::move(cause);
    return record;
}

void expect_valid_status_document(const json& document) {
    const auto& schema = praenora::detail::SchemaRegistry::builtin().for_kind(
        "status-snapshot", praenora::detail::parse_semver("0.1.0"));
    for (const auto& issue : schema.validate(document)) {
        ADD_FAILURE() << issue.pointer << ": " << issue.message << "\n" << document.dump(2);
    }
}

} // namespace

TEST(Metrics, CountsOutcomes) {
    MetricsRegistry metrics;
    prepare(metrics);
    const std::int64_t at = 1700000000000000000;
    for (int i = 0; i < 3; ++i) {
        metrics.record_invocation("a", CallOutcome::succeeded, 1ms, at, std::nullopt);
    }
    metrics.record_invocation("a", CallOutcome::failed, 1ms, at, std::nullopt);
    metrics.record_invocation("a", CallOutcome::failed, 1ms, at, std::nullopt);
    metrics.record_invocation("a", CallOutcome::timed_out, 1ms, at, std::nullopt);
    metrics.record_invocation("a", CallOutcome::cancelled, 1ms, at, std::nullopt);
    // An unresponsive call passed its deadline too: it counts as timed out.
    metrics.record_invocation("a", CallOutcome::unresponsive, 1ms, at, std::nullopt);
    // A call whose module host crashed counts as failed.
    metrics.record_invocation("a", CallOutcome::crashed, 1ms, at, std::nullopt);
    const auto snapshot = metrics.snapshot();
    const auto& a = step(snapshot, "a");
    EXPECT_EQ(a.invocations, 9u);
    EXPECT_EQ(a.succeeded, 3u);
    EXPECT_EQ(a.failed, 3u);
    EXPECT_EQ(a.timed_out, 2u);
    EXPECT_EQ(a.cancelled, 1u);
    const auto& b = step(snapshot, "b");
    EXPECT_EQ(b.invocations, 0u);
    EXPECT_EQ(b.module_name, "fx-slow");
    EXPECT_EQ(b.module_version, "0.1.0");
    EXPECT_EQ(b.state, StepState::loaded);
    // Steps are reported in the order they were registered.
    ASSERT_EQ(snapshot.steps.size(), 2u);
    EXPECT_EQ(snapshot.steps[0].step, "a");
    EXPECT_EQ(snapshot.steps[1].step, "b");
    // A step must be registered first.
    try {
        metrics.record_invocation("zz", CallOutcome::succeeded, 1ms, at, std::nullopt);
        ADD_FAILURE() << "an unregistered step was accepted";
    } catch (const praenora::Error& e) {
        EXPECT_EQ(e.code(), ErrorCode::INVALID_ARGUMENT);
    }
}

TEST(Metrics, StepErrorWithoutInvocation) {
    // A step that fails outside an invocation (loading, create, initialize, finalize) gets a last
    // error without anything being counted; the workflow's last error is separate.
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.set_step_error("b", error_record(ErrorCode::STEP_FAILED, "b: initialize failed",
                                             std::nullopt, 1'700'000'000'000'000'000,
                                             R"({"code":11,"message":"no"})"));
    const StatusSnapshot snapshot = metrics.snapshot();
    const StepStatus& b = step(snapshot, "b");
    ASSERT_TRUE(b.last_error.has_value());
    EXPECT_EQ(b.last_error->code, ErrorCode::STEP_FAILED);
    EXPECT_EQ(b.last_error->message, "b: initialize failed");
    EXPECT_EQ(b.last_error->cause_json, R"({"code":11,"message":"no"})");
    EXPECT_EQ(b.invocations, 0u);
    EXPECT_EQ(b.failed, 0u);
    EXPECT_FALSE(b.last_invocation_at_unix_ns.has_value());
    EXPECT_FALSE(step(snapshot, "a").last_error.has_value());
    EXPECT_FALSE(snapshot.last_error.has_value());
    try {
        metrics.set_step_error("unknown", error_record(ErrorCode::STEP_FAILED, "x", 0, 0));
        ADD_FAILURE() << "an unregistered step was accepted";
    } catch (const praenora::Error& error) {
        EXPECT_EQ(error.code(), ErrorCode::INVALID_ARGUMENT);
    }
}

TEST(Metrics, DurationStatistics) {
    MetricsRegistry metrics;
    prepare(metrics);
    {
        const auto before = metrics.snapshot();
        const auto& fresh = step(before, "a");
        EXPECT_EQ(fresh.last_duration_ns, 0);
        EXPECT_EQ(fresh.min_duration_ns, 0);
        EXPECT_EQ(fresh.mean_duration_ns, 0.0);
    }
    const std::int64_t at = 1700000000000000000;
    metrics.record_invocation("a", CallOutcome::succeeded, 30ns, at, std::nullopt);
    metrics.record_invocation("a", CallOutcome::failed, 10ns, at, std::nullopt);
    metrics.record_invocation("a", CallOutcome::succeeded, 20ns, at, std::nullopt);
    const auto snapshot = metrics.snapshot();
    const auto& a = step(snapshot, "a");
    EXPECT_EQ(a.last_duration_ns, 20);
    EXPECT_EQ(a.total_duration_ns, 60);
    EXPECT_EQ(a.min_duration_ns, 10);
    EXPECT_EQ(a.max_duration_ns, 30);
    EXPECT_DOUBLE_EQ(a.mean_duration_ns, 20.0);
}

TEST(Metrics, LastSuccessTimestampOnlyOnSuccess) {
    MetricsRegistry metrics;
    prepare(metrics);
    EXPECT_FALSE(step(metrics.snapshot(), "a").last_success_at_unix_ns.has_value());
    metrics.record_invocation("a", CallOutcome::succeeded, 1ms, 1000, std::nullopt);
    metrics.record_invocation(
        "a", CallOutcome::failed, 1ms, 2000,
        error_record(ErrorCode::STEP_FAILED, "a failed", 1, 2000, R"({"code":11})"));
    metrics.record_invocation("a", CallOutcome::timed_out, 1ms, 3000,
                              error_record(ErrorCode::STEP_TIMEOUT, "a timed out", 2, 3000));
    const auto snapshot = metrics.snapshot();
    const auto& a = step(snapshot, "a");
    ASSERT_TRUE(a.last_success_at_unix_ns.has_value());
    EXPECT_EQ(*a.last_success_at_unix_ns, 1000);
    ASSERT_TRUE(a.last_invocation_at_unix_ns.has_value());
    EXPECT_EQ(*a.last_invocation_at_unix_ns, 3000);
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->code, ErrorCode::STEP_TIMEOUT);
    // A later success keeps the last error: it is the last one, not a current one.
    metrics.record_invocation("a", CallOutcome::succeeded, 1ms, 4000, std::nullopt);
    const auto later = metrics.snapshot();
    EXPECT_EQ(*step(later, "a").last_success_at_unix_ns, 4000);
    EXPECT_TRUE(step(later, "a").last_error.has_value());
}

TEST(Metrics, WorkflowProgressAndUptime) {
    MetricsRegistry metrics;
    prepare(metrics);
    auto snapshot = metrics.snapshot();
    EXPECT_EQ(snapshot.state, WorkflowState::created);
    EXPECT_FALSE(snapshot.started_at_unix_ns.has_value());
    EXPECT_EQ(snapshot.uptime_ns, 0);
    EXPECT_FALSE(snapshot.current_tick.has_value());
    EXPECT_FALSE(snapshot.logical_time.has_value());
    EXPECT_EQ(snapshot.workflow_name, "test.chain");
    EXPECT_EQ(snapshot.workflow_version, "0.1.0");
    EXPECT_EQ(snapshot.fingerprint, kFingerprint);
    EXPECT_EQ(snapshot.runtime_version, praenora::version_info().runtime);
    EXPECT_EQ(snapshot.pid, praenora::detail::current_process_id());
    EXPECT_GT(snapshot.generated_at_unix_ns, 1700000000000000000);

    metrics.mark_started(1700000000000000000);
    metrics.set_workflow_state(WorkflowState::running);
    metrics.set_step_state("a", StepState::ready);
    metrics.record_tick(0, 1.0, 3ms);
    metrics.record_tick(1, 2.0, 5ms);
    std::this_thread::sleep_for(2ms);
    snapshot = metrics.snapshot();
    EXPECT_EQ(snapshot.state, WorkflowState::running);
    EXPECT_EQ(*snapshot.started_at_unix_ns, 1700000000000000000);
    EXPECT_GE(snapshot.uptime_ns, std::chrono::nanoseconds(2ms).count());
    EXPECT_EQ(snapshot.ticks_completed, 2u);
    EXPECT_EQ(*snapshot.current_tick, 1u);
    EXPECT_EQ(*snapshot.logical_time, 2.0);
    EXPECT_EQ(snapshot.last_tick_duration_ns, std::chrono::nanoseconds(5ms).count());
    EXPECT_EQ(step(snapshot, "a").state, StepState::ready);

    // Uptime stops when the run ends.
    metrics.set_workflow_state(WorkflowState::completed);
    const auto ended = metrics.snapshot().uptime_ns;
    std::this_thread::sleep_for(5ms);
    EXPECT_EQ(metrics.snapshot().uptime_ns, ended);
}

TEST(Metrics, TickStatisticsTrackEveryTick) {
    MetricsRegistry metrics;
    prepare(metrics);
    {
        const auto fresh = metrics.snapshot();
        EXPECT_EQ(fresh.total_tick_duration_ns, 0);
        EXPECT_EQ(fresh.min_tick_duration_ns, 0);
        EXPECT_EQ(fresh.max_tick_duration_ns, 0);
        EXPECT_EQ(fresh.mean_tick_duration_ns, 0.0);
    }
    metrics.record_tick(0, 1.0, 30ns);
    metrics.record_tick(1, 2.0, 10ns);
    metrics.record_tick(2, 3.0, 20ns);
    const auto snapshot = metrics.snapshot();
    EXPECT_EQ(snapshot.last_tick_duration_ns, 20);
    EXPECT_EQ(snapshot.total_tick_duration_ns, 60);
    EXPECT_EQ(snapshot.min_tick_duration_ns, 10);
    EXPECT_EQ(snapshot.max_tick_duration_ns, 30);
    EXPECT_DOUBLE_EQ(snapshot.mean_tick_duration_ns, 20.0);
    // A negative duration counts as 0.
    metrics.record_tick(3, 4.0, -5ns);
    const auto after = metrics.snapshot();
    EXPECT_EQ(after.last_tick_duration_ns, 0);
    EXPECT_EQ(after.total_tick_duration_ns, 60);
    EXPECT_EQ(after.min_tick_duration_ns, 0);
    EXPECT_DOUBLE_EQ(after.mean_tick_duration_ns, 15.0);
}

TEST(Metrics, TickPartsLeaveTheRemainderAsOther) {
    MetricsRegistry metrics;
    prepare(metrics);
    {
        const auto fresh = metrics.snapshot();
        EXPECT_EQ(fresh.timings.tick_inputs_ns, 0);
        EXPECT_EQ(fresh.timings.tick_steps_ns, 0);
        EXPECT_EQ(fresh.timings.tick_outputs_ns, 0);
        EXPECT_EQ(fresh.timings.tick_other_ns, 0);
    }
    TickParts parts;
    parts.inputs = 10ns;
    parts.steps = 50ns;
    parts.outputs = 15ns;
    metrics.record_tick(0, 1.0, 100ns, parts);
    auto snapshot = metrics.snapshot();
    EXPECT_EQ(snapshot.timings.tick_inputs_ns, 10);
    EXPECT_EQ(snapshot.timings.tick_steps_ns, 50);
    EXPECT_EQ(snapshot.timings.tick_outputs_ns, 15);
    EXPECT_EQ(snapshot.timings.tick_other_ns, 25);
    // The parts add up over the ticks. Parts that add up to more than the tick leave no
    // remainder, and a negative part counts as 0.
    TickParts more;
    more.inputs = 40ns;
    more.steps = 50ns;
    more.outputs = -3ns;
    metrics.record_tick(1, 2.0, 60ns, more);
    snapshot = metrics.snapshot();
    EXPECT_EQ(snapshot.timings.tick_inputs_ns, 50);
    EXPECT_EQ(snapshot.timings.tick_steps_ns, 100);
    EXPECT_EQ(snapshot.timings.tick_outputs_ns, 15);
    EXPECT_EQ(snapshot.timings.tick_other_ns, 25);
    EXPECT_EQ(snapshot.total_tick_duration_ns, 160);
    // A tick recorded without parts is all remainder.
    metrics.record_tick(2, 3.0, 7ns);
    EXPECT_EQ(metrics.snapshot().timings.tick_other_ns, 32);
}

TEST(Metrics, InvocationPartsAddUp) {
    MetricsRegistry metrics;
    prepare(metrics);
    {
        const StatusSnapshot before = metrics.snapshot();
        const InvocationTimings& fresh = step(before, "a").timings.invocations;
        EXPECT_EQ(fresh.prepare_ns, 0);
        EXPECT_EQ(fresh.module_ns, 0);
        EXPECT_EQ(fresh.validation_ns, 0);
    }
    InvocationTimings first;
    first.prepare_ns = 1;
    first.library_wait_ns = 2;
    first.transport_ns = 3;
    first.module_ns = 4;
    first.services_ns = 5;
    first.check_ns = 6;
    first.validation_ns = 7;
    InvocationTimings second;
    second.prepare_ns = 10;
    second.module_ns = 40;
    second.check_ns = -1; // counts as 0
    metrics.record_invocation("a", CallOutcome::succeeded, 100ns, 1, std::nullopt, first);
    metrics.record_invocation("a", CallOutcome::failed, 100ns, 2, std::nullopt, second);
    // Without parts, as the engine calls it today, nothing is added.
    metrics.record_invocation("a", CallOutcome::succeeded, 100ns, 3, std::nullopt);
    const auto snapshot = metrics.snapshot();
    const InvocationTimings& total = step(snapshot, "a").timings.invocations;
    EXPECT_EQ(total.prepare_ns, 11);
    EXPECT_EQ(total.library_wait_ns, 2);
    EXPECT_EQ(total.transport_ns, 3);
    EXPECT_EQ(total.module_ns, 44);
    EXPECT_EQ(total.services_ns, 5);
    EXPECT_EQ(total.check_ns, 6);
    EXPECT_EQ(total.validation_ns, 7);
    EXPECT_EQ(step(snapshot, "a").invocations, 3u);
    const InvocationTimings& other = step(snapshot, "b").timings.invocations;
    EXPECT_EQ(other.prepare_ns, 0);
    EXPECT_EQ(other.module_ns, 0);
}

TEST(Metrics, LifecycleCallsAreRecordedOnce) {
    MetricsRegistry metrics;
    prepare(metrics);
    {
        const StatusSnapshot before = metrics.snapshot();
        const auto& timings = step(before, "a").timings;
        EXPECT_FALSE(timings.load_ns.has_value());
        EXPECT_FALSE(timings.create.has_value());
        EXPECT_FALSE(timings.initialize.has_value());
        EXPECT_FALSE(timings.finalize.has_value());
        EXPECT_FALSE(timings.destroy.has_value());
    }
    CallTimings created;
    created.outcome = "succeeded";
    created.duration_ns = 900;
    created.library_wait_ns = 100;
    created.transport_ns = 200;
    created.module_ns = 500;
    created.services_ns = 50;
    metrics.record_call("a", LifecycleCall::create, created);
    CallTimings initialized;
    initialized.outcome = "failed";
    initialized.duration_ns = 40;
    initialized.module_ns = -7; // counts as 0
    metrics.record_call("a", LifecycleCall::initialize, initialized);
    metrics.record_load("a", 1234ns);
    const auto snapshot = metrics.snapshot();
    const auto& timings = step(snapshot, "a").timings;
    ASSERT_TRUE(timings.load_ns.has_value());
    EXPECT_EQ(*timings.load_ns, 1234);
    ASSERT_TRUE(timings.create.has_value());
    EXPECT_EQ(timings.create->outcome, "succeeded");
    EXPECT_EQ(timings.create->duration_ns, 900);
    EXPECT_EQ(timings.create->library_wait_ns, 100);
    EXPECT_EQ(timings.create->transport_ns, 200);
    EXPECT_EQ(timings.create->module_ns, 500);
    EXPECT_EQ(timings.create->services_ns, 50);
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_EQ(timings.initialize->outcome, "failed");
    EXPECT_EQ(timings.initialize->duration_ns, 40);
    EXPECT_EQ(timings.initialize->module_ns, 0);
    // A call not made yet is unset, and so is everything of a step that never got that far.
    EXPECT_FALSE(timings.finalize.has_value());
    EXPECT_FALSE(timings.destroy.has_value());
    EXPECT_FALSE(step(snapshot, "b").timings.create.has_value());
    EXPECT_FALSE(step(snapshot, "b").timings.load_ns.has_value());

    metrics.record_call("a", LifecycleCall::finalize, created);
    metrics.record_call("a", LifecycleCall::destroy, created);
    const StatusSnapshot after = metrics.snapshot();
    const auto& later = step(after, "a").timings;
    EXPECT_TRUE(later.finalize.has_value());
    EXPECT_TRUE(later.destroy.has_value());
    // A load is measured once: a negative duration counts as 0.
    metrics.record_load("b", -1ns);
    EXPECT_EQ(*step(metrics.snapshot(), "b").timings.load_ns, 0);
}

TEST(Metrics, ServiceTimesAccumulatePerKey) {
    MetricsRegistry metrics;
    prepare(metrics);
    EXPECT_TRUE(step(metrics.snapshot(), "a").timings.services.empty());
    ServiceTimings first;
    first.calls = 2;
    first.total_ns = 300;
    ServiceTimings second;
    second.calls = 1;
    second.total_ns = 50;
    second.lookups = 1;
    second.lookup_ns = 70;
    metrics.add_service_time("a", "praenora.simulation@0", first);
    metrics.add_service_time("a", "praenora.simulation@0", second);
    ServiceTimings lookup;
    lookup.lookups = 1;
    lookup.lookup_ns = 9;
    metrics.add_service_time("a", "praenora.model-conversion@0", lookup);
    ServiceTimings core;
    core.calls = 2;
    core.total_ns = 40;
    metrics.add_service_time("a", "praenora.sim-core@0", core);
    const auto snapshot = metrics.snapshot();
    const auto& services = step(snapshot, "a").timings.services;
    ASSERT_EQ(services.size(), 3u);
    // Sorted by key.
    EXPECT_EQ(services.begin()->first, "praenora.model-conversion@0");
    EXPECT_EQ(std::next(services.begin())->first, "praenora.sim-core@0");
    EXPECT_EQ(services.rbegin()->first, "praenora.simulation@0");
    EXPECT_EQ(services.at("praenora.sim-core@0").calls, 2u);
    EXPECT_EQ(services.at("praenora.sim-core@0").total_ns, 40);
    const ServiceTimings& simulation = services.at("praenora.simulation@0");
    EXPECT_EQ(simulation.calls, 3u);
    EXPECT_EQ(simulation.total_ns, 350);
    EXPECT_EQ(simulation.lookups, 1u);
    EXPECT_EQ(simulation.lookup_ns, 70);
    const ServiceTimings& conversion = services.at("praenora.model-conversion@0");
    EXPECT_EQ(conversion.calls, 0u);
    EXPECT_EQ(conversion.total_ns, 0);
    EXPECT_EQ(conversion.lookups, 1u);
    EXPECT_EQ(conversion.lookup_ns, 9);
    EXPECT_TRUE(step(snapshot, "b").timings.services.empty());
}

TEST(Metrics, RunPartsStartNull) {
    MetricsRegistry metrics;
    prepare(metrics);
    {
        const StatusSnapshot before = metrics.snapshot();
        const auto& timings = before.timings;
        EXPECT_FALSE(timings.open_ns.has_value());
        EXPECT_FALSE(timings.start_ns.has_value());
        EXPECT_FALSE(timings.providers_ns.has_value());
        EXPECT_FALSE(timings.teardown_ns.has_value());
    }
    metrics.set_run_part(RunPart::open, 11ns);
    metrics.set_run_part(RunPart::start, 22ns);
    metrics.set_run_part(RunPart::providers, 33ns);
    auto timings = metrics.snapshot().timings;
    EXPECT_EQ(timings.open_ns, std::optional<std::int64_t>(11));
    EXPECT_EQ(timings.start_ns, std::optional<std::int64_t>(22));
    EXPECT_EQ(timings.providers_ns, std::optional<std::int64_t>(33));
    EXPECT_FALSE(timings.teardown_ns.has_value());
    metrics.set_run_part(RunPart::teardown, -4ns);
    timings = metrics.snapshot().timings;
    EXPECT_EQ(timings.teardown_ns, std::optional<std::int64_t>(0));
}

TEST(Metrics, TimingTotalsSaturate) {
    // The parts and service times of calls into a module host come from its reports, whose amounts
    // may be as large as 2^63 - 1 ns and 2^53 - 1 calls: their totals stop there instead of
    // overflowing, the counts at the largest a status snapshot holds.
    MetricsRegistry metrics;
    prepare(metrics);
    constexpr std::int64_t largest = std::numeric_limits<std::int64_t>::max();
    InvocationTimings parts;
    parts.services_ns = largest;
    parts.transport_ns = largest;
    parts.module_ns = 5;
    for (int i = 0; i < 3; ++i) {
        metrics.record_invocation("a", CallOutcome::succeeded, 1ms, 1000, std::nullopt, parts);
    }
    ServiceTimings used;
    constexpr std::uint64_t count = (std::uint64_t{1} << 53) - 1;
    used.calls = count;
    used.total_ns = largest;
    used.lookups = count;
    used.lookup_ns = largest;
    for (int i = 0; i < 3; ++i) {
        metrics.add_service_time("a", "praenora.simulation@0", used);
    }
    const auto snapshot = metrics.snapshot();
    const auto& a = step(snapshot, "a");
    EXPECT_EQ(a.timings.invocations.services_ns, largest);
    EXPECT_EQ(a.timings.invocations.transport_ns, largest);
    EXPECT_EQ(a.timings.invocations.module_ns, 15);
    const ServiceTimings& simulation = a.timings.services.at("praenora.simulation@0");
    EXPECT_EQ(simulation.calls, count);
    EXPECT_EQ(simulation.total_ns, largest);
    EXPECT_EQ(simulation.lookups, count);
    EXPECT_EQ(simulation.lookup_ns, largest);
    expect_valid_status_document(json::parse(snapshot.to_json()));
}

TEST(Metrics, UnknownStepIsRefused) {
    MetricsRegistry metrics;
    prepare(metrics);
    const auto refused = [](const std::function<void()>& call) {
        try {
            call();
            ADD_FAILURE() << "an unregistered step was accepted";
        } catch (const praenora::Error& e) {
            EXPECT_EQ(e.code(), ErrorCode::INVALID_ARGUMENT);
        }
    };
    refused([&] {
        metrics.record_invocation("zz", CallOutcome::succeeded, 1ms, 1, std::nullopt,
                                  InvocationTimings{});
    });
    refused([&] { metrics.record_call("zz", LifecycleCall::create, CallTimings{}); });
    refused([&] { metrics.record_load("zz", 1ms); });
    refused([&] { metrics.add_service_time("zz", "praenora.simulation@0", ServiceTimings{}); });
    // Nothing was added to the steps that exist.
    const auto snapshot = metrics.snapshot();
    EXPECT_FALSE(step(snapshot, "a").timings.create.has_value());
    EXPECT_TRUE(step(snapshot, "a").timings.services.empty());
}

TEST(Metrics, SnapshotIsConsistentUnderConcurrency) {
    MetricsRegistry metrics;
    prepare(metrics);
    constexpr int kWriters = 4;
    constexpr int kPerWriter = 2500; // 10k operations in all
    std::atomic<int> running{kWriters};
    std::vector<std::thread> writers;
    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&metrics, &running, w] {
            const std::string id = w % 2 == 0 ? "a" : "b";
            for (int i = 0; i < kPerWriter; ++i) {
                const auto outcome = static_cast<CallOutcome>(i % 4);
                metrics.record_invocation(id, outcome, std::chrono::nanoseconds(i % 7 + 1), i,
                                          std::nullopt);
                if (i % 100 == 0) {
                    metrics.set_step_state(id, StepState::busy);
                    metrics.record_tick(static_cast<std::uint64_t>(i), i * 0.5, 1us);
                }
            }
            --running;
        });
    }
    std::uint64_t last_seen = 0;
    int snapshots = 0;
    while (running.load() > 0 || snapshots == 0) {
        const auto snapshot = metrics.snapshot();
        std::uint64_t total = 0;
        for (const auto& status : snapshot.steps) {
            EXPECT_EQ(status.invocations,
                      status.succeeded + status.failed + status.timed_out + status.cancelled);
            EXPECT_GE(status.total_duration_ns, static_cast<std::int64_t>(status.invocations));
            if (status.invocations > 0) {
                EXPECT_LE(status.min_duration_ns, status.max_duration_ns);
                EXPECT_NEAR(status.mean_duration_ns,
                            static_cast<double>(status.total_duration_ns) /
                                static_cast<double>(status.invocations),
                            1e-6);
            }
            total += status.invocations;
        }
        EXPECT_GE(total, last_seen);
        last_seen = total;
        (void)snapshot.to_json();
        ++snapshots;
    }
    for (auto& writer : writers) {
        writer.join();
    }
    const auto final_snapshot = metrics.snapshot();
    std::int64_t expected_duration = 0;
    for (int i = 0; i < kPerWriter; ++i) {
        expected_duration += i % 7 + 1;
    }
    for (const auto& status : final_snapshot.steps) {
        EXPECT_EQ(status.invocations, 2u * kPerWriter);
        EXPECT_EQ(status.succeeded, 2u * kPerWriter / 4);
        EXPECT_EQ(status.failed, 2u * kPerWriter / 4);
        EXPECT_EQ(status.timed_out, 2u * kPerWriter / 4);
        EXPECT_EQ(status.cancelled, 2u * kPerWriter / 4);
        EXPECT_EQ(status.total_duration_ns, 2 * expected_duration);
        EXPECT_EQ(status.min_duration_ns, 1);
        EXPECT_EQ(status.max_duration_ns, 7);
    }
    EXPECT_GT(snapshots, 0);
}

TEST(Health, Rules) {
    const auto with = [](WorkflowState state, auto&& change) {
        StatusSnapshot snapshot;
        snapshot.state = state;
        StepStatus status;
        status.step = "a";
        status.module_name = "fx-echo";
        status.module_version = "0.1.0";
        status.state = StepState::ready;
        snapshot.steps.push_back(status);
        change(snapshot);
        return compute_health(snapshot);
    };
    const auto unchanged = [](StatusSnapshot&) {};
    struct Case {
        const char* name;
        Health expected;
        Health actual;
    };
    const Case cases[] = {
        {"created", Health::unknown, with(WorkflowState::created, unchanged)},
        {"starting", Health::unknown, with(WorkflowState::starting, unchanged)},
        {"ready", Health::healthy, with(WorkflowState::ready, unchanged)},
        {"running", Health::healthy, with(WorkflowState::running, unchanged)},
        {"completed", Health::healthy, with(WorkflowState::completed, unchanged)},
        {"after a timeout", Health::degraded,
         with(WorkflowState::running, [](StatusSnapshot& s) { s.steps[0].timed_out = 1; })},
        {"after a cancellation", Health::degraded,
         with(WorkflowState::running, [](StatusSnapshot& s) { s.steps[0].cancelled = 1; })},
        {"after a counted failure", Health::degraded,
         with(WorkflowState::completed, [](StatusSnapshot& s) { s.steps[0].failed = 1; })},
        {"stopping", Health::degraded, with(WorkflowState::stopping, unchanged)},
        {"stopped", Health::degraded, with(WorkflowState::stopped, unchanged)},
        {"after a status-file write error", Health::degraded,
         with(WorkflowState::running,
              [](StatusSnapshot& s) {
                  s.last_error = error_record(ErrorCode::IO_ERROR, "cannot write", {}, 1);
              })},
        {"failed", Health::unhealthy, with(WorkflowState::failed, unchanged)},
        {"failed after a timeout", Health::unhealthy,
         with(WorkflowState::failed, [](StatusSnapshot& s) { s.steps[0].timed_out = 1; })},
        {"an instance failed", Health::unhealthy,
         with(WorkflowState::running,
              [](StatusSnapshot& s) { s.steps[0].state = StepState::failed; })},
        {"an instance is unresponsive", Health::unhealthy,
         with(WorkflowState::stopping,
              [](StatusSnapshot& s) { s.steps[0].state = StepState::unresponsive; })},
        {"an instance crashed", Health::unhealthy,
         with(WorkflowState::stopping,
              [](StatusSnapshot& s) { s.steps[0].state = StepState::crashed; })},
    };
    for (const Case& c : cases) {
        EXPECT_EQ(praenora::to_string(c.actual), praenora::to_string(c.expected)) << c.name;
    }
    // Snapshots carry their health.
    MetricsRegistry metrics;
    prepare(metrics);
    EXPECT_EQ(metrics.snapshot().health, Health::unknown);
    metrics.set_workflow_state(WorkflowState::running);
    EXPECT_EQ(metrics.snapshot().health, Health::healthy);
    metrics.record_invocation("b", CallOutcome::timed_out, 1ms, 1, std::nullopt);
    EXPECT_EQ(metrics.snapshot().health, Health::degraded);
    metrics.set_workflow_state(WorkflowState::failed);
    EXPECT_EQ(metrics.snapshot().health, Health::unhealthy);
}

TEST(StatusJson, ValidatesAgainstSchema) {
    // Before anything happened.
    MetricsRegistry fresh;
    fresh.set_run_info("test.chain", "0.1.0", "");
    const json minimal = json::parse(fresh.snapshot().to_json());
    expect_valid_status_document(minimal);
    EXPECT_EQ(minimal.at("kind"), "status-snapshot");
    EXPECT_EQ(minimal.at("format_version"), "0.1.0");
    EXPECT_EQ(minimal.at("steps"), json::array());
    const json& idle = minimal.at("workflow");
    EXPECT_EQ(idle.at("state"), "created");
    EXPECT_EQ(idle.at("health"), "unknown");
    EXPECT_EQ(idle.at("started_at"), nullptr);
    EXPECT_EQ(idle.at("current_tick"), nullptr);
    EXPECT_EQ(idle.at("logical_time"), nullptr);
    EXPECT_EQ(idle.at("last_error"), nullptr);

    // In the middle of a run with errors.
    MetricsRegistry metrics;
    prepare(metrics);
    const std::int64_t started = 1700000000123456789;
    metrics.mark_started(started);
    metrics.set_workflow_state(WorkflowState::running);
    metrics.set_step_state("a", StepState::ready);
    metrics.set_step_state("b", StepState::busy);
    metrics.record_invocation("a", CallOutcome::succeeded, 1500ns, started + 10, std::nullopt);
    metrics.record_invocation("a", CallOutcome::failed, 2500ns, started + 20,
                              error_record(ErrorCode::STEP_FAILED, "a failed: r\xC3\xA9sum\xC3\xA9",
                                           3, started + 20,
                                           R"({"code":10001,"message":"bad row","details":{}})"));
    metrics.record_invocation(
        "b", CallOutcome::failed, 1ns, started + 30,
        error_record(ErrorCode::STEP_FAILED, "not JSON", std::nullopt, 0, "{oops"));
    metrics.record_tick(3, 4.0, 1200us);
    metrics.set_last_error(error_record(ErrorCode::IO_ERROR, "cannot write status", {}, started));
    const auto snapshot = metrics.snapshot();
    const json document = json::parse(snapshot.to_json());
    expect_valid_status_document(document);

    const std::regex rfc3339(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{9}Z$)");
    EXPECT_TRUE(std::regex_match(document.at("generated_at").get<std::string>(), rfc3339));
    EXPECT_EQ(document.at("runtime_version"), praenora::version_info().runtime);
    EXPECT_EQ(document.at("pid"), praenora::detail::current_process_id());
    const json& workflow = document.at("workflow");
    EXPECT_EQ(workflow.at("name"), "test.chain");
    EXPECT_EQ(workflow.at("fingerprint"), kFingerprint);
    EXPECT_EQ(workflow.at("state"), "running");
    EXPECT_EQ(workflow.at("health"), "degraded");
    EXPECT_EQ(workflow.at("started_at"), "2023-11-14T22:13:20.123456789Z");
    EXPECT_EQ(workflow.at("ticks_completed"), 4);
    EXPECT_EQ(workflow.at("current_tick"), 3);
    EXPECT_EQ(workflow.at("logical_time"), 4.0);
    EXPECT_EQ(workflow.at("last_tick_duration_ns"), 1200000);
    EXPECT_EQ(workflow.at("last_error").at("name"), "IO_ERROR");
    EXPECT_EQ(workflow.at("last_error").at("code"), 9);

    const json& a = document.at("steps").at(0);
    EXPECT_EQ(a.at("step"), "a");
    EXPECT_EQ(a.at("state"), "ready");
    EXPECT_EQ(a.at("invocations"), 2);
    EXPECT_EQ(a.at("total_duration_ns"), 4000);
    EXPECT_EQ(a.at("mean_duration_ns"), 2000.0);
    EXPECT_EQ(a.at("last_success_at"), "2023-11-14T22:13:20.123456799Z");
    json expected_error = json::parse(R"({"code":700,"name":"STEP_FAILED","tick":3,
                                          "at":"2023-11-14T22:13:20.123456809Z",
                                          "cause":{"code":10001,"message":"bad row",
                                                   "details":{}},
                                          "location":null,"details":null})");
    expected_error["message"] = "a failed: r\xC3\xA9sum\xC3\xA9";
    EXPECT_EQ(a.at("last_error"), expected_error);
    const json& b = document.at("steps").at(1);
    EXPECT_EQ(b.at("state"), "busy");
    EXPECT_EQ(b.at("last_success_at"), nullptr);
    // A cause that is not a JSON object is kept as text; an unset time is null.
    EXPECT_EQ(b.at("last_error").at("cause"), json::parse(R"({"text":"{oops"})"));
    EXPECT_EQ(b.at("last_error").at("at"), nullptr);
    EXPECT_EQ(b.at("last_error").at("tick"), nullptr);

    // A step whose module host crashed.
    metrics.set_step_state("b", StepState::crashed);
    const json crashed = json::parse(metrics.snapshot().to_json());
    expect_valid_status_document(crashed);
    EXPECT_EQ(crashed.at("steps").at(1).at("state"), "crashed");
}

TEST(StatusJson, WritesEveryTimingKey) {
    // Nothing measured: every key is there, null where the part is not measured yet.
    MetricsRegistry metrics;
    prepare(metrics);
    const json fresh = json::parse(metrics.snapshot().to_json());
    expect_valid_status_document(fresh);
    const json& workflow = fresh.at("workflow");
    for (const char* key : {"total_tick_duration_ns", "min_tick_duration_ns",
                            "max_tick_duration_ns"}) {
        EXPECT_EQ(workflow.at(key), 0) << key;
    }
    EXPECT_TRUE(workflow.at("mean_tick_duration_ns").is_number());
    EXPECT_EQ(workflow.at("mean_tick_duration_ns"), 0.0);
    const json& run = workflow.at("timings");
    EXPECT_EQ(run.size(), 8u);
    for (const char* key : {"open_ns", "start_ns", "providers_ns", "teardown_ns"}) {
        ASSERT_TRUE(run.contains(key)) << key;
        EXPECT_EQ(run.at(key), nullptr) << key;
    }
    for (const char* key : {"tick_inputs_ns", "tick_steps_ns", "tick_outputs_ns",
                            "tick_other_ns"}) {
        ASSERT_TRUE(run.contains(key)) << key;
        EXPECT_EQ(run.at(key), 0) << key;
    }
    const json& idle = fresh.at("steps").at(0).at("timings");
    EXPECT_EQ(idle.size(), 4u);
    EXPECT_EQ(idle.at("load_ns"), nullptr);
    ASSERT_TRUE(idle.at("calls").is_object());
    EXPECT_EQ(idle.at("calls").size(), 4u);
    for (const char* call : {"create", "initialize", "finalize", "destroy"}) {
        ASSERT_TRUE(idle.at("calls").contains(call)) << call;
        EXPECT_EQ(idle.at("calls").at(call), nullptr) << call;
    }
    const json& zeros = idle.at("invocations");
    EXPECT_EQ(zeros.size(), 7u);
    for (const char* key : {"prepare_ns", "library_wait_ns", "transport_ns", "module_ns",
                            "services_ns", "check_ns", "validation_ns"}) {
        ASSERT_TRUE(zeros.contains(key)) << key;
        EXPECT_EQ(zeros.at(key), 0) << key;
    }
    EXPECT_EQ(idle.at("services"), json::object());

    // Everything measured.
    metrics.mark_started(1700000000000000000);
    metrics.set_run_part(RunPart::open, 1000ns);
    metrics.set_run_part(RunPart::start, 2000ns);
    metrics.set_run_part(RunPart::providers, 300ns);
    metrics.set_run_part(RunPart::teardown, 4000ns);
    TickParts parts;
    parts.inputs = 10ns;
    parts.steps = 50ns;
    parts.outputs = 15ns;
    metrics.record_tick(0, 1.0, 100ns, parts);
    metrics.record_tick(1, 2.0, 80ns, parts);
    metrics.record_load("a", 700ns);
    CallTimings call;
    call.outcome = "succeeded";
    call.duration_ns = 900;
    call.library_wait_ns = 100;
    call.transport_ns = 200;
    call.module_ns = 500;
    call.services_ns = 50;
    metrics.record_call("a", LifecycleCall::create, call);
    call.outcome = "timed_out";
    metrics.record_call("a", LifecycleCall::finalize, call);
    InvocationTimings invocation;
    invocation.prepare_ns = 1;
    invocation.library_wait_ns = 2;
    invocation.transport_ns = 3;
    invocation.module_ns = 4;
    invocation.services_ns = 5;
    invocation.check_ns = 6;
    invocation.validation_ns = 7;
    metrics.record_invocation("a", CallOutcome::succeeded, 100ns, 1, std::nullopt, invocation);
    ServiceTimings service;
    service.calls = 3;
    service.total_ns = 90;
    service.lookups = 1;
    service.lookup_ns = 8;
    metrics.add_service_time("a", "praenora.simulation@0", service);
    metrics.add_service_time("a", "praenora.model-conversion@0", service);
    metrics.add_service_time("a", "praenora.sim-core@0", service);
    const json full = json::parse(metrics.snapshot().to_json());
    expect_valid_status_document(full);
    const json& measured = full.at("workflow");
    EXPECT_EQ(measured.at("total_tick_duration_ns"), 180);
    EXPECT_EQ(measured.at("min_tick_duration_ns"), 80);
    EXPECT_EQ(measured.at("max_tick_duration_ns"), 100);
    EXPECT_EQ(measured.at("mean_tick_duration_ns"), 90.0);
    EXPECT_EQ(measured.at("timings"),
              json::parse(R"({"open_ns":1000,"start_ns":2000,"providers_ns":300,
                              "teardown_ns":4000,"tick_inputs_ns":20,"tick_steps_ns":100,
                              "tick_outputs_ns":30,"tick_other_ns":30})"));
    const json& timings = full.at("steps").at(0).at("timings");
    EXPECT_EQ(timings.at("load_ns"), 700);
    EXPECT_EQ(timings.at("calls").at("create"),
              json::parse(R"({"outcome":"succeeded","duration_ns":900,"library_wait_ns":100,
                              "transport_ns":200,"module_ns":500,"services_ns":50})"));
    EXPECT_EQ(timings.at("calls").at("finalize").at("outcome"), "timed_out");
    EXPECT_EQ(timings.at("calls").at("initialize"), nullptr);
    EXPECT_EQ(timings.at("calls").at("destroy"), nullptr);
    EXPECT_EQ(timings.at("invocations"),
              json::parse(R"({"prepare_ns":1,"library_wait_ns":2,"transport_ns":3,"module_ns":4,
                              "services_ns":5,"check_ns":6,"validation_ns":7})"));
    EXPECT_EQ(timings.at("services"),
              json::parse(R"({"praenora.model-conversion@0":{"calls":3,"total_ns":90,
                                                              "lookups":1,"lookup_ns":8},
                              "praenora.sim-core@0":{"calls":3,"total_ns":90,
                                                     "lookups":1,"lookup_ns":8},
                              "praenora.simulation@0":{"calls":3,"total_ns":90,
                                                       "lookups":1,"lookup_ns":8}})"));
    // The second step has none of it.
    EXPECT_EQ(full.at("steps").at(1).at("timings").at("load_ns"), nullptr);
}

TEST(StatusJson, CallOutcomeNamesAreTheSchemasOutcomes) {
    // A lifecycle call's outcome is to_string() of its CallOutcome: every one is a name that the
    // status-snapshot schema lists, in the schema's order, and the schema lists no other.
    const json schema = json::parse(praenora::detail::SchemaRegistry::builtin().text_for_kind(
        "status-snapshot", praenora::detail::parse_semver("0.1.0")));
    const json& names =
        schema.at("$defs").at("call_timings").at("properties").at("outcome").at("enum");
    std::vector<std::string> outcomes;
    for (const CallOutcome outcome :
         {CallOutcome::succeeded, CallOutcome::failed, CallOutcome::timed_out,
          CallOutcome::cancelled, CallOutcome::unresponsive, CallOutcome::refused,
          CallOutcome::crashed}) {
        outcomes.push_back(praenora::detail::to_string(outcome));
    }
    EXPECT_EQ(json(outcomes), names);
}

TEST(StatusJson, ErrorRecordKeepsTheLocationAndDetailsOfItsError) {
    using praenora::Error;
    using praenora::SourceLocation;
    using praenora::detail::error_record_json;
    using praenora::detail::error_record_of;

    SourceLocation where;
    where.file = "out/outputs/result.jsonl";
    where.line = 4;
    where.column = 2;
    where.pointer = "/data/0";
    const Error error(ErrorCode::IO_ERROR, "cannot write 'result'", where,
                      R"({"path":"out/outputs/result.jsonl","bytes":12})");
    const std::int64_t at = 1700000000123456789;
    const ErrorRecord record = error_record_of(error, 7, at);
    EXPECT_EQ(record.code, ErrorCode::IO_ERROR);
    EXPECT_EQ(record.message, "cannot write 'result'");
    EXPECT_EQ(record.tick, std::optional<std::uint64_t>(7));
    EXPECT_EQ(record.at_unix_ns, at);
    EXPECT_EQ(record.cause_json, "");
    EXPECT_EQ(record.location.file, where.file);
    EXPECT_EQ(record.location.line, 4);
    EXPECT_EQ(record.location.column, 2);
    EXPECT_EQ(record.location.pointer, "/data/0");
    EXPECT_EQ(record.details_json, error.details_json());

    EXPECT_EQ(error_record_json(record),
              json::parse(R"({"code":9,"name":"IO_ERROR","message":"cannot write 'result'",
                              "tick":7,"at":"2023-11-14T22:13:20.123456789Z","cause":null,
                              "location":{"file":"out/outputs/result.jsonl","line":4,
                                          "column":2,"pointer":"/data/0"},
                              "details":{"path":"out/outputs/result.jsonl","bytes":12}})"));

    // Only the parts of a location that are set are written (a column only with a line), and a
    // location with none is null; so are details that are empty or an empty object, while text
    // that is not a JSON object is kept as text.
    const auto shown = [](SourceLocation location, std::string details) {
        ErrorRecord partial;
        partial.code = ErrorCode::INTERNAL;
        partial.location = std::move(location);
        partial.details_json = std::move(details);
        const json document = error_record_json(partial);
        return std::make_pair(document.at("location"), document.at("details"));
    };
    SourceLocation column_only;
    column_only.column = 3;
    column_only.pointer = "/a";
    EXPECT_EQ(shown(column_only, "{}"), std::make_pair(json({{"pointer", "/a"}}), json(nullptr)));
    EXPECT_EQ(shown({}, ""), std::make_pair(json(nullptr), json(nullptr)));
    EXPECT_EQ(shown({}, "[1]"), std::make_pair(json(nullptr), json({{"text", "[1]"}})));
    EXPECT_EQ(shown({}, "{oops"), std::make_pair(json(nullptr), json({{"text", "{oops"}})));
    // A record built by hand (not from an Error) has neither.
    EXPECT_EQ(shown(ErrorRecord{}.location, ErrorRecord{}.details_json),
              std::make_pair(json(nullptr), json(nullptr)));

    // Both appear in the status snapshot, the workflow's last error and a step's alike.
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.set_step_error("a", record);
    metrics.set_last_error(record);
    const json document = json::parse(metrics.snapshot().to_json());
    expect_valid_status_document(document);
    EXPECT_EQ(document.at("workflow").at("last_error"), error_record_json(record));
    EXPECT_EQ(document.at("steps").at(0).at("last_error"), error_record_json(record));
}

TEST(MetricsJson, HasOtelStyleNames) {
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.mark_started(1700000000000000000);
    metrics.set_workflow_state(WorkflowState::running);
    metrics.record_invocation("a", CallOutcome::succeeded, 30ns, 1, std::nullopt);
    metrics.record_invocation("a", CallOutcome::succeeded, 10ns, 2, std::nullopt);
    metrics.record_invocation("a", CallOutcome::timed_out, 20ns, 3, std::nullopt);
    metrics.record_tick(0, 1.0, 7us);
    const json document = json::parse(metrics_json(metrics.snapshot()));
    ASSERT_TRUE(document.at("metrics").is_array());

    const std::regex otel_name(R"(^praenora(\.[a-z][a-z0-9_]*)+$)");
    std::set<std::string> names;
    for (const json& point : document.at("metrics")) {
        const std::string name = point.at("name").get<std::string>();
        names.insert(name);
        EXPECT_TRUE(std::regex_match(name, otel_name)) << name;
        EXPECT_TRUE(point.at("unit").is_string()) << point.dump();
        const std::string kind = point.at("kind").get<std::string>();
        EXPECT_TRUE(kind == "counter" || kind == "gauge" || kind == "summary") << point.dump();
        EXPECT_TRUE(point.at("attributes").is_object()) << point.dump();
        EXPECT_NE(point.contains("value"), point.contains("summary")) << point.dump();
    }
    // Nothing was measured of the calls, the module loads, the services, the start and the
    // teardown, so no point is there for them.
    EXPECT_EQ(names, (std::set<std::string>{
                         "praenora.step.invocations", "praenora.step.invocation.duration",
                         "praenora.step.invocation.time", "praenora.workflow.ticks",
                         "praenora.workflow.tick.duration", "praenora.workflow.tick.time",
                         "praenora.workflow.uptime"}));

    // One invocation counter per step and outcome, zeros included.
    std::map<std::string, json> counters;
    json summary_a;
    for (const json& point : document.at("metrics")) {
        const json& attributes = point.at("attributes");
        if (point.at("name") == "praenora.step.invocations") {
            EXPECT_EQ(point.at("kind"), "counter");
            counters[attributes.at("praenora.step").get<std::string>() + "/" +
                     attributes.at("praenora.outcome").get<std::string>()] = point.at("value");
            EXPECT_EQ(attributes.at("praenora.module"),
                      attributes.at("praenora.step") == "a" ? "fx-echo@0.1.0" : "fx-slow@0.1.0");
        }
        if (point.at("name") == "praenora.step.invocation.duration" &&
            attributes.at("praenora.step") == "a") {
            EXPECT_EQ(point.at("unit"), "ns");
            EXPECT_EQ(point.at("kind"), "summary");
            summary_a = point.at("summary");
        }
        if (point.at("name") == "praenora.workflow.ticks") {
            EXPECT_EQ(point.at("value"), 1);
        }
        if (point.at("name") == "praenora.workflow.tick.duration") {
            EXPECT_EQ(point.at("kind"), "summary");
            EXPECT_EQ(point.at("unit"), "ns");
            EXPECT_EQ(point.at("summary"),
                      json::parse(R"({"count":1,"sum":7000,"min":7000,"max":7000,"last":7000})"));
        }
    }
    EXPECT_EQ(counters.size(), 8u);
    EXPECT_EQ(counters.at("a/succeeded"), 2);
    EXPECT_EQ(counters.at("a/timed_out"), 1);
    EXPECT_EQ(counters.at("a/failed"), 0);
    EXPECT_EQ(counters.at("b/cancelled"), 0);
    EXPECT_EQ(summary_a, json::parse(R"({"count":3,"sum":60,"min":10,"max":30,"last":20})"));
}

// Every attribute key of a point carries the prefix praenora.: the step points have
// praenora.step, praenora.module and (the counters) praenora.outcome, the workflow points
// praenora.workflow, the points of the parts praenora.part, and nothing else.
TEST(MetricsJson, EveryAttributeKeyHasThePrefix) {
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.mark_started(1700000000000000000);
    metrics.set_workflow_state(WorkflowState::running);
    metrics.record_invocation("a", CallOutcome::succeeded, 10ns, 1, std::nullopt);
    metrics.record_tick(0, 1.0, 7us);
    const json document = json::parse(metrics_json(metrics.snapshot()));
    std::vector<json> counters, summaries, workflow_points;
    for (const json& point : document.at("metrics")) {
        const json& attributes = point.at("attributes");
        for (const auto& attribute : attributes.items()) {
            EXPECT_EQ(attribute.key().rfind("praenora.", 0), 0u) << point.dump();
        }
        const std::string name = point.at("name").get<std::string>();
        if (name == "praenora.step.invocations") {
            counters.push_back(attributes);
        } else if (name == "praenora.step.invocation.duration") {
            summaries.push_back(attributes);
        } else if (name == "praenora.step.invocation.time") {
            EXPECT_EQ(attributes.size(), 3u) << point.dump();
            EXPECT_TRUE(attributes.contains("praenora.part")) << point.dump();
        } else if (name == "praenora.workflow.tick.time") {
            EXPECT_EQ(attributes.size(), 2u) << point.dump();
            EXPECT_TRUE(attributes.contains("praenora.part")) << point.dump();
        } else {
            workflow_points.push_back(attributes);
        }
    }
    ASSERT_EQ(counters.size(), 8u);
    EXPECT_EQ(counters.front(), json({{"praenora.step", "a"},
                                      {"praenora.module", "fx-echo@0.1.0"},
                                      {"praenora.outcome", "succeeded"}}));
    EXPECT_EQ(counters.back(), json({{"praenora.step", "b"},
                                     {"praenora.module", "fx-slow@0.1.0"},
                                     {"praenora.outcome", "cancelled"}}));
    EXPECT_EQ(
        summaries,
        (std::vector<json>{json({{"praenora.step", "a"}, {"praenora.module", "fx-echo@0.1.0"}}),
                           json({{"praenora.step", "b"}, {"praenora.module", "fx-slow@0.1.0"}})}));
    ASSERT_EQ(workflow_points.size(), 3u);
    for (const json& attributes : workflow_points) {
        EXPECT_EQ(attributes, json({{"praenora.workflow", "test.chain@0.1.0"}}));
    }
}

namespace {

// The points of `snapshot`'s metrics_json() named `name`, in their order.
std::vector<json> points_named(const StatusSnapshot& snapshot, const std::string& name) {
    std::vector<json> found;
    const json document = json::parse(metrics_json(snapshot));
    for (const json& point : document.at("metrics")) {
        if (point.at("name") == name) {
            found.push_back(point);
        }
    }
    return found;
}

CallTimings call_timings(std::int64_t duration_ns) {
    CallTimings call;
    call.outcome = "succeeded";
    call.duration_ns = duration_ns;
    return call;
}

} // namespace

TEST(MetricsJson, InvocationTimePointPerPart) {
    MetricsRegistry metrics;
    prepare(metrics);
    InvocationTimings parts;
    parts.prepare_ns = 1;
    parts.library_wait_ns = 2;
    parts.transport_ns = 3;
    parts.module_ns = 4;
    parts.services_ns = 5;
    parts.check_ns = 6;
    parts.validation_ns = 7;
    metrics.record_invocation("a", CallOutcome::succeeded, 100ns, 1, std::nullopt, parts);
    metrics.record_invocation("a", CallOutcome::succeeded, 100ns, 2, std::nullopt, parts);

    // Seven points per step, in the order of the parts, zeros included (step b was never invoked).
    const std::vector<json> points =
        points_named(metrics.snapshot(), "praenora.step.invocation.time");
    ASSERT_EQ(points.size(), 14u);
    const char* part_names[] = {"prepare",  "library_wait", "transport", "module",
                                "services", "check",        "validation"};
    for (std::size_t i = 0; i < 14; ++i) {
        const json& point = points[i];
        const bool first_step = i < 7;
        EXPECT_EQ(point.at("kind"), "counter") << point.dump();
        EXPECT_EQ(point.at("unit"), "ns") << point.dump();
        EXPECT_EQ(point.at("attributes"),
                  json({{"praenora.step", first_step ? "a" : "b"},
                        {"praenora.module", first_step ? "fx-echo@0.1.0" : "fx-slow@0.1.0"},
                        {"praenora.part", part_names[i % 7]}}))
            << point.dump();
        // Each part's total over the two invocations.
        EXPECT_EQ(point.at("value"), first_step ? 2 * static_cast<std::int64_t>(i + 1) : 0)
            << point.dump();
    }
}

TEST(MetricsJson, CallDurationOnlyForCallsMade) {
    MetricsRegistry metrics;
    prepare(metrics);
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.step.call.duration").empty());

    metrics.record_call("a", LifecycleCall::create, call_timings(900));
    metrics.record_call("a", LifecycleCall::finalize, call_timings(300));
    const std::vector<json> points =
        points_named(metrics.snapshot(), "praenora.step.call.duration");
    ASSERT_EQ(points.size(), 2u);
    EXPECT_EQ(points[0].at("kind"), "gauge");
    EXPECT_EQ(points[0].at("unit"), "ns");
    EXPECT_EQ(points[0].at("attributes"), json({{"praenora.step", "a"},
                                                {"praenora.module", "fx-echo@0.1.0"},
                                                {"praenora.call", "create"}}));
    EXPECT_EQ(points[0].at("value"), 900);
    EXPECT_EQ(points[1].at("attributes").at("praenora.call"), "finalize");
    EXPECT_EQ(points[1].at("value"), 300);

    // The other calls follow in the order create, initialize, finalize, destroy.
    metrics.record_call("a", LifecycleCall::destroy, call_timings(40));
    metrics.record_call("a", LifecycleCall::initialize, call_timings(500));
    metrics.record_call("b", LifecycleCall::create, call_timings(0));
    std::vector<std::string> seen;
    for (const json& point : points_named(metrics.snapshot(), "praenora.step.call.duration")) {
        seen.push_back(point.at("attributes").at("praenora.step").get<std::string>() + "/" +
                       point.at("attributes").at("praenora.call").get<std::string>());
    }
    EXPECT_EQ(seen, (std::vector<std::string>{"a/create", "a/initialize", "a/finalize",
                                               "a/destroy", "b/create"}));
}

TEST(MetricsJson, LoadDurationOnceMeasured) {
    MetricsRegistry metrics;
    prepare(metrics);
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.step.load.duration").empty());

    metrics.record_load("b", 700ns);
    const std::vector<json> points =
        points_named(metrics.snapshot(), "praenora.step.load.duration");
    ASSERT_EQ(points.size(), 1u);
    EXPECT_EQ(points[0].at("kind"), "gauge");
    EXPECT_EQ(points[0].at("unit"), "ns");
    EXPECT_EQ(points[0].at("attributes"), json({{"praenora.step", "b"},
                                                {"praenora.module", "fx-slow@0.1.0"}}));
    EXPECT_EQ(points[0].at("value"), 700);

    // A load that took no time is measured all the same.
    metrics.record_load("a", 0ns);
    EXPECT_EQ(points_named(metrics.snapshot(), "praenora.step.load.duration").size(), 2u);
}

TEST(MetricsJson, ServicePointsPerService) {
    MetricsRegistry metrics;
    prepare(metrics);
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.step.service.calls").empty());
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.step.service.time").empty());

    ServiceTimings simulation;
    simulation.calls = 3;
    simulation.total_ns = 90;
    simulation.lookups = 1;
    simulation.lookup_ns = 8;
    ServiceTimings conversion;
    conversion.calls = 0;
    conversion.total_ns = 0;
    conversion.lookups = 2;
    conversion.lookup_ns = 5;
    ServiceTimings core;
    core.calls = 2;
    core.total_ns = 40;
    core.lookups = 1;
    core.lookup_ns = 3;
    metrics.add_service_time("a", "praenora.simulation@0", simulation);
    metrics.add_service_time("a", "praenora.model-conversion@0", conversion);
    metrics.add_service_time("a", "praenora.sim-core@0", core);

    // One point of each name per service of the step, in the order of the keys; the lookups are
    // in no point.
    const StatusSnapshot snapshot = metrics.snapshot();
    const std::vector<json> calls = points_named(snapshot, "praenora.step.service.calls");
    const std::vector<json> time = points_named(snapshot, "praenora.step.service.time");
    ASSERT_EQ(calls.size(), 3u);
    ASSERT_EQ(time.size(), 3u);
    const std::pair<const char*, std::pair<int, int>> expected[] = {
        {"praenora.model-conversion@0", {0, 0}},
        {"praenora.sim-core@0", {2, 40}},
        {"praenora.simulation@0", {3, 90}}};
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(calls[i].at("kind"), "counter");
        EXPECT_EQ(calls[i].at("unit"), "{call}");
        EXPECT_EQ(calls[i].at("attributes"), json({{"praenora.step", "a"},
                                                   {"praenora.module", "fx-echo@0.1.0"},
                                                   {"praenora.service", expected[i].first}}));
        EXPECT_EQ(calls[i].at("value"), expected[i].second.first);
        EXPECT_EQ(time[i].at("kind"), "counter");
        EXPECT_EQ(time[i].at("unit"), "ns");
        EXPECT_EQ(time[i].at("attributes"), calls[i].at("attributes"));
        EXPECT_EQ(time[i].at("value"), expected[i].second.second);
    }
}

TEST(MetricsJson, TickDurationIsASummary) {
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.mark_started(1700000000000000000);
    metrics.record_tick(0, 1.0, 100ns);
    metrics.record_tick(1, 2.0, 40ns);
    metrics.record_tick(2, 3.0, 70ns);
    const StatusSnapshot snapshot = metrics.snapshot();
    const std::vector<json> points = points_named(snapshot, "praenora.workflow.tick.duration");
    ASSERT_EQ(points.size(), 1u);
    EXPECT_EQ(points[0].at("kind"), "summary");
    EXPECT_EQ(points[0].at("unit"), "ns");
    EXPECT_FALSE(points[0].contains("value"));
    EXPECT_EQ(points[0].at("attributes"), json({{"praenora.workflow", "test.chain@0.1.0"}}));
    EXPECT_EQ(points[0].at("summary"),
              json::parse(R"({"count":3,"sum":210,"min":40,"max":100,"last":70})"));
    EXPECT_EQ(points[0].at("summary").at("count"), snapshot.ticks_completed);
    EXPECT_EQ(points[0].at("summary").at("sum"), snapshot.total_tick_duration_ns);
    EXPECT_EQ(points[0].at("summary").at("min"), snapshot.min_tick_duration_ns);
    EXPECT_EQ(points[0].at("summary").at("max"), snapshot.max_tick_duration_ns);
    EXPECT_EQ(points[0].at("summary").at("last"), snapshot.last_tick_duration_ns);

    // Before the first tick: all zeros.
    MetricsRegistry idle;
    prepare(idle);
    EXPECT_EQ(points_named(idle.snapshot(), "praenora.workflow.tick.duration")
                  .at(0)
                  .at("summary"),
              json::parse(R"({"count":0,"sum":0,"min":0,"max":0,"last":0})"));
}

TEST(MetricsJson, TickTimePerPart) {
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.mark_started(1700000000000000000);
    TickParts parts;
    parts.inputs = 10ns;
    parts.steps = 50ns;
    parts.outputs = 15ns;
    metrics.record_tick(0, 1.0, 100ns, parts);
    metrics.record_tick(1, 2.0, 100ns, parts);

    // Totals over the ticks, in the order inputs, steps, outputs, other (what is left).
    const std::vector<json> points =
        points_named(metrics.snapshot(), "praenora.workflow.tick.time");
    ASSERT_EQ(points.size(), 4u);
    const std::pair<const char*, int> expected[] = {
        {"inputs", 20}, {"steps", 100}, {"outputs", 30}, {"other", 50}};
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_EQ(points[i].at("kind"), "counter");
        EXPECT_EQ(points[i].at("unit"), "ns");
        EXPECT_EQ(points[i].at("attributes"), json({{"praenora.workflow", "test.chain@0.1.0"},
                                                    {"praenora.part", expected[i].first}}));
        EXPECT_EQ(points[i].at("value"), expected[i].second) << expected[i].first;
    }

    // Before the first tick the four points are there, with zeros.
    MetricsRegistry idle;
    prepare(idle);
    const std::vector<json> zeros = points_named(idle.snapshot(), "praenora.workflow.tick.time");
    ASSERT_EQ(zeros.size(), 4u);
    for (const json& point : zeros) {
        EXPECT_EQ(point.at("value"), 0);
    }
}

TEST(MetricsJson, StartAndTeardownOnceMeasured) {
    MetricsRegistry metrics;
    prepare(metrics);
    metrics.set_run_part(RunPart::open, 1000ns);
    metrics.set_run_part(RunPart::providers, 300ns);
    // The open and the providers are in the status snapshot only.
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.workflow.start.duration").empty());
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.workflow.teardown.duration").empty());

    metrics.set_run_part(RunPart::start, 2000ns);
    const std::vector<json> started =
        points_named(metrics.snapshot(), "praenora.workflow.start.duration");
    ASSERT_EQ(started.size(), 1u);
    EXPECT_EQ(started[0].at("kind"), "gauge");
    EXPECT_EQ(started[0].at("unit"), "ns");
    EXPECT_EQ(started[0].at("attributes"), json({{"praenora.workflow", "test.chain@0.1.0"}}));
    EXPECT_EQ(started[0].at("value"), 2000);
    EXPECT_TRUE(points_named(metrics.snapshot(), "praenora.workflow.teardown.duration").empty());

    metrics.set_run_part(RunPart::teardown, 4000ns);
    const std::vector<json> torn_down =
        points_named(metrics.snapshot(), "praenora.workflow.teardown.duration");
    ASSERT_EQ(torn_down.size(), 1u);
    EXPECT_EQ(torn_down[0].at("kind"), "gauge");
    EXPECT_EQ(torn_down[0].at("unit"), "ns");
    EXPECT_EQ(torn_down[0].at("attributes"), json({{"praenora.workflow", "test.chain@0.1.0"}}));
    EXPECT_EQ(torn_down[0].at("value"), 4000);
}
