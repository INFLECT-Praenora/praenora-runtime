// Where the time of a run goes, through the public API: the parts of each step's lifecycle calls
// and invocations and of the run's ticks, open, start and teardown, in Workflow::status() and in
// the final status of the run record (RunTimings.*), the time of the steps' services among them;
// and the timing profile, trace/timings.json, the timeline of a run that asks for it
// (TimingFile.*). The workflows and modules are the test
// catalog's and the fixture modules (tests/fixtures/catalog and tests/fixtures/modules).
#include <praenora/runtime/error.hpp>
#include <praenora/runtime/options.hpp>
#include <praenora/runtime/runtime.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/workflow.hpp>

// The runtime's own SHA-256 (it needs no other part of the runtime), compiled into this test.
#include "core/sha256.hpp"

#include "json_compare.hpp"
#include "module_fixtures.hpp"
#include "scoped_environment.hpp"
#include "temp_dir.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::CallTimings;
using praenora::Error;
using praenora::ErrorCode;
using praenora::InvocationTimings;
using praenora::LogFormat;
using praenora::Runtime;
using praenora::RuntimeOptions;
using praenora::ServiceTimings;
using praenora::StatusSnapshot;
using praenora::StepStatus;
using praenora::Workflow;
using praenora::WorkflowOptions;
using praenora::WorkflowState;
using praenora::test::ScratchDir;
using praenora::test::write_text_file;

namespace {

// The fixture modules and the test catalog, without the environment and without logging to
// standard error.
RuntimeOptions fixture_options() {
    RuntimeOptions options;
    options.module_paths = {PRAENORA_TEST_MODULES_DIR};
    options.catalog_paths = {PRAENORA_TEST_CATALOG_DIR};
    options.use_environment = false;
    options.logging.to_stderr = false;
    return options;
}

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

// A step block binding `id` to fixture module `module` with `parameters`.
std::string step(const std::string& id, const std::string& module,
                 const std::string& parameters = "{}") {
    return "  " + id + ":\n    module: { name: " + module +
           ", version: \"0.1.0\" }\n    parameters: " + parameters + "\n";
}

// Writes `<dir>/source.json` and `<dir>/workflow.yaml`, a configuration of the test workflow
// `workflow` with `run` and `steps` (YAML blocks) and `extra` sections, and returns the
// configuration's path.
std::string write_config(const fs::path& dir, const std::string& workflow, const std::string& run,
                         const std::string& steps, const std::string& extra = "") {
    write_text_file(dir / "source.json", "{\"value\": 42}");
    const fs::path file = dir / "workflow.yaml";
    write_text_file(file, "kind: workflow-config\n"
                          "format_version: \"0.1.0\"\n"
                          "workflow: { name: " +
                              workflow + ", version: \"0.1.0\" }\n" + run +
                              "inputs:\n"
                              "  source: { source: json-document, path: source.json }\n"
                              "steps:\n" +
                              steps + extra);
    return utf8(file);
}

// test.chain with both steps bound to fx-noop, `ticks` ticks, its output and trace written.
std::string noop_chain(const fs::path& dir, int ticks) {
    return write_config(dir, "test.chain", "run: { ticks: " + std::to_string(ticks) + " }\n",
                        step("a", "fx-noop") + step("b", "fx-noop"),
                        "outputs: { directory: out, trace_messages: true }\n");
}

const StepStatus& step_status(const StatusSnapshot& status, const std::string& id) {
    for (const StepStatus& step : status.steps) {
        if (step.step == id) {
            return step;
        }
    }
    throw std::runtime_error("no step " + id + " in the status");
}

// The step `id` of the final status in the run record of `workflow`.
json final_step(const Workflow& workflow, const std::string& id) {
    const json record = json::parse(workflow.run_record_json());
    for (const json& step : record.at("execution").at("final_status").at("steps")) {
        if (step.at("step") == id) {
            return step;
        }
    }
    throw std::runtime_error("no step " + id + " in the run record's final status");
}

json final_workflow(const Workflow& workflow) {
    return json::parse(workflow.run_record_json())
        .at("execution")
        .at("final_status")
        .at("workflow");
}

std::int64_t sum(const InvocationTimings& parts) {
    return parts.prepare_ns + parts.library_wait_ns + parts.transport_ns + parts.module_ns +
           parts.services_ns + parts.check_ns + parts.validation_ns;
}

// A lifecycle call that was made and succeeded, with a duration that is the sum of its parts.
void expect_succeeded(const std::optional<CallTimings>& call, const char* name) {
    SCOPED_TRACE(name);
    ASSERT_TRUE(call.has_value());
    EXPECT_EQ(call->outcome, "succeeded");
    EXPECT_GT(call->duration_ns, 0);
    EXPECT_EQ(call->library_wait_ns + call->transport_ns + call->module_ns + call->services_ns,
              call->duration_ns);
}

// The same of a lifecycle call in a status document.
void expect_succeeded(const json& call, const char* name) {
    SCOPED_TRACE(name);
    ASSERT_TRUE(call.is_object()) << call.dump();
    EXPECT_EQ(call.at("outcome"), "succeeded");
    EXPECT_GT(call.at("duration_ns").get<std::int64_t>(), 0);
}

} // namespace

TEST(RunTimings, LifecycleCallsHaveDurations) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(noop_chain(dir.path(), 3));
    workflow->start();
    const StatusSnapshot started = workflow->status();
    for (const char* id : {"a", "b"}) {
        SCOPED_TRACE(id);
        const StepStatus& status = step_status(started, id);
        ASSERT_TRUE(status.timings.load_ns.has_value());
        EXPECT_GE(*status.timings.load_ns, 0);
        expect_succeeded(status.timings.create, "create");
        expect_succeeded(status.timings.initialize, "initialize");
        EXPECT_FALSE(status.timings.finalize.has_value());
        EXPECT_FALSE(status.timings.destroy.has_value());
    }

    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    for (const char* id : {"a", "b"}) {
        SCOPED_TRACE(id);
        const json calls = final_step(*workflow, id).at("timings").at("calls");
        expect_succeeded(calls.at("create"), "create");
        expect_succeeded(calls.at("initialize"), "initialize");
        expect_succeeded(calls.at("finalize"), "finalize");
        expect_succeeded(calls.at("destroy"), "destroy");
        // The status afterwards says the same.
        const StepStatus status = step_status(workflow->status(), id);
        expect_succeeded(status.timings.finalize, "finalize");
        expect_succeeded(status.timings.destroy, "destroy");
    }
}

TEST(RunTimings, SlowModuleShowsAsModuleTime) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    // A run of one tick first: the first check of a result in the process compiles the schemas it
    // needs, which is the check's time, and which would weigh on three short invocations in a
    // sanitizer build.
    EXPECT_EQ(runtime
                  .open(write_config(dir.path() / "first", "test.single", "run: { ticks: 1 }\n",
                                     step("a", "fx-noop")))
                  ->run()
                  .final_state,
              WorkflowState::completed);
    const std::unique_ptr<Workflow> workflow =
        runtime.open(write_config(dir.path() / "slow", "test.single", "run: { ticks: 3 }\n",
                                  step("a", "fx-slow", "{ sleep_ms: 20 }")));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const InvocationTimings parts = step_status(workflow->status(), "a").timings.invocations;
    EXPECT_GE(parts.module_ns, 60'000'000);
    // The module's sleep outweighs every other part of the calls together, even on a loaded
    // machine.
    EXPECT_GT(parts.module_ns, sum(parts) - parts.module_ns);
    EXPECT_GT(parts.transport_ns, 0);
    EXPECT_EQ(parts.services_ns, 0);
}

TEST(RunTimings, InvocationPartsAddUp) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(noop_chain(dir.path(), 20));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const StatusSnapshot status = workflow->status();
    std::int64_t parts = 0;
    for (const char* id : {"a", "b"}) {
        SCOPED_TRACE(id);
        const InvocationTimings& step = step_status(status, id).timings.invocations;
        EXPECT_GT(step.prepare_ns, 0);
        EXPECT_GT(step.transport_ns, 0);
        EXPECT_GT(step.module_ns, 0);
        EXPECT_GT(step.check_ns, 0);
        EXPECT_GT(step.validation_ns, 0); // validation is strict
        parts += sum(step);
    }
    const std::int64_t steps = status.timings.tick_steps_ns;
    EXPECT_GT(steps, 0);
    EXPECT_LE(parts, steps);
    EXPECT_GE(static_cast<double>(parts), 0.95 * static_cast<double>(steps));
}

TEST(RunTimings, TickPartsAddUp) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(noop_chain(dir.path(), 5));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const StatusSnapshot status = workflow->status();
    EXPECT_EQ(status.ticks_completed, 5u);
    EXPECT_GT(status.timings.tick_inputs_ns, 0);
    EXPECT_GT(status.timings.tick_steps_ns, 0);
    EXPECT_GT(status.timings.tick_outputs_ns, 0); // the output and the trace are written
    EXPECT_EQ(status.timings.tick_inputs_ns + status.timings.tick_steps_ns +
                  status.timings.tick_outputs_ns + status.timings.tick_other_ns,
              status.total_tick_duration_ns);
    // The run record's final status holds the same totals.
    const json final_timings = final_workflow(*workflow).at("timings");
    EXPECT_EQ(final_timings.at("tick_steps_ns"), status.timings.tick_steps_ns);
    EXPECT_EQ(final_timings.at("tick_inputs_ns").get<std::int64_t>() +
                  final_timings.at("tick_steps_ns").get<std::int64_t>() +
                  final_timings.at("tick_outputs_ns").get<std::int64_t>() +
                  final_timings.at("tick_other_ns").get<std::int64_t>(),
              final_workflow(*workflow).at("total_tick_duration_ns").get<std::int64_t>());
}

TEST(RunTimings, RunPartsAreMeasured) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(noop_chain(dir.path(), 2));
    // Opening is measured before the run starts.
    const StatusSnapshot opened = workflow->status();
    ASSERT_TRUE(opened.timings.open_ns.has_value());
    EXPECT_GT(*opened.timings.open_ns, 0);
    EXPECT_FALSE(opened.timings.start_ns.has_value());
    EXPECT_FALSE(opened.timings.providers_ns.has_value());
    EXPECT_FALSE(opened.timings.teardown_ns.has_value());

    workflow->start();
    const StatusSnapshot started = workflow->status();
    ASSERT_TRUE(started.timings.start_ns.has_value());
    ASSERT_TRUE(started.timings.providers_ns.has_value());
    EXPECT_GT(*started.timings.start_ns, 0);
    EXPECT_GE(*started.timings.providers_ns, 0);
    EXPECT_LE(*started.timings.providers_ns, *started.timings.start_ns);
    // The start holds the steps' loads and lifecycle calls.
    std::int64_t steps = 0;
    for (const char* id : {"a", "b"}) {
        const auto& timings = step_status(started, id).timings;
        steps += *timings.load_ns + timings.create->duration_ns + timings.initialize->duration_ns;
    }
    EXPECT_LE(steps, *started.timings.start_ns);
    EXPECT_FALSE(started.timings.teardown_ns.has_value());

    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const json timings = final_workflow(*workflow).at("timings");
    EXPECT_EQ(timings.at("open_ns"), *opened.timings.open_ns);
    EXPECT_EQ(timings.at("start_ns"), *started.timings.start_ns);
    ASSERT_TRUE(timings.at("teardown_ns").is_number_integer()) << timings.dump();
    EXPECT_GT(timings.at("teardown_ns").get<std::int64_t>(), 0);
}

TEST(RunTimings, FailedInitializeKeepsItsTimings) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(write_config(dir.path(), "test.single", "run: { ticks: 3 }\n",
                                  step("a", "fx-fail", "{ phase: initialize }"),
                                  "outputs: { directory: out }\n"));
    ErrorCode code = ErrorCode::OK;
    try {
        workflow->start();
    } catch (const Error& error) {
        code = error.code();
    }
    EXPECT_EQ(code, ErrorCode::STEP_FAILED);
    EXPECT_EQ(workflow->state(), WorkflowState::failed);

    const StatusSnapshot status = workflow->status();
    const auto& timings = step_status(status, "a").timings;
    expect_succeeded(timings.create, "create");
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_EQ(timings.initialize->outcome, "failed");
    EXPECT_GT(timings.initialize->duration_ns, 0);
    EXPECT_FALSE(timings.finalize.has_value()); // never initialized, so never finalized
    expect_succeeded(timings.destroy, "destroy");

    // The run record's final status, written after the teardown, says the same, and the start
    // that failed is measured.
    const json calls = final_step(*workflow, "a").at("timings").at("calls");
    EXPECT_EQ(calls.at("initialize").at("outcome"), "failed");
    EXPECT_TRUE(calls.at("finalize").is_null());
    expect_succeeded(calls.at("destroy"), "destroy");
    const json run = final_workflow(*workflow).at("timings");
    EXPECT_TRUE(run.at("start_ns").is_number_integer()) << run.dump();
    EXPECT_TRUE(run.at("teardown_ns").is_number_integer()) << run.dump();
}

TEST(RunTimings, ZeroTicks) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(noop_chain(dir.path(), 0));
    workflow->start(); // a run of no ticks completes in start()
    EXPECT_EQ(workflow->state(), WorkflowState::completed);
    const StatusSnapshot status = workflow->status();
    EXPECT_EQ(status.total_tick_duration_ns, 0);
    EXPECT_EQ(status.timings.tick_inputs_ns, 0);
    EXPECT_EQ(status.timings.tick_steps_ns, 0);
    EXPECT_EQ(status.timings.tick_outputs_ns, 0);
    EXPECT_EQ(status.timings.tick_other_ns, 0);
    EXPECT_TRUE(status.timings.start_ns.has_value());
    EXPECT_TRUE(status.timings.teardown_ns.has_value());
    for (const char* id : {"a", "b"}) {
        SCOPED_TRACE(id);
        const auto& timings = step_status(status, id).timings;
        EXPECT_EQ(sum(timings.invocations), 0);
        expect_succeeded(timings.create, "create");
        expect_succeeded(timings.initialize, "initialize");
        expect_succeeded(timings.finalize, "finalize");
        expect_succeeded(timings.destroy, "destroy");
        // The run record was written after the teardown.
        expect_succeeded(final_step(*workflow, id).at("timings").at("calls").at("destroy"),
                         "destroy");
    }
    EXPECT_TRUE(final_workflow(*workflow).at("timings").at("teardown_ns").is_number_integer());
}

// Windows refuses steps in module hosts in this version
// (IsolationValidation.IsUnsupportedOnWindows): the test is built elsewhere only.
#ifndef _WIN32
TEST(RunTimings, StepsInModuleHostsAreTimed) {
    // A step in a module host: its load is the module host's start, its calls are timed, and the
    // module's own time, which the module host measures, is a part of each call's window: the rest
    // is the transport, through the channel and the module host.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(
        write_config(dir.path(), "test.chain", "run: { ticks: 3, isolation: { mode: process } }\n",
                     step("a", "fx-noop") + step("b", "fx-noop")));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    const StatusSnapshot status = workflow->status();
    for (const char* id : {"a", "b"}) {
        SCOPED_TRACE(id);
        const StepStatus& step = step_status(status, id);
        ASSERT_TRUE(step.timings.load_ns.has_value());
        EXPECT_GT(*step.timings.load_ns, 0);
        expect_succeeded(step.timings.create, "create");
        expect_succeeded(step.timings.initialize, "initialize");
        expect_succeeded(step.timings.finalize, "finalize");
        expect_succeeded(step.timings.destroy, "destroy");
        EXPECT_GT(step.timings.create->transport_ns, 0);
        EXPECT_GT(step.timings.destroy->transport_ns, 0);
        const InvocationTimings& parts = step.timings.invocations;
        EXPECT_LT(parts.module_ns, step.total_duration_ns);
        EXPECT_GT(parts.transport_ns, 0);
        EXPECT_GT(parts.prepare_ns, 0);
        EXPECT_GT(parts.check_ns, 0);
    }
}

TEST(RunTimings, ModuleTimeMeasuredInTheModuleHost) {
    // fx-slow sleeps 20 ms in each invoke: in its module host, as in the runtime's process, the
    // sleep is the module's own time, and the channel's round trip is the transport.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(
        write_config(dir.path(), "test.single", "run: { ticks: 3, isolation: { mode: process } }\n",
                     step("a", "fx-slow", "{ sleep_ms: 20 }")));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const StepStatus status = step_status(workflow->status(), "a");
    const InvocationTimings& parts = status.timings.invocations;
    EXPECT_GE(parts.module_ns, 60'000'000);
    EXPECT_GT(parts.transport_ns, 0);
    EXPECT_EQ(parts.services_ns, 0);
    EXPECT_LT(parts.module_ns, status.total_duration_ns);
}

namespace {

// Runs test.chain below `dir` with every step in a module host and step b bound to fx-crash, which
// ends its module host in the call `when`: the run fails, and its status is returned.
StatusSnapshot crashed_run(const fs::path& dir, const std::string& when) {
    const praenora::test::OwnSignals own_signals;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(
        write_config(dir, "test.chain", "run: { ticks: 2, isolation: { mode: process } }\n",
                     step("a", "fx-noop") + step("b", "fx-crash", "{ when: " + when + " }")));
    EXPECT_THROW(workflow->run(), Error);
    return workflow->status();
}

} // namespace

TEST(RunTimings, CrashedCallCountsAsModuleTime) {
    // A call whose module host crashes has no timing report: the module's own time is unknown, so
    // the whole of the call's window counts as the module's and its transport is 0, while the calls
    // before it have both.
    ScratchDir dir;
    {
        SCOPED_TRACE("invoke");
        const StatusSnapshot status = crashed_run(dir.path() / "invoke", "invoke");
        const StepStatus& b = step_status(status, "b");
        ASSERT_TRUE(b.timings.initialize.has_value());
        EXPECT_GT(b.timings.initialize->transport_ns, 0);
        EXPECT_EQ(b.invocations, 1u);
        EXPECT_EQ(b.timings.invocations.transport_ns, 0);
        EXPECT_GT(b.timings.invocations.module_ns, 0);
    }
    {
        SCOPED_TRACE("initialize");
        const StatusSnapshot status = crashed_run(dir.path() / "initialize", "initialize");
        const StepStatus& b = step_status(status, "b");
        ASSERT_TRUE(b.timings.create.has_value());
        EXPECT_GT(b.timings.create->transport_ns, 0);
        ASSERT_TRUE(b.timings.initialize.has_value());
        const CallTimings& initialize = *b.timings.initialize;
        EXPECT_EQ(initialize.outcome, "crashed");
        EXPECT_EQ(initialize.transport_ns, 0);
        EXPECT_GT(initialize.module_ns, 0);
        EXPECT_EQ(initialize.library_wait_ns + initialize.module_ns + initialize.services_ns,
                  initialize.duration_ns);
    }
}
#endif

TEST(RunTimings, StatusFromAnotherThread) {
    // Another thread reads the status while the run goes on: what it sees only grows.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(noop_chain(dir.path(), 50));
    std::atomic<bool> done{false};
    std::uint64_t reads = 0;
    bool monotone = true;
    std::thread reader([&] {
        std::uint64_t ticks = 0;
        std::int64_t steps = 0, module = 0;
        do { // at least one read, however fast the run
            const StatusSnapshot status = workflow->status();
            const std::int64_t step_module =
                status.steps.empty() ? 0 : status.steps.front().timings.invocations.module_ns;
            if (status.ticks_completed < ticks || status.timings.tick_steps_ns < steps ||
                step_module < module) {
                monotone = false;
            }
            ticks = status.ticks_completed;
            steps = status.timings.tick_steps_ns;
            module = step_module;
            ++reads;
        } while (!done.load());
    });
    const auto summary = workflow->run();
    done.store(true);
    reader.join();
    EXPECT_EQ(summary.final_state, WorkflowState::completed);
    EXPECT_EQ(summary.ticks_completed, 50u);
    EXPECT_TRUE(monotone);
    EXPECT_GT(reads, 0u);
    const StatusSnapshot status = workflow->status();
    EXPECT_EQ(status.timings.tick_inputs_ns + status.timings.tick_steps_ns +
                  status.timings.tick_outputs_ns + status.timings.tick_other_ns,
              status.total_tick_duration_ns);
}

namespace {

std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + utf8(file));
    }
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

fs::path profile_of(const fs::path& out) { return out / "trace" / "timings.json"; }

json record_of(const fs::path& out) { return json::parse(read_text(out / "run-record.json")); }

// test.chain with both steps bound to fx-noop and `ticks` ticks, its output written to `out`
// below `dir`, with `outputs` (YAML flow mapping entries) beside the directory.
std::string timed_chain(const fs::path& dir, int ticks, const std::string& outputs) {
    return write_config(dir, "test.chain", "run: { ticks: " + std::to_string(ticks) + " }\n",
                        step("a", "fx-noop") + step("b", "fx-noop"),
                        "outputs: { directory: out" + (outputs.empty() ? "" : ", " + outputs) +
                            " }\n");
}

// A complete event of the profile: where it is (pid, tid), when (in whole nanoseconds since the
// workflow was opened: the file writes microseconds with three fractional digits, exactly), its
// name and args.
struct Span {
    std::string name, cat;
    std::int64_t pid = 0;
    std::int64_t tid = 0;
    std::int64_t start = 0, end = 0;
    json args;
};

std::int64_t nanoseconds_of(const json& microseconds) {
    return std::llround(microseconds.get<double>() * 1000.0);
}

std::vector<Span> spans_of(const json& events) {
    std::vector<Span> spans;
    for (const json& event : events) {
        if (event.at("ph") != "X") {
            continue;
        }
        Span span;
        span.name = event.at("name").get<std::string>();
        span.cat = event.at("cat").get<std::string>();
        span.pid = event.at("pid").get<std::int64_t>();
        span.tid = event.at("tid").get<std::int64_t>();
        span.start = nanoseconds_of(event.at("ts"));
        span.end = span.start + nanoseconds_of(event.at("dur"));
        span.args = event.value("args", json::object());
        spans.push_back(std::move(span));
    }
    return spans;
}

std::vector<Span> named(const std::vector<Span>& spans, const std::string& name) {
    std::vector<Span> found;
    std::copy_if(spans.begin(), spans.end(), std::back_inserter(found),
                 [&](const Span& span) { return span.name == name; });
    return found;
}

bool within(const Span& inner, const Span& outer) {
    return inner.pid == outer.pid && outer.start <= inner.start && inner.end <= outer.end;
}

// The spans of `candidates` that hold `inner` on the same track.
std::vector<Span> holders(const Span& inner, const std::vector<Span>& candidates) {
    std::vector<Span> found;
    for (const Span& outer : candidates) {
        if (outer.tid == inner.tid && within(inner, outer)) {
            found.push_back(outer);
        }
    }
    return found;
}

std::string shown(const Span& span) {
    return span.name + " " + span.args.dump() + " on " + std::to_string(span.pid) + "/" +
           std::to_string(span.tid) + " [" + std::to_string(span.start) + ", " +
           std::to_string(span.end) + "]";
}

// The names the metadata events give: "process_name" by pid, "thread_name" by pid and tid.
std::map<std::pair<std::int64_t, std::int64_t>, std::string> metadata(const json& events,
                                                                      const std::string& kind) {
    std::map<std::pair<std::int64_t, std::int64_t>, std::string> names;
    for (const json& event : events) {
        if (event.at("ph") == "M" && event.at("name") == kind) {
            names[{event.at("pid").get<std::int64_t>(), event.at("tid").get<std::int64_t>()}] =
                event.at("args").at("name").get<std::string>();
        }
    }
    return names;
}

// Runs the configuration `file` with `options` to the end, expecting it to complete, and returns
// the events of its profile.
json profiled_run(const Runtime& runtime, const std::string& file, const fs::path& out,
                  const WorkflowOptions& options = {}) {
    const std::unique_ptr<Workflow> workflow = runtime.open(file, options);
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    return json::parse(read_text(profile_of(out)));
}

} // namespace

TEST(TimingFile, WrittenWhenAsked) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(timed_chain(dir.path(), 3, "trace_timings: true"));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    const fs::path out = dir.path() / "out";
    ASSERT_TRUE(fs::is_regular_file(profile_of(out)));
    const std::string text = read_text(profile_of(out));
    EXPECT_EQ(text.substr(0, 2), "[\n");
    EXPECT_EQ(text.substr(text.size() - 4), "}\n]\n");
    const json events = json::parse(text);
    ASSERT_TRUE(events.is_array());

    // The run record names the file, its SHA-256 and how many events it holds.
    const json timings = record_of(out).at("execution").at("timings");
    ASSERT_TRUE(timings.is_object()) << timings.dump();
    EXPECT_EQ(timings.at("file"), "trace/timings.json");
    EXPECT_EQ(timings.at("sha256"), praenora::detail::sha256_hex(text));
    EXPECT_EQ(timings.at("events").get<std::size_t>(), events.size());
    EXPECT_EQ(json::parse(workflow->run_record_json()).at("execution").at("timings"), timings);

    // Every event has its fields; the process is this one; the first span is the open, from 0;
    // the last one the run.
    const std::int64_t pid = workflow->status().pid;
    for (const json& event : events) {
        SCOPED_TRACE(event.dump());
        for (const char* field : {"name", "cat", "ph", "ts", "pid", "tid"}) {
            EXPECT_TRUE(event.contains(field)) << field;
        }
        EXPECT_EQ(event.at("pid"), pid);
        EXPECT_EQ(event.contains("dur"), event.at("ph") == "X");
        EXPECT_TRUE(event.at("ph") == "X" || event.at("ph") == "M");
    }
    const std::vector<Span> spans = spans_of(events);
    ASSERT_FALSE(spans.empty());
    EXPECT_EQ(spans.front().name, "open");
    EXPECT_EQ(spans.front().start, 0);
    EXPECT_EQ(spans.back().name, "run");
    EXPECT_EQ(spans.back().args.at("final_state"), "completed");
    EXPECT_EQ(spans.back().args.at("fingerprint"), workflow->fingerprint());
    EXPECT_EQ(named(spans, "tick").size(), 3u);
    EXPECT_EQ(named(spans, "invoke").size(), 6u);
    EXPECT_EQ(named(spans, "start").size(), 1u);
    EXPECT_EQ(named(spans, "teardown").size(), 1u);
    for (const std::string category : {"run", "step", "tick"}) {
        EXPECT_TRUE(std::any_of(spans.begin(), spans.end(),
                                [&](const Span& span) { return span.cat == category; }))
            << category;
    }
}

TEST(TimingFile, EventsNest) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const json events = profiled_run(runtime, timed_chain(dir.path(), 4, "trace_timings: true"),
                                     dir.path() / "out");
    const std::vector<Span> spans = spans_of(events);
    const auto threads = metadata(events, "thread_name");

    // The run covers everything on the run's thread but the open, which comes before it.
    const std::vector<Span> runs = named(spans, "run");
    ASSERT_EQ(runs.size(), 1u);
    const Span& run = runs.front();
    const std::vector<Span> opens = named(spans, "open");
    ASSERT_EQ(opens.size(), 1u);
    const Span& open = opens.front();
    EXPECT_LE(open.end, run.start);
    for (const Span& span : spans) {
        if (span.tid == 1 && span.name != "open") {
            EXPECT_TRUE(within(span, run)) << shown(span) << " outside " << shown(run);
        }
    }
    // The start holds the steps' loads and lifecycle calls; the teardown their finalize and
    // destroy.
    const std::vector<Span> start = named(spans, "start");
    const std::vector<Span> teardown = named(spans, "teardown");
    ASSERT_EQ(start.size(), 1u);
    ASSERT_EQ(teardown.size(), 1u);
    EXPECT_EQ(start.front().start, run.start);
    EXPECT_EQ(teardown.front().end, run.end);
    for (const char* name : {"load", "create", "initialize"}) {
        EXPECT_EQ(named(spans, name).size(), 2u) << name;
        for (const Span& span : named(spans, name)) {
            EXPECT_TRUE(within(span, start.front())) << shown(span);
        }
    }
    for (const char* name : {"finalize", "destroy"}) {
        EXPECT_EQ(named(spans, name).size(), 2u) << name;
        for (const Span& span : named(spans, name)) {
            EXPECT_TRUE(within(span, teardown.front())) << shown(span);
        }
    }
    // Each invoke lies within one tick, and so do the tick's inputs and outputs.
    const std::vector<Span> ticks = named(spans, "tick");
    ASSERT_EQ(ticks.size(), 4u);
    for (const char* name : {"invoke", "inputs", "outputs"}) {
        for (const Span& span : named(spans, name)) {
            EXPECT_EQ(holders(span, ticks).size(), 1u) << shown(span);
        }
    }
    // An invoke's parts lie within it, one after the other; validation within its check.
    const std::vector<Span> invokes = named(spans, "invoke");
    ASSERT_EQ(invokes.size(), 8u);
    for (const Span& invoke : invokes) {
        SCOPED_TRACE(shown(invoke));
        std::vector<Span> parts;
        for (const Span& span : spans) {
            if (span.tid == 1 && span.name != "validation" && span.name != "invoke" &&
                within(span, invoke) &&
                (span.name == "prepare" || span.name == "library_wait" || span.name == "call" ||
                 span.name == "check")) {
                parts.push_back(span);
            }
        }
        ASSERT_EQ(parts.size(), 4u);
        EXPECT_EQ(parts[0].name, "prepare");
        EXPECT_EQ(parts[0].start, invoke.start);
        EXPECT_EQ(parts[3].name, "check");
        EXPECT_EQ(parts[3].end, invoke.end);
        for (std::size_t i = 1; i < parts.size(); ++i) {
            EXPECT_EQ(parts[i].start, parts[i - 1].end) << shown(parts[i]);
        }
    }
    for (const char* name : {"prepare", "library_wait", "call", "check", "validation"}) {
        for (const Span& span : named(spans, name)) {
            EXPECT_EQ(holders(span, invokes).size(), 1u) << shown(span);
        }
    }
    EXPECT_FALSE(named(spans, "validation").empty()); // validation is strict
    for (const Span& span : named(spans, "validation")) {
        EXPECT_EQ(holders(span, named(spans, "check")).size(), 1u) << shown(span);
    }
    // Each module span lies within its call's window on the run's thread: an invoke's call, or
    // the lifecycle call of its name.
    const std::vector<Span> modules = named(spans, "module");
    ASSERT_EQ(modules.size(), 2u * (4u + 4u)); // per step: four invokes, four lifecycle calls
    for (const Span& module : modules) {
        SCOPED_TRACE(shown(module));
        const auto thread = threads.find({module.pid, module.tid});
        ASSERT_NE(thread, threads.end());
        const std::string step_id = thread->second.substr(std::string("praenora:").size());
        const std::string call = module.args.at("call").get<std::string>();
        std::vector<Span> windows;
        if (call == "invoke") {
            for (const Span& invoke : invokes) {
                if (invoke.args.at("step") == step_id &&
                    invoke.args.at("tick") == module.args.at("tick")) {
                    for (const Span& span : named(spans, "call")) {
                        if (span.tid == 1 && within(span, invoke)) {
                            windows.push_back(span);
                        }
                    }
                }
            }
        } else {
            for (const Span& span : named(spans, call)) {
                if (span.args.at("step") == step_id) {
                    windows.push_back(span);
                }
            }
        }
        ASSERT_EQ(windows.size(), 1u);
        EXPECT_TRUE(module.start >= windows.front().start && module.end <= windows.front().end)
            << "outside " << shown(windows.front());
    }
}

TEST(TimingFile, InvokeArgs) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const json events = profiled_run(runtime, timed_chain(dir.path(), 3, "trace_timings: true"),
                                     dir.path() / "out");
    std::set<std::pair<std::string, std::uint64_t>> seen;
    for (const Span& invoke : named(spans_of(events), "invoke")) {
        SCOPED_TRACE(shown(invoke));
        EXPECT_EQ(invoke.cat, "step");
        EXPECT_EQ(invoke.tid, 1);
        EXPECT_EQ(invoke.args.at("outcome"), "succeeded");
        EXPECT_TRUE(seen.emplace(invoke.args.at("step").get<std::string>(),
                                 invoke.args.at("tick").get<std::uint64_t>())
                        .second);
    }
    EXPECT_EQ(seen, (std::set<std::pair<std::string, std::uint64_t>>{
                        {"a", 0}, {"a", 1}, {"a", 2}, {"b", 0}, {"b", 1}, {"b", 2}}));
    for (const Span& tick : named(spans_of(events), "tick")) {
        EXPECT_EQ(tick.cat, "tick");
        EXPECT_EQ(tick.args.at("logical_time").get<double>(),
                  static_cast<double>(tick.args.at("tick").get<std::uint64_t>() + 1));
    }
    for (const char* name : {"finalize", "destroy", "create", "initialize"}) {
        for (const Span& call : named(spans_of(events), name)) {
            EXPECT_EQ(call.args.at("outcome"), "succeeded") << shown(call);
        }
    }
}

TEST(TimingFile, NamesEveryThread) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(timed_chain(dir.path(), 2, "trace_timings: true"));
    const std::int64_t pid = workflow->status().pid;
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    const json events = json::parse(read_text(profile_of(dir.path() / "out")));

    const auto processes = metadata(events, "process_name");
    ASSERT_EQ(processes.size(), 1u);
    EXPECT_EQ(processes.begin()->first.first, pid);
    EXPECT_EQ(processes.begin()->second, "praenora test.chain@0.1.0");
    const auto threads = metadata(events, "thread_name");
    EXPECT_EQ(threads, (std::map<std::pair<std::int64_t, std::int64_t>, std::string>{
                           {{pid, 1}, "praenora:run"},
                           {{pid, 2}, "praenora:a"},
                           {{pid, 3}, "praenora:b"}}));
    // Sorted in schedule order, and every track of a span named.
    std::map<std::int64_t, std::int64_t> order;
    for (const json& event : events) {
        if (event.at("ph") == "M" && event.at("name") == "thread_sort_index") {
            order[event.at("tid").get<std::int64_t>()] =
                event.at("args").at("sort_index").get<std::int64_t>();
        }
    }
    EXPECT_EQ(order, (std::map<std::int64_t, std::int64_t>{{1, 1}, {2, 2}, {3, 3}}));
    for (const Span& span : spans_of(events)) {
        EXPECT_EQ(threads.count({span.pid, span.tid}), 1u) << shown(span);
    }
}

TEST(TimingFile, SameOutputsAsBefore) {
    // The profile changes nothing of what a run produces: its outputs, its message trace and its
    // run record's reproducibility section and fingerprint are the same bytes with it and without.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::string file = timed_chain(dir.path(), 5, "trace_messages: true");
    const auto run = [&](const char* name, bool profiled) {
        WorkflowOptions options;
        options.output_dir = utf8(dir.path() / name);
        options.trace_timings = profiled;
        const std::unique_ptr<Workflow> workflow = runtime.open(file, options);
        EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
        workflow->close();
        return dir.path() / name;
    };
    const fs::path plain = run("plain", false);
    const fs::path profiled = run("profiled", true);
    EXPECT_FALSE(fs::exists(profile_of(plain)));
    ASSERT_TRUE(fs::exists(profile_of(profiled)));
    EXPECT_EQ(read_text(plain / "outputs" / "result.jsonl"),
              read_text(profiled / "outputs" / "result.jsonl"));
    EXPECT_EQ(read_text(plain / "trace" / "messages.jsonl"),
              read_text(profiled / "trace" / "messages.jsonl"));
    const json plain_record = record_of(plain);
    const json profiled_record = record_of(profiled);
    EXPECT_EQ(plain_record.at("reproducibility").dump(),
              profiled_record.at("reproducibility").dump());
    EXPECT_EQ(plain_record.at("fingerprint"), profiled_record.at("fingerprint"));
    EXPECT_EQ(plain_record.at("execution").at("trace").at("sha256"),
              profiled_record.at("execution").at("trace").at("sha256"));
    EXPECT_EQ(plain_record.at("execution").at("overrides"),
              profiled_record.at("execution").at("overrides"));
    EXPECT_TRUE(plain_record.at("execution").at("timings").is_null());
    EXPECT_TRUE(profiled_record.at("execution").at("timings").is_object());
}

TEST(TimingFile, SkippedWithoutOutputDirectory) {
    // No output directory: no profile and no message trace, each of which a warning says; the
    // summary is kept regardless.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::string file =
        write_config(dir.path(), "test.chain", "run: { ticks: 2 }\n",
                     step("a", "fx-noop") + step("b", "fx-noop"),
                     "outputs: { trace_timings: true, trace_messages: true }\n");
    WorkflowOptions options;
    options.log_file = utf8(dir.path() / "logs" / "run.log");
    options.log_format = LogFormat::json;
    const std::unique_ptr<Workflow> workflow = runtime.open(file, options);
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const StatusSnapshot status = workflow->status();
    workflow->close();

    std::map<std::string, std::string> skipped; // by praenora.trace: the severity
    std::istringstream lines(read_text(dir.path() / "logs" / "run.log"));
    for (std::string line; std::getline(lines, line);) {
        const json record = json::parse(line);
        const json& attributes = record.at("attributes");
        if (attributes.value("praenora.event", std::string()) == "trace.skipped") {
            skipped[attributes.at("praenora.trace").get<std::string>()] =
                record.at("severity_text").get<std::string>();
        }
    }
    EXPECT_EQ(skipped,
              (std::map<std::string, std::string>{{"messages", "WARN"}, {"timings", "WARN"}}));
    EXPECT_TRUE(json::parse(workflow->run_record_json()).at("execution").at("timings").is_null());
    ASSERT_TRUE(status.timings.start_ns.has_value());
    EXPECT_GT(status.timings.tick_steps_ns, 0);
    EXPECT_GT(step_status(status, "a").timings.invocations.module_ns, 0);
    std::size_t entries = 0;
    for (auto it = fs::recursive_directory_iterator(dir.path());
         it != fs::recursive_directory_iterator(); ++it) {
        EXPECT_NE(it->path().filename(), "timings.json") << utf8(it->path());
        ++entries;
    }
    EXPECT_GT(entries, 0u);
}

TEST(TimingFile, OverwriteRemovesTheOldFile) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::string file = timed_chain(dir.path(), 1, "");
    const fs::path out = dir.path() / "out";
    WorkflowOptions profiled;
    profiled.trace_timings = true;
    profiled_run(runtime, file, out, profiled);
    ASSERT_TRUE(fs::exists(profile_of(out)));

    // The next run in that directory, without the profile, removes the earlier run's.
    WorkflowOptions again;
    again.overwrite = true;
    const std::unique_ptr<Workflow> workflow = runtime.open(file, again);
    EXPECT_FALSE(fs::exists(profile_of(out)));
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    EXPECT_FALSE(fs::exists(profile_of(out)));
    EXPECT_TRUE(record_of(out).at("execution").at("timings").is_null());
}

TEST(TimingFile, LogFileAtTheProfileIsRefused) {
    // A log file where the profile goes lies in trace/, which the output directory manages and an
    // overwrite removes: it is refused before anything is written.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::string file = timed_chain(dir.path(), 1, "trace_timings: true");
    const fs::path out = dir.path() / "out";
    WorkflowOptions options;
    options.log_file = utf8(profile_of(out));
    ErrorCode code = ErrorCode::OK;
    std::string message;
    try {
        runtime.open(file, options);
    } catch (const Error& error) {
        code = error.code();
        message = error.what();
    }
    EXPECT_EQ(code, ErrorCode::CONFIG_INVALID);
    EXPECT_NE(message.find("timings.json"), std::string::npos) << message;
    EXPECT_FALSE(fs::exists(out));
}

TEST(TimingFile, FailedStartEndsTheFile) {
    // A start that fails still ends the profile, as a JSON array, with the failed call in it and
    // the run's span last.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(write_config(dir.path(), "test.single", "run: { ticks: 3 }\n",
                                  step("a", "fx-fail", "{ phase: initialize }"),
                                  "outputs: { directory: out, trace_timings: true }\n"));
    ErrorCode code = ErrorCode::OK;
    try {
        workflow->start();
    } catch (const Error& error) {
        code = error.code();
    }
    EXPECT_EQ(code, ErrorCode::STEP_FAILED);
    const fs::path out = dir.path() / "out";
    const std::string text = read_text(profile_of(out));
    const json events = json::parse(text);
    const std::vector<Span> spans = spans_of(events);
    const std::vector<Span> initialize = named(spans, "initialize");
    ASSERT_EQ(initialize.size(), 1u);
    EXPECT_EQ(initialize.front().args.at("outcome"), "failed");
    EXPECT_EQ(named(spans, "create").front().args.at("outcome"), "succeeded");
    EXPECT_EQ(named(spans, "destroy").size(), 1u);
    EXPECT_TRUE(named(spans, "finalize").empty()); // never initialized, so never finalized
    EXPECT_EQ(named(spans, "start").size(), 1u);
    EXPECT_EQ(named(spans, "teardown").size(), 1u);
    EXPECT_TRUE(named(spans, "tick").empty());
    ASSERT_FALSE(spans.empty());
    EXPECT_EQ(spans.back().name, "run");
    EXPECT_EQ(spans.back().args.at("final_state"), "failed");
    const json timings = record_of(out).at("execution").at("timings");
    ASSERT_TRUE(timings.is_object()) << timings.dump();
    EXPECT_EQ(timings.at("events").get<std::size_t>(), events.size());
    EXPECT_EQ(timings.at("sha256"), praenora::detail::sha256_hex(text));
}

TEST(TimingFile, StopEndsTheFile) {
    // A stop requested through the public API during an invocation in tick 2 or later ends the
    // profile, as a JSON array whose last event is the run's span, stopped; the tick cut short is
    // traced until it ended, with the cancelled invocation in it and no outputs; and the run record
    // names the file.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(write_config(dir.path(), "test.single", "run: { ticks: 20 }\n",
                                  step("a", "fx-slow", "{ sleep_ms: 200 }"),
                                  "outputs: { directory: out, trace_timings: true }\n"));
    std::optional<praenora::RunSummary> summary;
    std::thread runner([&] { summary = workflow->run(); });
    // A busy step after two ticks is in its invocation of a later tick, which sleeps 200 ms and
    // polls for cancellation.
    const auto in_a_later_invocation = [&] {
        const StatusSnapshot status = workflow->status();
        return status.state == WorkflowState::running && status.ticks_completed >= 2 &&
               step_status(status, "a").state == praenora::StepState::busy;
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    bool stopped_in_an_invocation = false;
    while (!(stopped_in_an_invocation = in_a_later_invocation()) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    workflow->request_stop();
    runner.join();
    ASSERT_TRUE(stopped_in_an_invocation) << "step a never ran an invocation after tick 1";
    ASSERT_TRUE(summary.has_value());
    EXPECT_EQ(summary->final_state, WorkflowState::stopped);
    const std::uint64_t completed = summary->ticks_completed;
    EXPECT_GE(completed, 2u);
    EXPECT_LT(completed, 20u);
    EXPECT_EQ(step_status(workflow->status(), "a").cancelled, 1u);
    workflow->close();

    const fs::path out = dir.path() / "out";
    const std::string text = read_text(profile_of(out));
    EXPECT_EQ(text.substr(0, 2), "[\n");
    EXPECT_EQ(text.substr(text.size() - 4), "}\n]\n");
    const json events = json::parse(text);
    ASSERT_TRUE(events.is_array());
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().at("name"), "run");
    EXPECT_EQ(events.back().at("ph"), "X");
    EXPECT_EQ(events.back().at("args").at("final_state"), "stopped");

    // Every tick completed is traced, and the one cut short too, until the stop ended it: before
    // the teardown, holding its inputs and the cancelled invocation, and no outputs.
    const std::vector<Span> spans = spans_of(events);
    const std::vector<Span> ticks = named(spans, "tick");
    ASSERT_EQ(ticks.size(), completed + 1);
    const Span& cut = ticks.back();
    EXPECT_EQ(cut.args.at("tick").get<std::uint64_t>(), completed);
    const double step_size = ticks[1].args.at("logical_time").get<double>() -
                             ticks[0].args.at("logical_time").get<double>();
    EXPECT_DOUBLE_EQ(cut.args.at("logical_time").get<double>(),
                     ticks[ticks.size() - 2].args.at("logical_time").get<double>() + step_size);
    const std::vector<Span> runs = named(spans, "run");
    const std::vector<Span> teardown = named(spans, "teardown");
    ASSERT_EQ(runs.size(), 1u);
    ASSERT_EQ(teardown.size(), 1u);
    EXPECT_TRUE(within(cut, runs.front())) << shown(cut);
    EXPECT_LE(cut.end, teardown.front().start) << shown(cut);
    std::vector<Span> invokes;
    for (const Span& invoke : named(spans, "invoke")) {
        if (invoke.args.at("tick").get<std::uint64_t>() == completed) {
            invokes.push_back(invoke);
        }
    }
    ASSERT_EQ(invokes.size(), 1u);
    EXPECT_EQ(invokes.front().args.at("outcome"), "cancelled");
    EXPECT_TRUE(within(invokes.front(), cut)) << shown(invokes.front());
    const auto in_cut = [&](const char* name) {
        const std::vector<Span> found = named(spans, name);
        return std::count_if(found.begin(), found.end(),
                             [&](const Span& span) { return within(span, cut); });
    };
    EXPECT_EQ(in_cut("inputs"), 1);
    EXPECT_EQ(in_cut("outputs"), 0);
    EXPECT_EQ(named(spans, "outputs").size(), completed);

    // The run record names the file, with its SHA-256 and number of events.
    const json timings = record_of(out).at("execution").at("timings");
    ASSERT_TRUE(timings.is_object()) << timings.dump();
    EXPECT_EQ(timings.at("file"), "trace/timings.json");
    EXPECT_EQ(timings.at("sha256"), praenora::detail::sha256_hex(text));
    EXPECT_EQ(timings.at("events").get<std::size_t>(), events.size());
}

TEST(TimingFile, ZeroTicks) {
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(timed_chain(dir.path(), 0, "trace_timings: true"));
    workflow->start(); // a run of no ticks completes in start()
    EXPECT_EQ(workflow->state(), WorkflowState::completed);
    const json events = json::parse(read_text(profile_of(dir.path() / "out")));
    const std::vector<Span> spans = spans_of(events);
    EXPECT_TRUE(named(spans, "tick").empty());
    EXPECT_TRUE(named(spans, "invoke").empty());
    for (const char* name : {"load", "create", "initialize", "finalize", "destroy"}) {
        EXPECT_EQ(named(spans, name).size(), 2u) << name;
    }
    EXPECT_EQ(named(spans, "module").size(), 8u); // the lifecycle calls
    ASSERT_FALSE(spans.empty());
    EXPECT_EQ(spans.back().name, "run");
    EXPECT_EQ(spans.back().args.at("final_state"), "completed");
}

TEST(TimingFile, ProvidersSpanTheirLoads) {
    // simulating-module requires praenora.simulation@0, which the fixture provider test-simulation
    // offers: its load in this process is one providers span, within the start.
    ScratchDir dir;
    RuntimeOptions options = fixture_options();
    options.provider_paths = {PRAENORA_TEST_PROVIDERS_DIR "/test-simulation"};
    const Runtime runtime(options);
    const std::string file = write_config(dir.path(), "test.single", "run: { ticks: 1, seed: 7 }\n",
                                          step("a", "simulating-module", "{ kernel: true }"),
                                          "outputs: { directory: out, trace_timings: true }\n");
    write_text_file(dir.path() / "source.json", R"({"values": [0.6931471805599453, 16]})");
    const std::vector<Span> spans = spans_of(profiled_run(runtime, file, dir.path() / "out"));
    const std::vector<Span> providers = named(spans, "providers");
    ASSERT_EQ(providers.size(), 1u);
    EXPECT_EQ(providers.front().cat, "run");
    EXPECT_EQ(providers.front().tid, 1);
    const std::string provider = providers.front().args.at("provider").get<std::string>();
    EXPECT_EQ(provider.rfind("test-simulation@", 0), 0u) << provider;
    const std::vector<Span> starts = named(spans, "start");
    ASSERT_EQ(starts.size(), 1u);
    EXPECT_TRUE(within(providers.front(), starts.front())) << shown(providers.front());
}

TEST(TimingFile, ReadableWhileTheRunGoesOn) {
    // Flushed at the end of the start and of each tick: what is on disk then is complete lines,
    // which give a JSON array once the last comma is dropped and the array closed.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::unique_ptr<Workflow> workflow =
        runtime.open(timed_chain(dir.path(), 3, "trace_timings: true"));
    const fs::path profile = profile_of(dir.path() / "out");
    const auto events_so_far = [&] {
        std::string text = read_text(profile);
        EXPECT_GE(text.size(), 2u);
        EXPECT_EQ(text.substr(text.size() - 2), ",\n");
        text.resize(text.size() - 2);
        return spans_of(json::parse(text + "]"));
    };
    workflow->start();
    EXPECT_EQ(named(events_so_far(), "start").size(), 1u);
    workflow->tick();
    const std::vector<Span> after_one = events_so_far();
    EXPECT_EQ(named(after_one, "tick").size(), 1u);
    EXPECT_EQ(named(after_one, "invoke").size(), 2u);
    EXPECT_TRUE(named(after_one, "run").empty());
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    EXPECT_EQ(json::parse(read_text(profile)).back().at("name"), "run");
}

TEST(TimingFile, UnwritableFileIsTheLastError) {
    // The profile cannot be created (trace/ is a file): the run goes on without it, the failure
    // is the workflow's last error, and the run record names no profile.
    ScratchDir dir;
    const Runtime runtime(fixture_options());
    const std::string file = timed_chain(dir.path(), 2, "trace_timings: true");
    write_text_file(dir.path() / "out" / "trace", "a file, not a directory\n");
    const std::unique_ptr<Workflow> workflow = runtime.open(file);
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    const StatusSnapshot status = workflow->status();
    ASSERT_TRUE(status.last_error.has_value());
    EXPECT_EQ(status.last_error->code, ErrorCode::IO_ERROR);
    EXPECT_NE(status.health, praenora::Health::healthy);
    workflow->close();
    EXPECT_TRUE(record_of(dir.path() / "out").at("execution").at("timings").is_null());
    EXPECT_EQ(record_of(dir.path() / "out").at("execution").at("status"), "completed");
}

namespace {

constexpr const char* kSimulation = "praenora.simulation@0";
constexpr const char* kConversion = "praenora.model-conversion@0";
constexpr const char* kSimCore = "praenora.sim-core@0";
constexpr const char* kArrayStore = "praenora.array-store@0";

// The fixture modules and providers `providers` (directories below the test providers').
RuntimeOptions provider_options(const std::vector<std::string>& providers) {
    RuntimeOptions options = fixture_options();
    for (const std::string& provider : providers) {
        options.provider_paths.push_back(std::string(PRAENORA_TEST_PROVIDERS_DIR) + "/" +
                                         provider);
    }
    return options;
}

// test.single with step a bound to simulating-module (with its kernel), which runs its plan
// through test-simulation each tick, for `ticks` ticks, its output written to `out` below `dir`
// with `outputs` (YAML flow mapping entries) beside the directory.
std::string simulating_single(const fs::path& dir, int ticks, const std::string& outputs) {
    const std::string file =
        write_config(dir, "test.single", "run: { ticks: " + std::to_string(ticks) + ", seed: 7 }\n",
                     step("a", "simulating-module", "{ kernel: true }"),
                     "outputs: { directory: out" + (outputs.empty() ? "" : ", " + outputs) +
                         " }\n");
    write_text_file(dir / "source.json", R"({"values": [0.6931471805599453, 16]})");
    return file;
}

// test.single with step a bound to sim-core-module (its default model), which describes the
// service in initialize and simulates through test-sim-core each tick, for `ticks` ticks, its
// output written to `out` below `dir` with `outputs` (YAML flow mapping entries) beside the
// directory.
std::string sim_core_single(const fs::path& dir, int ticks, const std::string& outputs,
                            const std::string& run = "") {
    return write_config(dir, "test.single",
                        "run: { ticks: " + std::to_string(ticks) + ", seed: 7" + run + " }\n",
                        step("a", "sim-core-module"),
                        "outputs: { directory: out" + (outputs.empty() ? "" : ", " + outputs) +
                            " }\n");
}

// test.single with step a bound to anomaly-module, which opens a session of the array store service
// in create and, each tick, reads an array of the store fixtures/stores/field.zarr and publishes a
// new one through test-array-store, for `ticks` ticks, its output written to out/ below `dir`.
std::string anomaly_single(const fs::path& dir, int ticks, const std::string& run = "") {
    fs::copy(fs::path(PRAENORA_TEST_FIXTURES_DIR) / "stores" / "field.zarr", dir / "field.zarr",
             fs::copy_options::recursive);
    return write_config(dir, "test.single",
                        "run: { ticks: " + std::to_string(ticks) + ", seed: 7" + run + " }\n",
                        step("a", "anomaly-module", "{ path: field.zarr }"),
                        "outputs: { directory: out }\n");
}

// What step `id` of `status` used of the service `key`; the test fails when it is not listed.
ServiceTimings service_of(const StatusSnapshot& status, const std::string& id,
                          const std::string& key) {
    const auto& services = step_status(status, id).timings.services;
    const auto found = services.find(key);
    if (found == services.end()) {
        ADD_FAILURE() << "step " << id << " lists no service " << key;
        return ServiceTimings{};
    }
    return found->second;
}

} // namespace

TEST(RunTimings, SimulationServiceTimeIsCounted) {
    // simulating-module looks the simulation service up in create, opens a session, prepares a
    // plan and opens a kernel in initialize, and runs the plan in each invoke, through
    // test-simulation: the step's service time counts those calls, and the invocations' services
    // part holds the runs. The step lists the service before any call.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-simulation"}));
    const std::unique_ptr<Workflow> workflow =
        runtime.open(simulating_single(dir.path(), 2, ""));
    const ServiceTimings before = service_of(workflow->status(), "a", kSimulation);
    EXPECT_EQ(before.calls, 0u);
    EXPECT_EQ(before.total_ns, 0);
    EXPECT_EQ(before.lookups, 0u);
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);

    const StatusSnapshot status = workflow->status();
    const praenora::StepTimings& timings = step_status(status, "a").timings;
    EXPECT_EQ(timings.services.size(), 1u);
    const ServiceTimings simulation = service_of(status, "a", kSimulation);
    EXPECT_GT(simulation.calls, 0u);
    EXPECT_GT(simulation.total_ns, 0);
    EXPECT_GE(simulation.lookups, 1u);
    EXPECT_GE(simulation.lookup_ns, 0);
    EXPECT_GT(timings.invocations.services_ns, 0);
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_GT(timings.initialize->services_ns, 0);
    // The calls' services parts are a part of the step's service time.
    EXPECT_LE(timings.invocations.services_ns + timings.initialize->services_ns,
              simulation.total_ns);
    // The invocations' parts still add up: the services part is no longer the module's.
    EXPECT_GE(timings.invocations.module_ns, 0);

    const json recorded = final_step(*workflow, "a").at("timings").at("services").at(kSimulation);
    EXPECT_EQ(recorded.at("calls"), simulation.calls);
    EXPECT_EQ(recorded.at("total_ns"), simulation.total_ns);
    EXPECT_EQ(recorded.at("lookups"), simulation.lookups);
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST(RunTimings, SimulationServiceTimedInTheModuleHost) {
    // simulating-module in its module host, where test-simulation is loaded and its forwarding
    // table times the module's calls: the step's service time counts them as in the runtime's
    // process, with the services parts of the calls that made them.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-simulation"}));
    const std::string file = write_config(
        dir.path(), "test.single", "run: { ticks: 2, seed: 7, isolation: { mode: process } }\n",
        step("a", "simulating-module", "{ kernel: true }"));
    write_text_file(dir.path() / "source.json", R"({"values": [0.6931471805599453, 16]})");
    const std::unique_ptr<Workflow> workflow = runtime.open(file);
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();

    const StatusSnapshot status = workflow->status();
    const praenora::StepTimings& timings = step_status(status, "a").timings;
    EXPECT_EQ(timings.services.size(), 1u);
    const ServiceTimings simulation = service_of(status, "a", kSimulation);
    EXPECT_GT(simulation.calls, 0u);
    EXPECT_GT(simulation.total_ns, 0);
    EXPECT_GE(simulation.lookups, 1u);
    EXPECT_GT(timings.invocations.services_ns, 0);
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_GT(timings.initialize->services_ns, 0);
    EXPECT_GT(timings.invocations.transport_ns, 0);
    EXPECT_LE(timings.invocations.services_ns + timings.initialize->services_ns,
              simulation.total_ns);
    const json recorded = final_step(*workflow, "a").at("timings").at("services").at(kSimulation);
    EXPECT_EQ(recorded.at("calls"), simulation.calls);
}
#endif

TEST(RunTimings, ConversionServiceTimeIsCounted) {
    // converting-module requires the model conversion service and can use the simulation
    // service; without its parameter simulate it never asks for the latter. It converts its model
    // in initialize, through test-conversion: the step's service time counts the conversion, and
    // the simulation service, which resolved through test-simulation, is listed unused.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-conversion", "test-simulation"}));
    const std::string file = write_config(dir.path(), "test.single", "run: { ticks: 1 }\n",
                                          step("a", "converting-module"));
    const std::unique_ptr<Workflow> workflow = runtime.open(file);
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);

    const StatusSnapshot status = workflow->status();
    const praenora::StepTimings& timings = step_status(status, "a").timings;
    EXPECT_EQ(timings.services.size(), 2u);
    const ServiceTimings conversion = service_of(status, "a", kConversion);
    EXPECT_GT(conversion.calls, 0u);
    EXPECT_GT(conversion.total_ns, 0);
    EXPECT_GE(conversion.lookups, 1u);
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_GT(timings.initialize->services_ns, 0);
    EXPECT_LE(timings.initialize->services_ns, conversion.total_ns);
    const ServiceTimings simulation = service_of(status, "a", kSimulation);
    EXPECT_EQ(simulation.calls, 0u);
    EXPECT_EQ(simulation.total_ns, 0);
    EXPECT_EQ(simulation.lookups, 0u);
}

TEST(RunTimings, SimCoreServiceTimeIsCounted) {
    // sim-core-module looks the simulation core service up in create, describes it in initialize
    // and simulates in each invoke, through test-sim-core: the step's service time counts the
    // describe and the two simulations, and the calls' services parts hold them. The step lists
    // the service before any call.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-sim-core"}));
    const std::unique_ptr<Workflow> workflow = runtime.open(sim_core_single(dir.path(), 2, ""));
    const ServiceTimings before = service_of(workflow->status(), "a", kSimCore);
    EXPECT_EQ(before.calls, 0u);
    EXPECT_EQ(before.total_ns, 0);
    EXPECT_EQ(before.lookups, 0u);
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);

    const StatusSnapshot status = workflow->status();
    const praenora::StepTimings& timings = step_status(status, "a").timings;
    EXPECT_EQ(timings.services.size(), 1u);
    const ServiceTimings sim_core = service_of(status, "a", kSimCore);
    EXPECT_EQ(sim_core.calls, 3u); // one describe, two simulations
    EXPECT_GT(sim_core.total_ns, 0);
    EXPECT_GE(sim_core.lookups, 1u);
    EXPECT_GE(sim_core.lookup_ns, 0);
    EXPECT_GT(timings.invocations.services_ns, 0);
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_GT(timings.initialize->services_ns, 0);
    EXPECT_LE(timings.invocations.services_ns + timings.initialize->services_ns,
              sim_core.total_ns);
    EXPECT_GE(timings.invocations.module_ns, 0);

    const json recorded = final_step(*workflow, "a").at("timings").at("services").at(kSimCore);
    EXPECT_EQ(recorded.at("calls"), sim_core.calls);
    EXPECT_EQ(recorded.at("total_ns"), sim_core.total_ns);
    EXPECT_EQ(recorded.at("lookups"), sim_core.lookups);
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST(RunTimings, SimCoreServiceTimedInTheModuleHost) {
    // sim-core-module in its module host, where test-sim-core is loaded and its forwarding table
    // times the module's calls: the step's service time counts them as in the runtime's process.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-sim-core"}));
    const std::unique_ptr<Workflow> workflow = runtime.open(
        sim_core_single(dir.path(), 2, "", ", isolation: { mode: process }"));
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();

    const StatusSnapshot status = workflow->status();
    const praenora::StepTimings& timings = step_status(status, "a").timings;
    EXPECT_EQ(timings.services.size(), 1u);
    const ServiceTimings sim_core = service_of(status, "a", kSimCore);
    EXPECT_EQ(sim_core.calls, 3u);
    EXPECT_GT(sim_core.total_ns, 0);
    EXPECT_GE(sim_core.lookups, 1u);
    EXPECT_GT(timings.invocations.services_ns, 0);
    ASSERT_TRUE(timings.initialize.has_value());
    EXPECT_GT(timings.initialize->services_ns, 0);
    EXPECT_GT(timings.invocations.transport_ns, 0);
    EXPECT_LE(timings.invocations.services_ns + timings.initialize->services_ns,
              sim_core.total_ns);
    const json recorded = final_step(*workflow, "a").at("timings").at("services").at(kSimCore);
    EXPECT_EQ(recorded.at("calls"), sim_core.calls);
}
#endif

namespace {

// What the array store service's timings are after a run of anomaly_single() for 2 ticks, wherever
// its step ran: the calls that anomaly-module makes, all counted and none outside the calls of the
// module.
void expect_array_store_timings(const Workflow& workflow) {
    const StatusSnapshot status = workflow.status();
    const praenora::StepTimings& timings = step_status(status, "a").timings;
    EXPECT_EQ(timings.services.size(), 1u);
    const ServiceTimings store = service_of(status, "a", kArrayStore);
    // open_session in create and close_session in destroy; in each invoke open_path, read,
    // create_store, create_array and write for each of four arrays, commit, close_writer and
    // close_reader. The buffer's release is not a timed call.
    EXPECT_EQ(store.calls, 2u + 2u * 14u);
    EXPECT_GT(store.total_ns, 0);
    EXPECT_GE(store.lookups, 1u);
    EXPECT_GE(store.lookup_ns, 0);
    EXPECT_GT(timings.invocations.services_ns, 0);
    EXPECT_LE(timings.invocations.services_ns, store.total_ns);
    EXPECT_GE(timings.invocations.module_ns, 0);
    const json recorded = final_step(workflow, "a").at("timings").at("services").at(kArrayStore);
    EXPECT_EQ(recorded.at("calls"), store.calls);
    EXPECT_EQ(recorded.at("total_ns"), store.total_ns);
    EXPECT_EQ(recorded.at("lookups"), store.lookups);
}

} // namespace

TEST(RunTimings, ArrayStoreServiceTimeIsCounted) {
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-array-store"}));
    const std::unique_ptr<Workflow> workflow = runtime.open(anomaly_single(dir.path(), 2));
    EXPECT_EQ(service_of(workflow->status(), "a", kArrayStore).calls, 0u);
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);
    expect_array_store_timings(*workflow);
}

#ifndef _WIN32
TEST(RunTimings, ArrayStoreServiceTimedInTheModuleHost) {
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-array-store"}));
    const std::unique_ptr<Workflow> workflow =
        runtime.open(anomaly_single(dir.path(), 2, ", isolation: { mode: process }"));
    ASSERT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    expect_array_store_timings(*workflow);
    EXPECT_GT(step_status(workflow->status(), "a").timings.invocations.transport_ns, 0);
}
#endif

TEST(RunTimings, OutputsUnchangedWithForwardingTables) {
    // The module is served the runtime's forwarding table, which hands the provider's results
    // over as they are: simulating-module's recorded outputs are its known results (those of
    // Api.RunSimulatesThroughTheSimulationService), and the same bytes with the timing profile and
    // without.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-simulation"}));
    const std::string file = simulating_single(dir.path(), 2, "trace_messages: true");
    const auto run = [&](const char* name, bool profiled) {
        WorkflowOptions options;
        options.output_dir = utf8(dir.path() / name);
        options.trace_timings = profiled;
        const std::unique_ptr<Workflow> workflow = runtime.open(file, options);
        EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
        workflow->close();
        return dir.path() / name;
    };
    const fs::path plain = run("plain", false);
    const fs::path profiled = run("profiled", true);
    const std::string recorded = read_text(plain / "outputs" / "result.jsonl");
    EXPECT_EQ(recorded, read_text(profiled / "outputs" / "result.jsonl"));
    EXPECT_EQ(read_text(plain / "trace" / "messages.jsonl"),
              read_text(profiled / "trace" / "messages.jsonl"));
    EXPECT_EQ(record_of(plain).at("fingerprint"), record_of(profiled).at("fingerprint"));

    const json expected = {{"ok", true},
                           {"columns", {"time", "x", "y", "total"}},
                           {"rows", {{0, 16, 3, 19}, {1, 8, 3, 11}, {2, 4, 3, 7}}},
                           {"rates", {-5.545177444479562, 0}}};
    std::istringstream lines(recorded);
    std::string line;
    int count = 0;
    while (std::getline(lines, line)) {
        ++count;
        const json data = json::parse(line).at("data");
        std::string where;
        EXPECT_TRUE(praenora::test::json_near(data, expected, 1e-12, 0.0, &where))
            << where << "\n"
            << data.dump();
    }
    EXPECT_EQ(count, 2);
}

TEST(TimingFile, ServiceEventsOnTheStepTrack) {
    // Each service call simulating-module makes is a span of category service on its step's
    // track, within the module span of its call, named after the function, with the service's
    // key; its lookup in create is a service.lookup span there, with the service's name, major and
    // whether a table was provided. None is on another thread.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-simulation"}));
    const std::vector<Span> spans = spans_of(profiled_run(
        runtime, simulating_single(dir.path(), 2, "trace_timings: true"), dir.path() / "out"));
    const std::vector<Span> modules = named(spans, "module");
    std::vector<Span> services;
    std::copy_if(spans.begin(), spans.end(), std::back_inserter(services),
                 [](const Span& span) { return span.cat == "service"; });
    ASSERT_FALSE(services.empty());
    std::set<std::string> names;
    for (const Span& span : services) {
        names.insert(span.name);
        EXPECT_EQ(span.tid, 2) << shown(span); // the first step's worker
        EXPECT_EQ(holders(span, modules).size(), 1u) << shown(span);
        EXPECT_FALSE(span.args.contains("thread")) << shown(span);
        if (span.name == "service.lookup") {
            EXPECT_EQ(span.args, json({{"service", "praenora.simulation"},
                                       {"major", 0},
                                       {"provided", true}}))
                << shown(span);
            const std::vector<Span> held = holders(span, modules);
            ASSERT_EQ(held.size(), 1u);
            EXPECT_EQ(held.front().args.at("call"), "create") << shown(held.front());
        } else {
            EXPECT_EQ(span.args, json({{"service", kSimulation}})) << shown(span);
        }
    }
    for (const char* name : {"service.lookup", "praenora.simulation.open_session",
                             "praenora.simulation.prepare", "praenora.simulation.open_kernel",
                             "praenora.simulation.run", "praenora.simulation.close_plan"}) {
        EXPECT_EQ(names.count(name), 1u) << name;
    }
    std::size_t runs = 0;
    for (const Span& span : named(services, "praenora.simulation.run")) {
        const std::vector<Span> held = holders(span, modules);
        ASSERT_EQ(held.size(), 1u);
        EXPECT_EQ(held.front().args.at("call"), "invoke");
        ++runs;
    }
    EXPECT_EQ(runs, 2u);
}

TEST(TimingFile, SimCoreCallsAreEvents) {
    // Each call sim-core-module makes of the simulation core service is a span of category service
    // on its step's track, within the module span of its call, named after the function with the
    // service's key: describe in initialize, simulate in each invoke; its lookup in create is a
    // service.lookup span with the service's name, major and whether a table was provided.
    ScratchDir dir;
    const Runtime runtime(provider_options({"test-sim-core"}));
    const std::vector<Span> spans = spans_of(profiled_run(
        runtime, sim_core_single(dir.path(), 2, "trace_timings: true"), dir.path() / "out"));
    const std::vector<Span> modules = named(spans, "module");
    std::vector<Span> services;
    std::copy_if(spans.begin(), spans.end(), std::back_inserter(services),
                 [](const Span& span) { return span.cat == "service"; });
    ASSERT_FALSE(services.empty());
    for (const Span& span : services) {
        EXPECT_EQ(span.tid, 2) << shown(span); // the first step's worker
        EXPECT_EQ(holders(span, modules).size(), 1u) << shown(span);
        EXPECT_FALSE(span.args.contains("thread")) << shown(span);
        if (span.name == "service.lookup") {
            EXPECT_EQ(span.args, json({{"service", "praenora.sim-core"},
                                       {"major", 0},
                                       {"provided", true}}))
                << shown(span);
        } else {
            EXPECT_EQ(span.args, json({{"service", kSimCore}})) << shown(span);
        }
    }
    const std::vector<Span> lookups = named(services, "service.lookup");
    ASSERT_EQ(lookups.size(), 1u);
    EXPECT_EQ(holders(lookups.front(), modules).front().args.at("call"), "create");
    const std::vector<Span> describes = named(services, "praenora.sim-core.describe");
    ASSERT_EQ(describes.size(), 1u);
    EXPECT_EQ(holders(describes.front(), modules).front().args.at("call"), "initialize");
    const std::vector<Span> simulations = named(services, "praenora.sim-core.simulate");
    ASSERT_EQ(simulations.size(), 2u);
    for (const Span& span : simulations) {
        EXPECT_EQ(holders(span, modules).front().args.at("call"), "invoke");
    }
    EXPECT_EQ(services.size(), 4u);
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST(TimingFile, ModuleHostTrack) {
    // Each step in a module host has a track of its own: thread 1 of its module host's process,
    // named after the step, which the process's metadata name too. Its module spans, measured in
    // the module host, lie within the calls' spans on the run's thread (on the system's one steady
    // clock), unless the runtime placed them by their durations ("clock": "estimated"); its
    // service calls and lookups are there too, within them.
    ScratchDir dir;
    const fs::path log = dir.path() / "run.log";
    RuntimeOptions options = provider_options({"test-simulation"});
    options.logging.level = praenora::LogLevel::debug;
    options.logging.format = LogFormat::json;
    options.logging.file = utf8(log);
    const Runtime runtime(options);
    const std::string file = write_config(
        dir.path(), "test.chain", "run: { ticks: 2, seed: 7, isolation: { mode: process } }\n",
        step("a", "fx-noop") + step("b", "fx-noop"),
        "outputs: { directory: out, trace_timings: true }\n");
    const std::unique_ptr<Workflow> workflow = runtime.open(file);
    const std::int64_t pid = workflow->status().pid;
    EXPECT_EQ(workflow->run().final_state, WorkflowState::completed);
    workflow->close();
    const json events = json::parse(read_text(profile_of(dir.path() / "out")));

    // The module hosts' process ids, as the step's logs name them.
    std::map<std::string, std::int64_t> hosts;
    std::istringstream lines(read_text(log));
    for (std::string line; std::getline(lines, line);) {
        const json record = json::parse(line);
        const json& attributes = record.at("attributes");
        if (attributes.value("praenora.event", std::string()) == "module_host.started") {
            hosts[attributes.at("logger").get<std::string>()] =
                attributes.at("praenora.pid").get<std::int64_t>();
        }
    }
    ASSERT_EQ(hosts.size(), 2u);

    const auto processes = metadata(events, "process_name");
    const auto threads = metadata(events, "thread_name");
    const std::vector<Span> spans = spans_of(events);
    for (const char* id : {"a", "b"}) {
        SCOPED_TRACE(id);
        const std::int64_t host = hosts.at(std::string("module.") + id);
        EXPECT_NE(host, pid);
        EXPECT_EQ(processes.at({host, 0}), std::string("praenora-module-host ") + id);
        EXPECT_EQ(threads.at({host, 1}), std::string("praenora:") + id);
        // No worker of the step's in this process.
        for (const auto& [where, name] : threads) {
            EXPECT_FALSE(where.first == pid && name == std::string("praenora:") + id);
        }
        std::map<std::string, int> calls;
        for (const Span& module : named(spans, "module")) {
            if (module.pid != host) {
                continue;
            }
            EXPECT_EQ(module.tid, 1) << shown(module);
            EXPECT_EQ(module.cat, "step") << shown(module);
            const std::string call = module.args.at("call").get<std::string>();
            ++calls[call];
            if (module.args.value("clock", std::string()) == "estimated") {
                continue;
            }
            // The run's thread's span of the call: the call part of an invoke, or the lifecycle
            // call of this step.
            std::size_t holding = 0;
            for (const Span& outer : spans) {
                const bool of_the_call =
                    call == "invoke" ? outer.name == "call"
                                     : outer.name == call && outer.args.value("step", "") == id;
                if (outer.pid == pid && outer.tid == 1 && of_the_call &&
                    outer.start <= module.start && module.end <= outer.end) {
                    ++holding;
                }
            }
            EXPECT_EQ(holding, 1u) << shown(module);
        }
        EXPECT_EQ(
            calls,
            (std::map<std::string, int>{
                {"create", 1}, {"initialize", 1}, {"invoke", 2}, {"finalize", 1}, {"destroy", 1}}));
    }
    // Every track of a span is named.
    for (const Span& span : spans) {
        EXPECT_EQ(threads.count({span.pid, span.tid}), 1u) << shown(span);
    }

    // simulating-module's service calls and lookups, measured in its module host, are on its
    // track, each within the module span of its call.
    const std::string simulating =
        write_config(dir.path() / "simulating", "test.single",
                     "run: { ticks: 2, seed: 7, isolation: { mode: process } }\n",
                     step("a", "simulating-module", "{ kernel: true }"),
                     "outputs: { directory: out, trace_timings: true }\n");
    write_text_file(dir.path() / "simulating" / "source.json",
                    R"({"values": [0.6931471805599453, 16]})");
    const std::vector<Span> simulated =
        spans_of(profiled_run(runtime, simulating, dir.path() / "simulating" / "out"));
    const std::vector<Span> modules = named(simulated, "module");
    std::set<std::string> names;
    for (const Span& span : simulated) {
        if (span.cat != "service") {
            continue;
        }
        names.insert(span.name);
        EXPECT_NE(span.pid, pid) << shown(span);
        EXPECT_EQ(span.tid, 1) << shown(span);
        EXPECT_EQ(holders(span, modules).size(), 1u) << shown(span);
    }
    for (const char* name : {"service.lookup", "praenora.simulation.open_session",
                             "praenora.simulation.prepare", "praenora.simulation.run"}) {
        EXPECT_EQ(names.count(name), 1u) << name;
    }
}
#endif
