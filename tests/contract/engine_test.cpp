// The execution engine: fixture workflows (test.single, test.loop, test.chain) of the test catalog
// run with fixture modules, through validate_workflow(). Covers envelopes, message routing (delay 0
// and delay 1), the checks of module results, fail-fast failures with cleanup in reverse order,
// timeouts, unresponsive modules, stop requests, the files a run writes (run record, outputs
// and message trace), and model sets (test.models with fx-models): the copies of a model-files
// input in the work root, data: URIs and the hrefs of candidates.
#include "engine/engine.hpp"
#include "engine/envelope.hpp"

#include "api/validation.hpp"
#include "catalog/catalog.hpp"
#include "core/paths.hpp"
#include "core/semver.hpp"
#include "core/sha256.hpp"
#include "document/json_util.hpp"
#include "document/schema_registry.hpp"
#include "instance/services.hpp"
#include "loader/library_gate.hpp"
#include "observability/metrics.hpp"

#include "instance_fixtures.hpp"
#include "module_fixtures.hpp"
#include "sandbox_support.hpp"
#include "test_support.hpp"
#include "validation_fixtures.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/runtime/options.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/version.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::Error;
using praenora::ErrorCode;
using praenora::Health;
using praenora::RunSummary;
using praenora::StatusSnapshot;
using praenora::StepState;
using praenora::StepStatus;
using praenora::TickResult;
using praenora::WorkflowOptions;
using praenora::WorkflowState;
using praenora::detail::Engine;
using praenora::detail::EngineSettings;
using praenora::detail::MetricsRegistry;
using praenora::detail::path_from_utf8;
using praenora::detail::path_to_utf8;
using praenora::detail::ServiceRegistry;
using praenora::test::CapturedLogs;
using praenora::test::ScratchDir;
using praenora::test::TestGate;
using praenora::test::write_text_file;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace {

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// The praenora::Error that `call` throws; fails the test when it throws none.
template <class Call> Error error_of(Call&& call) {
    try {
        call();
    } catch (const Error& error) {
        return error;
    }
    ADD_FAILURE() << "no praenora::Error was thrown";
    return Error(ErrorCode::OK, "nothing thrown");
}

json details_of(const Error& error) { return json::parse(error.details_json()); }

// A configuration of `workflow` with the given sections (each a complete YAML block).
std::string config(const std::string& workflow, const std::string& run, const std::string& inputs,
                   const std::string& steps,
                   const std::string& outputs = "outputs: { directory: out, trace_messages: "
                                                "true }\n") {
    return "kind: workflow-config\n"
           "format_version: \"0.1.0\"\n"
           "workflow: { name: " +
           workflow + ", version: \"0.1.0\" }\n" + run + inputs + steps + outputs;
}

// The json-document input `source` of test.single and test.chain (source.json, written by
// EngineFixture::open()).
const char* const kJsonSource = "inputs:\n"
                                "  source: { source: json-document, path: source.json }\n";

// A step block binding `step` to fixture module `module` with `parameters`, plus `extra` lines
// (indented by four spaces).
std::string step(const std::string& id, const std::string& module,
                 const std::string& parameters = "{}", const std::string& extra = "") {
    return "  " + id + ":\n    module: { name: " + module +
           ", version: \"0.1.0\" }\n    parameters: " + parameters + "\n" + extra;
}

// test.single (inputs.source -> a -> outputs.result), three ticks, with step a bound to `module`.
std::string single(const std::string& module, const std::string& parameters = "{}",
                   const std::string& extra = "") {
    return config("test.single", "run: { ticks: 3, seed: 7 }\n", kJsonSource,
                  "steps:\n" + step("a", module, parameters, extra));
}

// Everything an engine test uses: a scratch directory holding the configuration and its data, the
// captured logs, the metrics and the engine itself.
struct EngineFixture {
    ScratchDir dir;
    CapturedLogs logs;
    MetricsRegistry metrics;
    std::unique_ptr<Engine> engine;

    // Writes source.json and `yaml`, validates it and builds the engine. Throws when validation
    // fails (after reporting why).
    Engine& open(const std::string& yaml, const WorkflowOptions& options = {},
                 const ServiceRegistry* services = nullptr, bool validate_payloads = true) {
        // The name holds a non-ASCII character (a JSON escape in the file).
        write_text_file(dir.path() / "source.json", "{\"value\": 42, \"name\": \"s\\u00ebd\"}");
        auto validated = praenora::test::validate_text(dir.path(), yaml, options);
        if (!validated.workflow) {
            ADD_FAILURE() << validated.report.to_text();
            throw std::runtime_error("validation failed");
        }
        EngineSettings settings;
        settings.logs = &logs.hub();
        settings.metrics = &metrics;
        settings.services = services;
        settings.validate_payloads = validate_payloads;
        engine = std::make_unique<Engine>(std::move(*validated.workflow), settings);
        return *engine;
    }

    fs::path out() const { return dir.path() / "out"; }

    const StepStatus& step_status(const StatusSnapshot& snapshot, const std::string& id) const {
        for (const StepStatus& status : snapshot.steps) {
            if (status.step == id) {
                return status;
            }
        }
        throw std::runtime_error("no step " + id + " in the status");
    }

    // (step, lifecycle call) for every "lifecycle:<call>" a module logged, in order.
    std::vector<std::string> lifecycle() const {
        std::vector<std::string> calls;
        for (const json& event : logs.events()) {
            const std::string body = event.value("body", std::string());
            if (body.rfind("lifecycle:", 0) == 0) {
                calls.push_back(event.at("attributes").at("praenora.step").get<std::string>() +
                                ":" + body.substr(10));
            }
        }
        return calls;
    }
};

std::string read_file(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// The JSON lines of `file`, parsed.
std::vector<json> json_lines(const fs::path& file) {
    std::vector<json> lines;
    std::istringstream text(read_file(file));
    for (std::string line; std::getline(text, line);) {
        lines.push_back(json::parse(line));
    }
    return lines;
}

// The schema of `kind` at the format this runtime writes (the protocol's version for the pmp-*
// documents).
const praenora::detail::CompiledSchema& schema_of(const char* kind) {
    const auto& formats = praenora::version_info().formats;
    const auto format = formats.find(kind);
    return praenora::detail::SchemaRegistry::builtin().for_kind(
        kind,
        praenora::detail::parse_semver(format != formats.end() ? format->second : "0.1.0"));
}

// Starts `engine` and runs it to its end.
void run_to_end(Engine& engine) {
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
    }
}

// test.chain with fx-files: a reads data/greeting.txt (relative to the configuration's directory)
// and writes it to note.txt in its work directory at its first invoke, passing the file on as the
// href a/note.txt, relative to the work root; b reads the file the href names. The test writes
// data/greeting.txt.
std::string writing_chain() {
    return config("test.chain", "run: { ticks: 3, seed: 5 }\n", kJsonSource,
                  "steps:\n" +
                      step("a", "fx-files", "{ read: data/greeting.txt, write: note.txt }") +
                      step("b", "fx-files"));
}

// Waits (up to 10 s) until step `id` is busy in the metrics.
void wait_until_busy(const EngineFixture& fixture, const std::string& id) {
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (Clock::now() < deadline) {
        if (fixture.step_status(fixture.metrics.snapshot(), id).state == StepState::busy) {
            return;
        }
        std::this_thread::sleep_for(milliseconds(1));
    }
}

// Waits (up to 10 s) until `condition` holds, and reports whether it does.
template <class Condition> bool wait_for(Condition condition) {
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (!condition()) {
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(milliseconds(1));
    }
    return true;
}

// The warnings (event teardown.skipped) about instances the teardown left alone: step -> message.
std::map<std::string, std::string> skipped_in_teardown(const EngineFixture& fixture) {
    std::map<std::string, std::string> skipped;
    for (const json& event : fixture.logs.events()) {
        const json& attributes = event.at("attributes");
        if (attributes.value("praenora.event", std::string()) == "teardown.skipped") {
            EXPECT_EQ(event.at("severity_text"), "WARN") << event.dump();
            skipped[attributes.value("praenora.step", std::string())] =
                event.value("body", std::string());
        }
    }
    return skipped;
}

} // namespace

TEST(Envelope, BuildsTheEnvelopeOfAMessage) {
    const json envelope = praenora::detail::make_envelope(
        "9f2c4e1a7b3d5e60", 3, 4.0, praenora::detail::Endpoint::parse("estimate.state"),
        "example.state-estimate", praenora::detail::parse_semver("0.1.0"), json{{"x", 1}});
    EXPECT_EQ(envelope, json({{"pmp_version", "0.1.0"},
                              {"id", "9f2c4e1a7b3d5e60:3:estimate.state"},
                              {"type", "example.state-estimate"},
                              {"type_version", "0.1.0"},
                              {"source", "estimate.state"},
                              {"tick", 3},
                              {"logical_time", 4.0},
                              {"data", {{"x", 1}}}}));
    EXPECT_TRUE(praenora::detail::envelope_schema().validate(envelope).empty());

    const json input = praenora::detail::make_envelope(
        "0123456789abcdef", 0, 1.0, praenora::detail::Endpoint::parse("inputs.observations"),
        "pmp.observation-batch", praenora::detail::parse_semver("0.1.0"), json::object());
    EXPECT_EQ(input.at("id"), "0123456789abcdef:0:inputs.observations");
    EXPECT_EQ(input.at("source"), "inputs.observations");
    EXPECT_TRUE(praenora::detail::envelope_schema().validate(input).empty());
}

TEST(Engine, SingleEchoRunsThreeTicks) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-echo"));
    EXPECT_EQ(engine.state(), WorkflowState::created);
    EXPECT_TRUE(engine.run_record().is_null()); // nothing is recorded before the run starts
    engine.start();
    EXPECT_EQ(engine.state(), WorkflowState::ready);
    ASSERT_EQ(engine.fingerprint().size(), 64u);
    const std::string fp16 = engine.fingerprint().substr(0, 16);

    for (std::uint64_t tick = 0; tick < 3; ++tick) {
        EXPECT_FALSE(engine.finished());
        const TickResult result = engine.run_tick();
        EXPECT_EQ(result.tick, tick);
        EXPECT_EQ(result.logical_time, static_cast<double>(tick + 1)); // the window's end
        EXPECT_EQ(result.outputs, std::vector<std::string>{"result"});
        EXPECT_EQ(result.finished, tick == 2);

        const json latest = json::parse(engine.latest_outputs_json());
        ASSERT_TRUE(latest.contains("result")) << latest.dump();
        const json& envelope = latest.at("result");
        EXPECT_EQ(envelope.at("id"), fp16 + ":" + std::to_string(tick) + ":a.out");
        EXPECT_EQ(envelope.at("source"), "a.out");
        EXPECT_EQ(envelope.at("type"), "test.blob");
        EXPECT_EQ(envelope.at("type_version"), "0.1.0");
        EXPECT_EQ(envelope.at("pmp_version"), "0.1.0");
        EXPECT_EQ(envelope.at("tick"), tick);
        EXPECT_EQ(envelope.at("logical_time"), static_cast<double>(tick + 1));
        EXPECT_EQ(envelope.at("data"), json({{"value", 42},
                                             {"name", "s\xC3\xAB"
                                                      "d"}}));
        EXPECT_TRUE(schema_of("pmp-envelope").validate(envelope).empty()) << envelope.dump();
    }

    // The last tick completed the run: everything is torn down and the run record is final.
    EXPECT_TRUE(engine.finished());
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const RunSummary summary = engine.summary();
    EXPECT_EQ(summary.final_state, WorkflowState::completed);
    EXPECT_EQ(summary.ticks_completed, 3u);
    EXPECT_EQ(summary.fingerprint, engine.fingerprint());
    EXPECT_FALSE(summary.error.has_value());

    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(status.state, WorkflowState::completed);
    EXPECT_EQ(status.health, Health::healthy);
    EXPECT_EQ(status.ticks_completed, 3u);
    EXPECT_EQ(status.workflow_name, "test.single");
    EXPECT_EQ(status.fingerprint, engine.fingerprint());
    const StepStatus& a = fixture.step_status(status, "a");
    EXPECT_EQ(a.module_name, "fx-echo");
    EXPECT_EQ(a.invocations, 3u);
    EXPECT_EQ(a.succeeded, 3u);
    EXPECT_EQ(a.state, StepState::destroyed);

    EXPECT_EQ(engine.run_record().at("execution").at("status"), "completed");
    // The run is over: no more ticks.
    EXPECT_EQ(error_of([&] { engine.run_tick(); }).code(), ErrorCode::INVALID_STATE);
}

TEST(Engine, ControlCallsOutOfOrderAreInvalidState) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-echo"));
    EXPECT_EQ(error_of([&] { engine.run_tick(); }).code(), ErrorCode::INVALID_STATE);
    engine.start();
    EXPECT_EQ(error_of([&] { engine.start(); }).code(), ErrorCode::INVALID_STATE);
    EXPECT_EQ(engine.state(), WorkflowState::ready);
}

TEST(Engine, LoopFeedbackDeliversPreviousTick) {
    EngineFixture fixture;
    Engine& engine = fixture.open(config("test.loop", "run: { ticks: 3 }\n", "",
                                         "steps:\n" + step("a", "fx-echo") + step("b", "fx-echo")));
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
    }
    ASSERT_EQ(engine.state(), WorkflowState::completed);
    const std::string fp16 = engine.fingerprint().substr(0, 16);

    // What each step received, from the message trace.
    std::vector<json> a_in, b_in;
    for (const json& line : json_lines(fixture.out() / "trace" / "messages.jsonl")) {
        if (line.at("direction") == "in") {
            (line.at("step") == "a" ? a_in : b_in).push_back(line);
        }
    }
    // a.in is fed by b.out with delay 1: absent at tick 0, then the previous tick's message.
    ASSERT_EQ(a_in.size(), 2u);
    for (std::uint64_t tick = 1; tick < 3; ++tick) {
        const json& line = a_in[tick - 1];
        EXPECT_EQ(line.at("tick"), tick);
        EXPECT_EQ(line.at("port"), "in");
        const json& envelope = line.at("envelope");
        EXPECT_EQ(envelope.at("source"), "b.out");
        EXPECT_EQ(envelope.at("tick"), tick - 1);
        EXPECT_EQ(envelope.at("id"), fp16 + ":" + std::to_string(tick - 1) + ":b.out");
    }
    // b.in is fed by a.out with delay 0: the same tick's message, every tick.
    ASSERT_EQ(b_in.size(), 3u);
    for (std::uint64_t tick = 0; tick < 3; ++tick) {
        EXPECT_EQ(b_in[tick].at("tick"), tick);
        EXPECT_EQ(b_in[tick].at("envelope").at("source"), "a.out");
        EXPECT_EQ(b_in[tick].at("envelope").at("tick"), tick);
    }
}

TEST(Engine, ReplayInputEndsRunWhenExhausted) {
    EngineFixture fixture;
    write_text_file(fixture.dir.path() / "obs.csv", praenora::test::observations_csv());
    // No run.ticks: the run lasts until the observations (times 0.0, 0.5, 1.25 and 2.5) are
    // exhausted, which takes the windows [0, 1), [1, 2) and [2, 3).
    Engine& engine =
        fixture.open(config("test.single", "run: { time: { unit: d, start: 0.0, period: 1.0 } }\n",
                            "inputs:\n  source: { source: observation-csv, path: obs.csv }\n",
                            "steps:\n" + step("a", "fx-echo")));
    engine.start();
    std::vector<json> batches;
    while (!engine.finished()) {
        const TickResult result = engine.run_tick();
        batches.push_back(json::parse(engine.latest_outputs_json()).at("result").at("data"));
        EXPECT_EQ(result.finished, result.tick == 2);
    }
    ASSERT_EQ(batches.size(), 3u);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const std::vector<std::size_t> rows = {2, 1, 1};
    for (std::size_t tick = 0; tick < 3; ++tick) {
        EXPECT_EQ(batches[tick].at("window"),
                  json({{"start", static_cast<double>(tick)}, {"end", tick + 1.0}}));
        EXPECT_EQ(batches[tick].at("time_unit"), "d");
        EXPECT_EQ(batches[tick].at("observations").size(), rows[tick]);
    }
}

TEST(Engine, MalformedOutputIsOutputInvalid) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ mode: malformed_json }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::OUTPUT_INVALID) << error.to_json();
    const json details = details_of(error);
    EXPECT_EQ(details.at("raw_prefix"), R"({"outputs":{"out":{"data":)");
    EXPECT_EQ(details.at("step"), "a");
    EXPECT_EQ(details.at("tick"), 0);
    EXPECT_EQ(details.at("module"), "fx-fail@0.1.0");
    EXPECT_TRUE(contains(error.what(), "'a'")) << error.what();

    // Fail-fast: the run failed and its instance was finalized and destroyed.
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_TRUE(engine.finished());
    EXPECT_EQ(fixture.lifecycle(), (std::vector<std::string>{"a:create", "a:initialize", "a:invoke",
                                                             "a:finalize", "a:destroy"}));
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(status.health, Health::unhealthy);
    const StepStatus& a = fixture.step_status(status, "a");
    EXPECT_EQ(a.failed, 1u);
    EXPECT_EQ(a.state, StepState::failed);
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->code, ErrorCode::OUTPUT_INVALID);
    EXPECT_EQ(error_of([&] { engine.run_tick(); }).code(), ErrorCode::INVALID_STATE);
}

TEST(Engine, SchemaViolatingOutputIsOutputInvalidWithPointer) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ mode: schema_violation }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::OUTPUT_INVALID) << error.to_json();
    EXPECT_EQ(error.location().pointer, "/outputs/out/data");
    const json details = details_of(error);
    EXPECT_EQ(details.at("port"), "out");
    EXPECT_EQ(details.at("type"), "test.blob@0.1.0");
    EXPECT_EQ(engine.state(), WorkflowState::failed);

    // The run's error record keeps the location and the details of the error thrown, in the
    // summary, the status (the run's and the step's last error) and the run record.
    const RunSummary summary = engine.summary();
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->location.pointer, "/outputs/out/data");
    EXPECT_EQ(summary.error->location.file, "");
    EXPECT_EQ(json::parse(summary.error->details_json), details);
    const StatusSnapshot status = fixture.metrics.snapshot();
    ASSERT_TRUE(status.last_error.has_value());
    EXPECT_EQ(status.last_error->location.pointer, "/outputs/out/data");
    EXPECT_EQ(json::parse(status.last_error->details_json), details);
    const StepStatus& a = fixture.step_status(status, "a");
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->location.pointer, "/outputs/out/data");
    EXPECT_EQ(json::parse(a.last_error->details_json), details);
    const json record = json::parse(read_file(fixture.out() / "run-record.json"));
    EXPECT_TRUE(schema_of("run-record").validate(record).empty()) << record.dump(2);
    const json& recorded = record.at("execution").at("error");
    EXPECT_EQ(recorded.at("location"), json({{"pointer", "/outputs/out/data"}}));
    EXPECT_EQ(recorded.at("details"), details);
    EXPECT_EQ(record.at("execution").at("final_status").at("workflow").at("last_error"), recorded);
}

TEST(Engine, OutputValidationOffAcceptsSchemaViolatingData) {
    // With payload validation off, data is not checked against its message type (the structure of
    // the result still is), and the run record says so.
    EngineFixture fixture;
    Engine& engine =
        fixture.open(single("fx-fail", "{ mode: schema_violation }"), {}, nullptr, false);
    engine.start();
    const TickResult result = engine.run_tick();
    EXPECT_EQ(result.outputs, std::vector<std::string>{"result"});
    EXPECT_EQ(json::parse(engine.latest_outputs_json()).at("result").at("data"),
              "fx-fail: not an object");
    EXPECT_EQ(engine.run_record().at("execution").at("validation"), "off");
}

TEST(Engine, ValidationOffMeansNoValidationTime) {
    // The validation part is the time spent validating the outputs' data and envelopes; checking
    // the result's structure is the check's, so it is there without validation too.
    for (const bool validate : {true, false}) {
        SCOPED_TRACE(validate ? "strict" : "off");
        EngineFixture fixture;
        Engine& engine = fixture.open(single("fx-echo"), {}, nullptr, validate);
        engine.start();
        while (!engine.finished()) {
            engine.run_tick();
        }
        const praenora::InvocationTimings parts =
            fixture.step_status(fixture.metrics.snapshot(), "a").timings.invocations;
        if (validate) {
            EXPECT_GT(parts.validation_ns, 0);
        } else {
            EXPECT_EQ(parts.validation_ns, 0);
        }
        EXPECT_GT(parts.check_ns, 0);
        EXPECT_GT(parts.prepare_ns, 0);
        EXPECT_GT(parts.module_ns, 0);
    }
}

TEST(Engine, FailedInvocationsAreTimed) {
    // An invocation that fails, and one whose result is invalid, are counted with their parts.
    for (const char* parameters : {"{}", "{ mode: schema_violation }"}) {
        SCOPED_TRACE(parameters);
        EngineFixture fixture;
        Engine& engine = fixture.open(single("fx-fail", parameters));
        engine.start();
        EXPECT_NE(error_of([&] { engine.run_tick(); }).code(), ErrorCode::OK);
        const StepStatus a = fixture.step_status(fixture.metrics.snapshot(), "a");
        EXPECT_EQ(a.failed, 1u);
        EXPECT_GT(a.timings.invocations.prepare_ns, 0);
        EXPECT_GT(a.timings.invocations.module_ns, 0);
        EXPECT_GT(a.timings.invocations.transport_ns, 0);
        // Only the invalid data was validated (and found invalid).
        EXPECT_EQ(a.timings.invocations.validation_ns > 0, std::string(parameters) != "{}");
        // The teardown still finalized and destroyed the instance, and timed both.
        ASSERT_TRUE(a.timings.finalize.has_value());
        EXPECT_EQ(a.timings.finalize->outcome, "succeeded");
        ASSERT_TRUE(a.timings.destroy.has_value());
        EXPECT_EQ(a.timings.destroy->outcome, "succeeded");
    }
}

TEST(Engine, CallPartsSaturateTheServicesTime) {
    // A module host's report may give each service up to 2^63 - 1 ns: the call's services part
    // stops at the largest value instead of overflowing, and the module's part is then 0.
    using praenora::detail::add_service_timings;
    using praenora::detail::call_parts;
    using praenora::detail::CallOutcome;
    using praenora::detail::CallResult;
    const Clock::time_point waited = Clock::now();
    CallResult result;
    result.outcome = CallOutcome::succeeded;
    result.called = true;
    result.waited = waited;
    result.posted = waited;
    result.returned = waited + std::chrono::nanoseconds(1000);
    result.timing.module_start = waited + std::chrono::nanoseconds(100);
    result.timing.module_end = waited + std::chrono::nanoseconds(900);
    praenora::ServiceTimings huge;
    huge.total_ns = std::numeric_limits<std::int64_t>::max();
    add_service_timings(result.timing, "praenora.python@0", huge);
    add_service_timings(result.timing, "praenora.simulation@0", huge);
    const praenora::InvocationTimings parts = call_parts(result, result.returned);
    EXPECT_EQ(parts.services_ns, std::numeric_limits<std::int64_t>::max());
    EXPECT_EQ(parts.module_ns, 0);
    EXPECT_EQ(parts.transport_ns, 200);
}

TEST(Engine, CallPartsFollowTheModulesOwnTime) {
    using praenora::detail::add_service_timings;
    using praenora::detail::call_parts;
    using praenora::detail::CallOutcome;
    using praenora::detail::CallResult;
    using praenora::detail::lifecycle_timings;
    using std::chrono::nanoseconds;
    const Clock::time_point waited = Clock::now();

    // The module's own time is known: transport is the rest of the run's thread's window, from the
    // end of the wait until the call came back, and module the module's time less the services'.
    CallResult result;
    result.outcome = CallOutcome::failed;
    result.called = true;
    result.library_wait = nanoseconds(7);
    result.waited = waited;
    result.posted = waited + nanoseconds(30);
    result.duration = nanoseconds(1000);
    result.returned = result.posted + result.duration;
    result.timing.module_start = result.posted + nanoseconds(100);
    result.timing.module_end = result.posted + nanoseconds(900);
    praenora::ServiceTimings simulation;
    simulation.total_ns = 300;
    praenora::ServiceTimings gate;
    gate.total_ns = 50;
    add_service_timings(result.timing, "test.gate@0", gate);
    add_service_timings(result.timing, "praenora.simulation@0", simulation);
    const Clock::time_point back = result.returned + nanoseconds(20);
    praenora::InvocationTimings parts = call_parts(result, back);
    EXPECT_EQ(parts.library_wait_ns, 7);
    EXPECT_EQ(parts.transport_ns, 250); // 30 before the call was posted, 200 in it, 20 after
    EXPECT_EQ(parts.services_ns, 350);
    EXPECT_EQ(parts.module_ns, 450);
    EXPECT_EQ(parts.prepare_ns, 0);
    EXPECT_EQ(parts.check_ns, 0);
    EXPECT_EQ(parts.validation_ns, 0);
    EXPECT_EQ(parts.transport_ns + parts.module_ns + parts.services_ns, 1050); // the window
    const praenora::CallTimings call = lifecycle_timings(result, back);
    EXPECT_EQ(call.outcome, "failed");
    EXPECT_EQ(call.duration_ns, 1057); // the wait and the window: more than CallResult::duration
    EXPECT_EQ(call.library_wait_ns, 7);
    EXPECT_EQ(call.transport_ns, 250);
    EXPECT_EQ(call.module_ns, 450);
    EXPECT_EQ(call.services_ns, 350);
    EXPECT_EQ(call.library_wait_ns + call.transport_ns + call.module_ns + call.services_ns,
              call.duration_ns);

    // The services are kept sorted by key, one entry for each.
    add_service_timings(result.timing, "praenora.simulation@0", simulation);
    ASSERT_EQ(result.timing.services.size(), 2u);
    EXPECT_EQ(result.timing.services[0].first, "praenora.simulation@0");
    EXPECT_EQ(result.timing.services[0].second.total_ns, 600);
    EXPECT_EQ(result.timing.services[1].first, "test.gate@0");
    EXPECT_EQ(result.timing.services[1].second.total_ns, 50);

    // Services on several threads at once can take longer than the module's time: module is 0.
    simulation.total_ns = 1400;
    add_service_timings(result.timing, "praenora.simulation@0", simulation);
    parts = call_parts(result, back);
    EXPECT_EQ(parts.module_ns, 0);
    EXPECT_EQ(parts.services_ns, 2050);
    EXPECT_EQ(parts.transport_ns, 250);

    // The module's own time unknown (an unresponsive or crashed call, a module host's): the whole
    // window is the module's.
    CallResult unknown;
    unknown.outcome = CallOutcome::unresponsive;
    unknown.called = true;
    unknown.waited = waited;
    unknown.duration = nanoseconds(5000);
    const Clock::time_point abandoned = waited + nanoseconds(5040);
    parts = call_parts(unknown, abandoned);
    EXPECT_EQ(parts.module_ns, 5040);
    EXPECT_EQ(parts.transport_ns, 0);
    EXPECT_EQ(parts.services_ns, 0);
    const praenora::CallTimings unresponsive = lifecycle_timings(unknown, abandoned);
    EXPECT_EQ(unresponsive.outcome, "unresponsive");
    EXPECT_EQ(unresponsive.duration_ns, 5040);
    EXPECT_EQ(unresponsive.module_ns, unresponsive.duration_ns);

    // A call that was refused, or stopped while it waited for its library, has the wait, and the
    // hand-back of its refusal as its transport; the module was not called.
    CallResult refused;
    refused.outcome = CallOutcome::refused;
    refused.library_wait = nanoseconds(40);
    refused.waited = waited;
    const praenora::CallTimings wait = lifecycle_timings(refused, waited + nanoseconds(3));
    EXPECT_EQ(wait.outcome, "refused");
    EXPECT_EQ(wait.duration_ns, 43);
    EXPECT_EQ(wait.library_wait_ns, 40);
    EXPECT_EQ(wait.transport_ns, 3);
    EXPECT_EQ(wait.module_ns + wait.services_ns, 0);

    // A call that never came to the library's gate has no window.
    CallResult never;
    const praenora::CallTimings none = lifecycle_timings(never, waited);
    EXPECT_EQ(none.duration_ns, 0);
    EXPECT_EQ(none.library_wait_ns + none.transport_ns + none.module_ns + none.services_ns, 0);
}

TEST(Engine, UnknownPortIsOutputInvalid) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ mode: unknown_port }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::OUTPUT_INVALID) << error.to_json();
    EXPECT_EQ(error.location().pointer, "/outputs/undeclared");
    EXPECT_EQ(details_of(error).at("port"), "undeclared");
    EXPECT_TRUE(contains(error.what(), "undeclared")) << error.what();
}

TEST(Engine, MissingRequiredOutputIsOutputInvalid) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ mode: missing_required_output }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::OUTPUT_INVALID) << error.to_json();
    EXPECT_EQ(error.location().pointer, "/outputs");
    EXPECT_EQ(details_of(error).at("port"), "out");
    EXPECT_TRUE(contains(error.what(), "required")) << error.what();
}

TEST(Engine, ModuleDefinedStatusIsNamedSo) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ phase: invoke, status: 10001 }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::STEP_FAILED) << error.to_json();
    EXPECT_TRUE(contains(error.what(), "with status 10001 (module-defined): ")) << error.what();
    EXPECT_EQ(details_of(error).at("cause").at("code"), 10001);
}

TEST(Engine, ModuleFailureFailsFastAndCleansUp) {
    EngineFixture fixture;
    // test.chain: inputs.source -> a -> b -> outputs.result; a fails at its second invocation.
    Engine& engine = fixture.open(
        config("test.chain", "run: { ticks: 5 }\n", kJsonSource,
               "steps:\n" + step("a", "fx-fail", "{ phase: invoke, at_invocation: 2 }") +
                   step("b", "fx-lifecycle")));
    engine.start();
    EXPECT_EQ(engine.run_tick().tick, 0u);
    const Error error = error_of([&] { engine.run_tick(); });

    EXPECT_EQ(error.code(), ErrorCode::STEP_FAILED) << error.to_json();
    EXPECT_TRUE(contains(error.what(), "failed at tick 1 with status 11 (FAILED): "))
        << error.what();
    const json details = details_of(error);
    EXPECT_EQ(details.at("step"), "a");
    EXPECT_EQ(details.at("tick"), 1);
    EXPECT_EQ(details.at("phase"), "invoke");
    EXPECT_EQ(details.at("cause").at("code"), 11);
    EXPECT_EQ(details.at("cause").at("message"),
              "fx-fail: injected failure in invoke at invocation 2");
    // fx-fail declares diagnostics; they were collected before the teardown.
    EXPECT_EQ(details.at("diagnostics"), json({{"invocations", 2}}));
    EXPECT_TRUE(contains(error.what(), "injected failure")) << error.what();

    // Fail-fast: b is not invoked in tick 1. Then every ready instance is finalized, last created
    // first, and only then is every instance destroyed, again last created first.
    EXPECT_EQ(fixture.lifecycle(),
              (std::vector<std::string>{"a:create", "a:initialize", "b:create", "b:initialize",
                                        "a:invoke", "b:invoke", "a:invoke", "b:finalize",
                                        "a:finalize", "b:destroy", "a:destroy"}));

    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_TRUE(engine.finished());
    const RunSummary summary = engine.summary();
    EXPECT_EQ(summary.final_state, WorkflowState::failed);
    EXPECT_EQ(summary.ticks_completed, 1u);
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->code, ErrorCode::STEP_FAILED);
    EXPECT_EQ(summary.error->message, error.what());
    EXPECT_EQ(summary.error->tick, std::optional<std::uint64_t>(1));
    EXPECT_EQ(json::parse(summary.error->cause_json).at("code"), 11);
    // Its details are those of the error thrown: step, module, phase, tick, cause, diagnostics.
    EXPECT_EQ(json::parse(summary.error->details_json), details);

    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(status.state, WorkflowState::failed);
    EXPECT_EQ(status.health, Health::unhealthy);
    ASSERT_TRUE(status.last_error.has_value());
    EXPECT_EQ(status.last_error->code, ErrorCode::STEP_FAILED);
    const StepStatus& a = fixture.step_status(status, "a");
    EXPECT_EQ(a.invocations, 2u);
    EXPECT_EQ(a.succeeded, 1u);
    EXPECT_EQ(a.failed, 1u);
    EXPECT_EQ(a.state, StepState::failed);
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(json::parse(a.last_error->details_json), details);
    const StepStatus& b = fixture.step_status(status, "b");
    EXPECT_EQ(b.invocations, 1u);
    EXPECT_EQ(b.state, StepState::destroyed);

    // The final run record says how the run ended.
    const json record = json::parse(read_file(fixture.out() / "run-record.json"));
    EXPECT_TRUE(schema_of("run-record").validate(record).empty()) << record.dump(2);
    EXPECT_EQ(record.at("execution").at("status"), "failed");
    EXPECT_EQ(record.at("execution").at("ticks_completed"), 1);
    EXPECT_EQ(record.at("execution").at("error").at("name"), "STEP_FAILED");
    EXPECT_EQ(record.at("execution").at("error").at("cause").at("code"), 11);
    EXPECT_EQ(record.at("execution").at("error").at("location"), nullptr);
    EXPECT_EQ(record.at("execution").at("error").at("details"), details);
    EXPECT_EQ(record, engine.run_record());
}

TEST(Engine, StartFailureCleansUpCreatedSteps) {
    EngineFixture fixture;
    Engine& engine = fixture.open(config("test.chain", "run: { ticks: 2 }\n", kJsonSource,
                                         "steps:\n" + step("a", "fx-lifecycle") +
                                             step("b", "fx-fail", "{ phase: initialize }")));
    const Error error = error_of([&] { engine.start(); });
    EXPECT_EQ(error.code(), ErrorCode::STEP_FAILED) << error.to_json();
    const json details = details_of(error);
    EXPECT_EQ(details.at("phase"), "initialize");
    EXPECT_EQ(details.at("step"), "b");
    EXPECT_FALSE(details.contains("tick"));
    EXPECT_EQ(details.at("cause").at("details").at("phase"), "initialize");
    // b failed to initialize, so it is destroyed without finalize; a is finalized first.
    EXPECT_EQ(fixture.lifecycle(),
              (std::vector<std::string>{"a:create", "a:initialize", "b:create", "b:initialize",
                                        "a:finalize", "b:destroy", "a:destroy"}));
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_TRUE(engine.finished());
    EXPECT_EQ(engine.summary().ticks_completed, 0u);
    const StatusSnapshot status = fixture.metrics.snapshot();
    const StepStatus& b = fixture.step_status(status, "b");
    EXPECT_EQ(b.state, StepState::failed);
    // The step that failed has its own last error, though nothing was invoked.
    ASSERT_TRUE(b.last_error.has_value());
    EXPECT_EQ(b.last_error->code, ErrorCode::STEP_FAILED);
    EXPECT_EQ(json::parse(b.last_error->cause_json).at("details").at("phase"), "initialize");
    EXPECT_EQ(b.invocations, 0u);
    EXPECT_FALSE(fixture.step_status(status, "a").last_error.has_value());
    EXPECT_EQ(engine.run_record().at("execution").at("status"), "failed");
}

TEST(Engine, FinalizeFailureMarksTheStep) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ phase: finalize }"));
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
    }
    // The run completed; its teardown found a problem, which the step shows (and its health).
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_FALSE(engine.summary().error.has_value());
    const StatusSnapshot status = fixture.metrics.snapshot();
    const StepStatus& a = fixture.step_status(status, "a");
    EXPECT_EQ(a.state, StepState::failed);
    EXPECT_EQ(a.succeeded, 3u);
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->code, ErrorCode::STEP_FAILED);
    EXPECT_EQ(json::parse(a.last_error->cause_json).at("details").at("phase"), "finalize");
    // The record's own details name the call, as a run failure's do.
    EXPECT_EQ(json::parse(a.last_error->details_json), json({{"phase", "finalize"}}));
    EXPECT_FALSE(status.last_error.has_value()); // the run did not fail
    EXPECT_EQ(status.health, Health::unhealthy);
    EXPECT_EQ(fixture.lifecycle(),
              (std::vector<std::string>{"a:create", "a:initialize", "a:invoke", "a:invoke",
                                        "a:invoke", "a:finalize", "a:destroy"}));
}

TEST(Engine, TimeoutMapsToStepTimeout) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-slow", "{ sleep_ms: 5000, cooperative: true }",
                                         "    timeouts: { invoke: 100ms, cancel_grace: 5s }\n"));
    engine.start();
    const auto start = Clock::now();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_LT(Clock::now() - start, std::chrono::seconds(3));
    EXPECT_EQ(error.code(), ErrorCode::STEP_TIMEOUT) << error.to_json();
    const json details = details_of(error);
    EXPECT_EQ(details.at("step"), "a");
    EXPECT_EQ(details.at("phase"), "invoke");
    EXPECT_EQ(details.at("tick"), 0);
    // The call returned within the grace, so the instance still answers: fx-slow declares
    // diagnostics, and they were asked for.
    EXPECT_EQ(details.at("diagnostics"), json({{"invocations", 1}}));
    EXPECT_EQ(details.at("cause").at("code"), 7); // fx-slow gave up with CANCELLED
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(fixture.step_status(status, "a").timed_out, 1u);
    EXPECT_EQ(status.health, Health::unhealthy);
}

TEST(Engine, UnresponsiveStepIsModuleUnresponsive) {
    // Static: the detached thread polls the gate after the engine is gone.
    static TestGate gate;
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture fixture;
    Engine& engine = fixture.open(
        single("fx-hang", "{}", "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n"), {},
        &services);
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::MODULE_UNRESPONSIVE) << error.to_json();
    EXPECT_EQ(details_of(error).at("step"), "a");
    // fx-hang declares diagnostics, but an unresponsive instance is never called again.
    ASSERT_TRUE(praenora::detail::load_manifest(praenora::test::fixture_manifest("fx-hang"))
                    .features.diagnostics);
    EXPECT_FALSE(details_of(error).contains("diagnostics"));
    EXPECT_FALSE(details_of(error).contains("cause")); // the call never returned
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_EQ(fixture.step_status(fixture.metrics.snapshot(), "a").state, StepState::unresponsive);
    fixture.engine.reset(); // the unresponsive instance is left alone

    // Release the detached thread, so it finishes before the test ends.
    gate.open();
    EXPECT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
}

TEST(Engine, StopRequestEndsAsStopped) {
    EngineFixture fixture;
    // b sleeps 5 s in invoke and 50 ms in finalize, polling for cancellation all the while.
    Engine& engine = fixture.open(config(
        "test.chain", "run: { ticks: 5 }\n", kJsonSource,
        "steps:\n" + step("a", "fx-echo") +
            step("b", "fx-slow", "{ sleep_ms: 5000, finalize_sleep_ms: 50, cooperative: true }")));
    engine.start();
    std::thread stopper([&] {
        wait_until_busy(fixture, "b");
        std::this_thread::sleep_for(milliseconds(20));
        engine.request_stop();
    });
    const auto start = Clock::now();
    const TickResult result = engine.run_tick(); // a stop is not an error
    stopper.join();
    EXPECT_LT(Clock::now() - start, std::chrono::seconds(3));

    // The tick was cut short: no outputs, and it does not count.
    EXPECT_TRUE(result.finished);
    EXPECT_EQ(result.tick, 0u);
    EXPECT_TRUE(result.outputs.empty());
    EXPECT_TRUE(engine.finished());
    EXPECT_EQ(engine.state(), WorkflowState::stopped);
    const RunSummary summary = engine.summary();
    EXPECT_EQ(summary.final_state, WorkflowState::stopped);
    EXPECT_EQ(summary.ticks_completed, 0u);
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->code, ErrorCode::RUN_STOPPED);

    // The call in flight was cancelled; the teardown then ran normally: b's finalize, which polls
    // for cancellation, was not cut short.
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(status.state, WorkflowState::stopped);
    EXPECT_EQ(status.health, Health::degraded);
    EXPECT_EQ(fixture.step_status(status, "b").cancelled, 1u);
    EXPECT_EQ(fixture.step_status(status, "b").state, StepState::destroyed);
    EXPECT_EQ(fixture.step_status(status, "a").state, StepState::destroyed);
    EXPECT_FALSE(status.last_error.has_value());
    EXPECT_EQ(engine.run_record().at("execution").at("status"), "stopped");
    EXPECT_EQ(engine.run_record().at("execution").at("error").at("name"), "RUN_STOPPED");
    EXPECT_EQ(read_file(fixture.out() / "outputs" / "result.jsonl"), ""); // nothing recorded
    EXPECT_EQ(error_of([&] { engine.run_tick(); }).code(), ErrorCode::INVALID_STATE);
}

TEST(Engine, StopBetweenTicksEndsAtTheNextTick) {
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-echo"));
    engine.start();
    engine.run_tick();
    engine.request_stop();
    // Not finished yet: the next tick winds the run down, without invoking anything, so a loop of
    // run_tick() until finished() ends the run as stopped.
    EXPECT_FALSE(engine.finished());
    EXPECT_EQ(engine.state(), WorkflowState::running);
    const TickResult result = engine.run_tick();
    EXPECT_TRUE(result.finished);
    EXPECT_TRUE(engine.finished());
    EXPECT_EQ(result.tick, 1u);
    EXPECT_TRUE(result.outputs.empty());
    EXPECT_EQ(engine.state(), WorkflowState::stopped);
    const RunSummary summary = engine.summary();
    EXPECT_EQ(summary.final_state, WorkflowState::stopped);
    EXPECT_EQ(summary.ticks_completed, 1u);
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->code, ErrorCode::RUN_STOPPED);
    EXPECT_EQ(fixture.step_status(fixture.metrics.snapshot(), "a").invocations, 1u);
}

TEST(Engine, ShutdownBeforeTheEndStopsTheRun) {
    EngineFixture fixture;
    Engine& engine =
        fixture.open(config("test.chain", "run: { ticks: 5 }\n", kJsonSource,
                            "steps:\n" + step("a", "fx-lifecycle") + step("b", "fx-lifecycle")));
    engine.start();
    engine.run_tick();
    engine.shutdown();
    EXPECT_EQ(engine.state(), WorkflowState::stopped);
    const RunSummary summary = engine.summary();
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->code, ErrorCode::RUN_STOPPED);
    EXPECT_EQ(fixture.lifecycle(),
              (std::vector<std::string>{"a:create", "a:initialize", "b:create", "b:initialize",
                                        "a:invoke", "b:invoke", "b:finalize", "a:finalize",
                                        "b:destroy", "a:destroy"}));
    engine.shutdown(); // idempotent
    EXPECT_EQ(engine.state(), WorkflowState::stopped);
    EXPECT_EQ(fixture.lifecycle().size(), 10u);

    // An engine that never started has nothing to shut down.
    EngineFixture idle;
    Engine& unused = idle.open(single("fx-lifecycle"));
    unused.shutdown();
    EXPECT_EQ(unused.state(), WorkflowState::created);
    EXPECT_TRUE(idle.lifecycle().empty());
    EXPECT_FALSE(fs::exists(idle.out() / "run-record.json"));
}

TEST(Engine, WritesRunRecordOutputsAndTrace) {
    EngineFixture fixture;
    WorkflowOptions options;
    options.seed = 99;
    Engine& engine = fixture.open(single("fx-echo"), options);
    engine.start();

    // The run record is written when the run starts.
    const json started = json::parse(read_file(fixture.out() / "run-record.json"));
    EXPECT_TRUE(schema_of("run-record").validate(started).empty()) << started.dump(2);
    EXPECT_EQ(started.at("execution").at("status"), "running");
    EXPECT_FALSE(started.at("execution").contains("final_status"));
    EXPECT_TRUE(started.at("execution").at("finished_at").is_null());
    EXPECT_EQ(started.at("fingerprint"), engine.fingerprint());

    while (!engine.finished()) {
        engine.run_tick();
    }
    const json record = json::parse(read_file(fixture.out() / "run-record.json"));
    EXPECT_TRUE(schema_of("run-record").validate(record).empty()) << record.dump(2);
    EXPECT_EQ(record, engine.run_record());
    EXPECT_EQ(record.at("fingerprint"), engine.fingerprint());
    EXPECT_EQ(record.at("fingerprint"),
              praenora::detail::sha256_hex(
                  praenora::detail::canonical_json(record.at("reproducibility"))));
    const json& execution = record.at("execution");
    EXPECT_EQ(execution.at("status"), "completed");
    EXPECT_EQ(execution.at("ticks_completed"), 3);
    EXPECT_TRUE(execution.at("error").is_null());
    EXPECT_EQ(execution.at("overrides"), json({{"seed", 99}}));
    EXPECT_EQ(execution.at("validation"), "strict");
    EXPECT_EQ(execution.at("final_status").at("workflow").at("state"), "completed");
    EXPECT_EQ(record.dump().find("hostname"), std::string::npos);

    // outputs/result.jsonl: one canonical envelope per line, as the run record describes it.
    const std::string outputs = read_file(fixture.out() / "outputs" / "result.jsonl");
    const json& file = execution.at("outputs").at("result");
    EXPECT_EQ(file.at("file"), "outputs/result.jsonl");
    EXPECT_EQ(file.at("messages"), 3);
    EXPECT_EQ(file.at("sha256"), praenora::detail::sha256_hex(outputs));
    std::istringstream lines(outputs);
    std::uint64_t tick = 0;
    for (std::string line; std::getline(lines, line); ++tick) {
        const json envelope = json::parse(line);
        EXPECT_EQ(line, praenora::detail::canonical_json(envelope));
        EXPECT_EQ(envelope.at("tick"), tick);
    }
    EXPECT_EQ(tick, 3u);
    EXPECT_EQ(outputs.find('\r'), std::string::npos);

    // trace/messages.jsonl: every envelope into and out of a step.
    const std::string trace_text = read_file(fixture.out() / "trace" / "messages.jsonl");
    const auto trace = json_lines(fixture.out() / "trace" / "messages.jsonl");
    ASSERT_EQ(trace.size(), 6u);
    EXPECT_EQ(trace[0].at("direction"), "in");
    EXPECT_EQ(trace[0].at("port"), "in");
    EXPECT_EQ(trace[0].at("envelope").at("source"), "inputs.source");
    EXPECT_EQ(trace[1].at("direction"), "out");
    EXPECT_EQ(trace[1].at("port"), "out");
    EXPECT_EQ(trace[1].at("step"), "a");
    EXPECT_EQ(execution.at("trace"), json({{"file", "trace/messages.jsonl"},
                                           {"messages", 6},
                                           {"sha256", praenora::detail::sha256_hex(trace_text)}}));
}

TEST(Engine, RunsAreByteIdentical) {
    std::string outputs[2], traces[2], fingerprints[2];
    for (int run = 0; run < 2; ++run) {
        EngineFixture fixture;
        Engine& engine =
            fixture.open(config("test.chain", "run: { ticks: 4, seed: 11 }\n", kJsonSource,
                                "steps:\n" + step("a", "fx-echo") + step("b", "fx-echo")));
        engine.start();
        while (!engine.finished()) {
            engine.run_tick();
        }
        outputs[run] = read_file(fixture.out() / "outputs" / "result.jsonl");
        traces[run] = read_file(fixture.out() / "trace" / "messages.jsonl");
        fingerprints[run] = engine.fingerprint();
    }
    EXPECT_FALSE(outputs[0].empty());
    EXPECT_EQ(outputs[0], outputs[1]);
    EXPECT_EQ(traces[0], traces[1]);
    EXPECT_EQ(fingerprints[0], fingerprints[1]);
}

TEST(Engine, QueriesDuringRunAreSafe) {
    // The query methods may be called from any thread while the run goes on (run them under the
    // ThreadSanitizer preset to check for races).
    EngineFixture fixture;
    Engine& engine = fixture.open(
        config("test.chain", "run: { ticks: 30 }\n", kJsonSource,
               "steps:\n" + step("a", "fx-echo") + step("b", "fx-slow", "{ sleep_ms: 1 }")));
    std::atomic<bool> done{false};
    std::uint64_t queries = 0;
    bool monotonic = true;
    std::thread reader([&] {
        std::uint64_t last = 0;
        while (!done.load()) {
            const RunSummary summary = engine.summary();
            monotonic = monotonic && summary.ticks_completed >= last;
            last = summary.ticks_completed;
            static_cast<void>(engine.latest_outputs_json());
            static_cast<void>(engine.run_record());
            static_cast<void>(engine.finished());
            static_cast<void>(engine.state());
            static_cast<void>(fixture.metrics.snapshot().to_json());
            ++queries;
        }
    });
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
    }
    done.store(true);
    reader.join();
    EXPECT_GT(queries, 0u);
    EXPECT_TRUE(monotonic);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_EQ(engine.summary().ticks_completed, 30u);
}

TEST(Engine, StoppingOnlyOnStopOrFailure) {
    // The workflow states the engine goes through, as its state-change callback sees them. A run
    // that completes never passes through `stopping`; one that fails or is stopped does.
    const auto states_of = [](const std::string& yaml, bool stop_after_first_tick) {
        EngineFixture fixture;
        write_text_file(fixture.dir.path() / "source.json", "{}");
        auto validated = praenora::test::validate_text(fixture.dir.path(), yaml);
        if (!validated.workflow) {
            ADD_FAILURE() << validated.report.to_text();
            return std::vector<WorkflowState>{};
        }
        std::vector<WorkflowState> states;
        Engine* engine = nullptr;
        EngineSettings settings;
        settings.metrics = &fixture.metrics;
        settings.on_state_change = [&] {
            states.push_back(engine->state());
            EXPECT_EQ(fixture.metrics.snapshot().state, engine->state());
        };
        Engine owned(std::move(*validated.workflow), settings);
        engine = &owned;
        try {
            owned.start();
            while (!owned.finished()) {
                owned.run_tick();
                if (stop_after_first_tick) {
                    owned.request_stop();
                }
            }
            owned.shutdown();
        } catch (const Error&) {
        }
        return states;
    };
    using S = WorkflowState;
    EXPECT_EQ(states_of(single("fx-echo"), false),
              (std::vector<S>{S::starting, S::ready, S::running, S::completed}));
    EXPECT_EQ(states_of(single("fx-fail", "{ at_invocation: 2 }"), false),
              (std::vector<S>{S::starting, S::ready, S::running, S::stopping, S::failed}));
    EXPECT_EQ(states_of(single("fx-echo"), true),
              (std::vector<S>{S::starting, S::ready, S::running, S::stopping, S::stopped}));
}

TEST(Engine, LibraryChangedAfterValidationIsRefused) {
    EngineFixture fixture;
    write_text_file(fixture.dir.path() / "source.json", "{}");
    auto validated = praenora::test::validate_text(fixture.dir.path(), single("fx-lifecycle"));
    ASSERT_TRUE(validated.workflow) << validated.report.to_text();
    // As if the library file had been replaced between validation and loading.
    validated.workflow->steps.at(0).library_sha256 = std::string(64, 'a');
    // The loader's own check with validation's digest, before the library opens: the one a
    // module host makes too.
    std::string expected;
    try {
        static_cast<void>(praenora::detail::LoadedModule::load(
            *validated.workflow->steps.at(0).manifest, nullptr, std::string(64, 'a')));
    } catch (const Error& refused) {
        expected = refused.what();
    }
    ASSERT_FALSE(expected.empty());
    EngineSettings settings;
    settings.logs = &fixture.logs.hub();
    settings.metrics = &fixture.metrics;
    Engine engine(std::move(*validated.workflow), settings);
    const Error error = error_of([&] { engine.start(); });
    EXPECT_EQ(error.code(), ErrorCode::LIBRARY_DIGEST_MISMATCH) << error.to_json();
    EXPECT_EQ(error.what(), expected);
    EXPECT_NE(expected.find("changed after validation"), std::string::npos) << expected;
    EXPECT_EQ(error.location().pointer, "/library/path");
    EXPECT_EQ(details_of(error).at("phase"), "load");
    EXPECT_EQ(details_of(error).at("step"), "a");
    EXPECT_TRUE(fixture.lifecycle().empty()); // nothing of the module ran
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    const StatusSnapshot status = fixture.metrics.snapshot();
    const StepStatus& a = fixture.step_status(status, "a");
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->code, ErrorCode::LIBRARY_DIGEST_MISMATCH);
}

TEST(Engine, LongMalformedOutputShowsItsFirst200Bytes) {
    EngineFixture fixture;
    Engine& engine =
        fixture.open(single("fx-fail", "{ mode: malformed_json, malformed_bytes: 1000 }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::OUTPUT_INVALID) << error.to_json();
    // fx-fail returned 1000 bytes: {"outputs":{"out":{"data":" followed by x characters.
    const std::string expected =
        std::string(R"({"outputs":{"out":{"data":")") + std::string(200 - 27, 'x');
    EXPECT_EQ(details_of(error).at("raw_prefix"), expected);
}

TEST(Engine, OversizedDiagnosticsAreCut) {
    // Diagnostics larger than 64 KiB are not embedded whole in the error: a marker object says how
    // large they were and keeps their first 64 KiB as text.
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-fail", "{ diagnostics_bytes: 100000 }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::STEP_FAILED) << error.what();
    const json diagnostics = details_of(error).at("diagnostics");
    EXPECT_EQ(diagnostics.at("truncated"), true);
    EXPECT_EQ(diagnostics.at("bytes"), 100000);
    const std::string text = diagnostics.at("text").get<std::string>();
    EXPECT_EQ(text.size(), 65536u);
    EXPECT_EQ(text.rfind("{\"invocations\":1,\"padding\":\"xxx", 0), 0u);
    EXPECT_LT(error.details_json().size(), 70000u);
}

TEST(Engine, OptionalOutputLeftOutIsNotRecorded) {
    // test.quiet: the output of step a is optional. fx-fail leaves it out of its second result,
    // which carries a diagnostics object instead.
    EngineFixture fixture;
    Engine& engine = fixture.open(
        config("test.quiet", "run: { ticks: 3 }\n", kJsonSource,
               "steps:\n" + step("a", "fx-fail", "{ mode: no_outputs, at_invocation: 2 }")));
    engine.start();
    std::vector<TickResult> results;
    while (!engine.finished()) {
        results.push_back(engine.run_tick());
    }
    ASSERT_EQ(results.size(), 3u);
    EXPECT_EQ(results[0].outputs, std::vector<std::string>{"result"});
    EXPECT_TRUE(results[1].outputs.empty());
    EXPECT_EQ(results[2].outputs, std::vector<std::string>{"result"});
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_EQ(fixture.step_status(fixture.metrics.snapshot(), "a").succeeded, 3u);

    // Only the outputs produced are recorded.
    const auto recorded = json_lines(fixture.out() / "outputs" / "result.jsonl");
    ASSERT_EQ(recorded.size(), 2u);
    EXPECT_EQ(recorded[0].at("tick"), 0);
    EXPECT_EQ(recorded[1].at("tick"), 2);
    const json record = engine.run_record();
    const json& execution = record.at("execution");
    EXPECT_EQ(execution.at("outputs").at("result").at("messages"), 2);

    // The trace keeps the diagnostics of the result without outputs, in a record of its own.
    std::vector<json> tick_one;
    for (const json& line : json_lines(fixture.out() / "trace" / "messages.jsonl")) {
        if (line.at("tick") == 1) {
            tick_one.push_back(line);
        }
    }
    ASSERT_EQ(tick_one.size(), 2u);
    EXPECT_EQ(tick_one[0].at("direction"), "in");
    EXPECT_EQ(tick_one[1], json({{"tick", 1},
                                 {"step", "a"},
                                 {"direction", "out"},
                                 {"port", nullptr},
                                 {"envelope", nullptr},
                                 {"diagnostics", {{"invocations", 2}}}}));
    EXPECT_EQ(execution.at("trace").at("messages"), 5); // envelopes: 3 in, 2 out
}

TEST(Engine, UnresponsiveInstanceKeepsItsLibraryToItself) {
    // fx-hang allows no concurrent calls into its instances (concurrency "module"). Once one of
    // them is unresponsive, the module's code may still be running in it, so the teardown calls
    // no other instance of that library either: they are left as they are, never finalized or
    // destroyed, and a warning says so.
    static TestGate gate; // static: the detached thread polls it after the engine is gone
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture fixture;
    Engine& engine =
        fixture.open(config("test.chain", "run: { ticks: 2 }\n", kJsonSource,
                            "steps:\n" +
                                step("a", "fx-hang", "{}",
                                     "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n") +
                                step("b", "fx-hang")),
                     {}, &services);
    engine.start();
    EXPECT_EQ(error_of([&] { engine.run_tick(); }).code(), ErrorCode::MODULE_UNRESPONSIVE);
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(fixture.step_status(status, "a").state, StepState::unresponsive);
    EXPECT_EQ(fixture.step_status(status, "b").state, StepState::ready); // never finalized
    const auto skipped = skipped_in_teardown(fixture);
    ASSERT_EQ(skipped.size(), 1u);
    ASSERT_EQ(skipped.count("b"), 1u);
    EXPECT_TRUE(contains(skipped.at("b"), "is neither finalized nor destroyed")) << skipped.at("b");
    EXPECT_TRUE(contains(skipped.at("b"), "invoke by step 'a' of workflow test.chain@0.1.0"))
        << skipped.at("b");
    fixture.engine.reset();

    // Release the detached thread, so it finishes before the test ends.
    gate.open();
    EXPECT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
}

TEST(Engine, LaterRunRefusesALibraryWithAnAbandonedCall) {
    // A run abandons a call into fx-hang (concurrency "module"), which may still be running: a
    // later run in the process that uses fx-hang fails as it loads it, with MODULE_UNRESPONSIVE
    // naming the abandoned call, until that call returns.
    static TestGate gate; // static: the detached thread polls it after the engines are gone
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture first;
    Engine& abandoning =
        first.open(single("fx-hang", "{}", "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n"),
                   {}, &services);
    abandoning.start();
    EXPECT_EQ(error_of([&] { abandoning.run_tick(); }).code(), ErrorCode::MODULE_UNRESPONSIVE);
    first.engine.reset();

    EngineFixture second;
    Engine& refused = second.open(single("fx-hang", "{ hang: none }"), {}, &services);
    const Error error = error_of([&] { refused.start(); });
    EXPECT_EQ(error.code(), ErrorCode::MODULE_UNRESPONSIVE) << error.to_json();
    EXPECT_TRUE(contains(error.what(), "invoke by step 'a' of workflow test.single@0.1.0"))
        << error.what();
    const json details = details_of(error);
    EXPECT_EQ(details.at("phase"), "load");
    EXPECT_EQ(details.at("abandoned_call"),
              json({{"module", "fx-hang@0.1.0"},
                    {"call", "invoke"},
                    {"by", "step 'a' of workflow test.single@0.1.0"}}));
    EXPECT_EQ(refused.state(), WorkflowState::failed);
    EXPECT_EQ(error.location().pointer, "/library/path");
    second.engine.reset();

    gate.open(); // the abandoned call returns, and the library is usable again
    ASSERT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
    EngineFixture third;
    Engine& later = third.open(single("fx-hang", "{ hang: none }"), {}, &services);
    later.start();
    for (int tick = 0; tick < 3; ++tick) {
        later.run_tick();
    }
    EXPECT_EQ(later.state(), WorkflowState::completed);
}

TEST(Engine, RunStopsCallingALibraryThatAnotherRunAbandoned) {
    // Two runs in one process use fx-hang. The first is between ticks when the second abandons a
    // call into it: the first run's next invoke is refused without calling the module
    // (MODULE_UNRESPONSIVE, naming the other run's call), and its teardown keeps its instance as
    // it is instead of finalizing it.
    static TestGate gate; // static: the detached thread polls it after the engines are gone
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture first;
    Engine& running = first.open(single("fx-hang", "{ hang: none }"), {}, &services);
    running.start();
    running.run_tick();

    EngineFixture second;
    Engine& abandoning =
        second.open(config("test.chain", "run: { ticks: 1 }\n", kJsonSource,
                           "steps:\n" +
                               step("a", "fx-hang", "{}",
                                    "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n") +
                               step("b", "fx-echo")),
                    {}, &services);
    abandoning.start();
    EXPECT_EQ(error_of([&] { abandoning.run_tick(); }).code(), ErrorCode::MODULE_UNRESPONSIVE);
    second.engine.reset();

    const Error error = error_of([&] { running.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::MODULE_UNRESPONSIVE) << error.to_json();
    EXPECT_TRUE(contains(error.what(), "step 'a' (module fx-hang@0.1.0): invoke was refused"))
        << error.what();
    EXPECT_TRUE(contains(error.what(), "invoke by step 'a' of workflow test.chain@0.1.0"))
        << error.what();
    const json details = details_of(error);
    EXPECT_EQ(details.at("abandoned_call").at("by"), "step 'a' of workflow test.chain@0.1.0");
    EXPECT_EQ(details.at("phase"), "invoke");
    EXPECT_FALSE(details.contains("cause")); // the module was not called
    EXPECT_EQ(running.state(), WorkflowState::failed);
    const StatusSnapshot status = first.metrics.snapshot();
    const StepStatus& a = first.step_status(status, "a");
    EXPECT_EQ(a.state, StepState::failed);
    // The refused invoke never reached the module: it is the step's last error, not an invocation.
    EXPECT_EQ(a.invocations, 1u);
    EXPECT_EQ(a.succeeded, 1u);
    EXPECT_EQ(a.failed, 0u);
    EXPECT_EQ(a.min_duration_ns, a.last_duration_ns);
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->code, ErrorCode::MODULE_UNRESPONSIVE);
    // Refused twice: the invoke, then the teardown's finalize (the failure asks for no
    // diagnostics, and a step whose finalize is refused is not destroyed).
    int refusals = 0;
    for (const json& event : first.logs.events()) {
        const json& attributes = event.at("attributes");
        if (attributes.value("praenora.event", std::string()) == "library.refused" &&
            attributes.value("praenora.step", std::string()) == "a") {
            ++refusals;
        }
    }
    EXPECT_EQ(refusals, 2);
    const auto skipped = skipped_in_teardown(first);
    ASSERT_EQ(skipped.count("a"), 1u);
    EXPECT_TRUE(contains(skipped.at("a"), "is neither finalized nor destroyed")) << skipped.at("a");
    EXPECT_TRUE(contains(skipped.at("a"), "invoke by step 'a' of workflow test.chain@0.1.0"))
        << skipped.at("a");
    first.engine.reset();

    gate.open();
    EXPECT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
}

TEST(Engine, StopEndsARunsWaitForItsLibrary) {
    // Run a's invoke is in fx-hang, blocked at the closed test.gate; run b's invoke waits for its
    // turn. A stop ends b's wait without calling the module: b ends stopped, no invocation is
    // counted, and its teardown (which no stop shortens) finalizes and destroys b's instance once
    // a's call has returned.
    static TestGate gate;
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture first, second;
    Engine& blocking = first.open(single("fx-hang"), {}, &services);
    Engine& waiting = second.open(single("fx-hang", "{ hang: none }"), {}, &services);
    blocking.start();
    waiting.start();
    const auto library = praenora::test::load_fixture_module("fx-hang");

    // What a thread's run_tick() threw, if anything: it fails the test instead of ending the
    // process.
    std::exception_ptr a_threw, b_threw;
    std::thread a([&blocking, &a_threw] {
        try {
            blocking.run_tick();
        } catch (...) {
            a_threw = std::current_exception();
        }
    });
    std::thread b;
    struct Join {
        TestGate& gate;
        std::thread& a;
        std::thread& b;
        ~Join() {
            gate.open();
            for (std::thread* thread : {&a, &b}) {
                if (thread->joinable()) {
                    thread->join();
                }
            }
        }
    } join{gate, a, b};
    ASSERT_TRUE(wait_for([] { return gate.polled() > 0; })); // a's call is in the module
    b = std::thread([&waiting, &b_threw] {
        try {
            waiting.run_tick();
        } catch (...) {
            b_threw = std::current_exception();
        }
    });
    ASSERT_TRUE(wait_for([&library] { return library->gate().waiting() == 1; }));
    waiting.request_stop();
    EXPECT_TRUE(wait_for([&waiting] { return waiting.state() == WorkflowState::stopping; }));
    EXPECT_EQ(gate.seen_open(), 0); // a's call is still blocked
    gate.open();
    b.join();
    a.join();
    EXPECT_FALSE(a_threw);
    EXPECT_FALSE(b_threw);

    EXPECT_EQ(waiting.state(), WorkflowState::stopped);
    const StatusSnapshot status = second.metrics.snapshot();
    const StepStatus& step = second.step_status(status, "a");
    EXPECT_EQ(step.invocations, 0u);
    EXPECT_EQ(step.state, StepState::destroyed);
    EXPECT_TRUE(skipped_in_teardown(second).empty());
    EXPECT_EQ(first.step_status(first.metrics.snapshot(), "a").succeeded, 1u);
}

TEST(Engine, LibraryIsCalledAsUsualOnceTheAbandonedCallReturns) {
    // Run a is started when run b abandons a call into fx-hang. Once that call returns, a's ticks
    // and its teardown call the library as usual: nothing is refused or kept.
    static TestGate gate;
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture first;
    Engine& running = first.open(single("fx-hang", "{ hang: none }"), {}, &services);
    running.start();

    EngineFixture second;
    Engine& abandoning =
        second.open(single("fx-hang", "{}", "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n"),
                    {}, &services);
    abandoning.start();
    EXPECT_EQ(error_of([&] { abandoning.run_tick(); }).code(), ErrorCode::MODULE_UNRESPONSIVE);
    second.engine.reset();
    gate.open();
    ASSERT_TRUE(praenora::test::wait_until_loadable("fx-hang"));

    for (int tick = 0; tick < 3; ++tick) {
        running.run_tick();
    }
    EXPECT_EQ(running.state(), WorkflowState::completed);
    const StatusSnapshot status = first.metrics.snapshot();
    const StepStatus& step = first.step_status(status, "a");
    EXPECT_EQ(step.succeeded, 3u);
    EXPECT_EQ(step.state, StepState::destroyed);
    EXPECT_TRUE(skipped_in_teardown(first).empty());
}

TEST(Engine, IndependentInstancesServeOtherRunsBesideAnAbandonedCall) {
    // fx-slow's instances are independent (concurrency "instance"): a call that one run abandons
    // keeps no other run from loading the library and calling it.
    EngineFixture first;
    Engine& abandoning = first.open(single("fx-slow", "{ sleep_ms: 2000, cooperative: false }",
                                           "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n"));
    abandoning.start();
    EXPECT_EQ(error_of([&] { abandoning.run_tick(); }).code(), ErrorCode::MODULE_UNRESPONSIVE);
    first.engine.reset();

    EngineFixture second;
    Engine& other = second.open(single("fx-slow", "{ sleep_ms: 0 }"));
    other.start();
    for (int tick = 0; tick < 3; ++tick) {
        other.run_tick();
    }
    EXPECT_EQ(other.state(), WorkflowState::completed);
    // The abandoned call was still running all along: it still holds its lease, for which an
    // exclusive call (a self_test()) would be refused.
    using praenora::detail::LibraryGate;
    const auto library = praenora::test::load_fixture_module("fx-slow");
    EXPECT_TRUE(library->gate().refusal(LibraryGate::Access::exclusive).has_value());

    // Let the abandoned call end before the test does.
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (library->gate().refusal(LibraryGate::Access::exclusive).has_value() &&
           Clock::now() < deadline) {
        std::this_thread::sleep_for(milliseconds(1));
    }
    EXPECT_FALSE(library->gate().refusal(LibraryGate::Access::exclusive).has_value());
}

TEST(Engine, InstanceConcurrencyTearsDownOtherInstances) {
    // fx-slow's instances are independent (concurrency "instance"): with one unresponsive, the
    // others are finalized and destroyed as usual.
    EngineFixture fixture;
    Engine& engine =
        fixture.open(config("test.chain", "run: { ticks: 2 }\n", kJsonSource,
                            "steps:\n" +
                                step("a", "fx-slow", "{ sleep_ms: 300, cooperative: false }",
                                     "    timeouts: { invoke: 50ms, cancel_grace: 50ms }\n") +
                                step("b", "fx-slow")));
    const auto start = Clock::now();
    engine.start();
    EXPECT_EQ(error_of([&] { engine.run_tick(); }).code(), ErrorCode::MODULE_UNRESPONSIVE);
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(fixture.step_status(status, "a").state, StepState::unresponsive);
    EXPECT_EQ(fixture.step_status(status, "b").state, StepState::destroyed);
    for (const json& event : fixture.logs.events()) {
        EXPECT_NE(event.at("attributes").value("praenora.event", std::string()),
                  "teardown.skipped");
    }
    // Let the abandoned call end before the test does.
    std::this_thread::sleep_until(start + milliseconds(500));
}

TEST(Engine, TeardownReleasesSiblingsAlreadyDestroyed) {
    // b is destroyed first (the last created goes first); then a's destroy hangs and a becomes
    // unresponsive. b needs no holding back: a destroyed instance is never called again. It is
    // released as usual, and nothing is reported as skipped. a's lifecycle timeout bounds its
    // create, initialize and finalize too, which must return within it on a loaded machine.
    static TestGate gate; // static: the detached thread polls it after the engine is gone
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture fixture;
    Engine& engine =
        fixture.open(config("test.chain", "run: { ticks: 1 }\n", kJsonSource,
                            "steps:\n" +
                                step("a", "fx-hang", "{ hang: destroy }",
                                     "    timeouts: { lifecycle: 500ms, cancel_grace: 50ms }\n") +
                                step("b", "fx-hang", "{ hang: none }")),
                     {}, &services);
    engine.start();
    EXPECT_TRUE(engine.run_tick().finished); // the only tick; then the teardown
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(fixture.step_status(status, "a").state, StepState::unresponsive);
    EXPECT_EQ(fixture.step_status(status, "b").state, StepState::destroyed);
    EXPECT_TRUE(skipped_in_teardown(fixture).empty());
    fixture.engine.reset();

    // Release the detached thread, so it finishes before the test ends.
    gate.open();
    EXPECT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
}

TEST(Engine, TeardownSkipWarningSaysWhatWasLeftUndone) {
    // b is finalized first; then a's finalize hangs and a becomes unresponsive. b, already
    // finalized, is not destroyed, and the warning says so. a's lifecycle timeout bounds its create
    // and initialize too, which must return within it on a loaded machine.
    static TestGate gate; // static: the detached thread polls it after the engine is gone
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture fixture;
    Engine& engine =
        fixture.open(config("test.chain", "run: { ticks: 1 }\n", kJsonSource,
                            "steps:\n" +
                                step("a", "fx-hang", "{ hang: finalize }",
                                     "    timeouts: { lifecycle: 500ms, cancel_grace: 50ms }\n") +
                                step("b", "fx-hang", "{ hang: none }")),
                     {}, &services);
    engine.start();
    EXPECT_TRUE(engine.run_tick().finished);
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_EQ(fixture.step_status(status, "a").state, StepState::unresponsive);
    EXPECT_EQ(fixture.step_status(status, "b").state, StepState::finalized);
    const auto skipped = skipped_in_teardown(fixture);
    ASSERT_EQ(skipped.size(), 1u);
    ASSERT_EQ(skipped.count("b"), 1u);
    EXPECT_TRUE(contains(skipped.at("b"), "is finalized but not destroyed")) << skipped.at("b");
    EXPECT_FALSE(contains(skipped.at("b"), "neither")) << skipped.at("b");
    // a's finalize is its last error, which names the call.
    const auto& a_error = fixture.step_status(status, "a").last_error;
    ASSERT_TRUE(a_error.has_value());
    EXPECT_EQ(a_error->code, ErrorCode::MODULE_UNRESPONSIVE);
    EXPECT_EQ(json::parse(a_error->details_json), json({{"phase", "finalize"}}));
    fixture.engine.reset();

    gate.open();
    EXPECT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
}

TEST(Engine, ADestroyThatNeverReturnsIsItsStepsLastError) {
    // a's destroy does not return within its deadline and grace. The run still completes, and a
    // is unresponsive: like a finalize that never returns, the destroy is a's last error
    // (MODULE_UNRESPONSIVE, naming the call), in the status and the run record, and a warning. a's
    // lifecycle timeout bounds its create, initialize and finalize too, which must return within
    // it on a loaded machine.
    static TestGate gate; // static: the detached thread polls it after the engine is gone
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture fixture;
    Engine& engine =
        fixture.open(single("fx-hang", "{ hang: destroy }",
                            "    timeouts: { lifecycle: 500ms, cancel_grace: 50ms }\n"),
                     {}, &services);
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
    }
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_FALSE(engine.summary().error.has_value());
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_FALSE(status.last_error.has_value()); // the run did not fail
    EXPECT_EQ(status.health, Health::unhealthy);
    const StepStatus& a = fixture.step_status(status, "a");
    EXPECT_EQ(a.state, StepState::unresponsive);
    EXPECT_EQ(a.succeeded, 3u);
    ASSERT_TRUE(a.last_error.has_value());
    EXPECT_EQ(a.last_error->code, ErrorCode::MODULE_UNRESPONSIVE);
    const std::string& message = a.last_error->message;
    EXPECT_TRUE(contains(message, "step 'a' (module fx-hang@0.1.0): destroy did not return "
                                  "within its timeout of 500ms and the cancellation grace of 50ms"))
        << message;
    EXPECT_TRUE(contains(message, "the instance is abandoned")) << message;
    EXPECT_EQ(json::parse(a.last_error->details_json), json({{"phase", "destroy"}}));
    EXPECT_TRUE(a.last_error->cause_json.empty()); // the call never returned

    // One warning, which says what the last error says; a's finalize went as usual.
    std::vector<std::string> warnings;
    for (const json& event : fixture.logs.events()) {
        const json& attributes = event.at("attributes");
        EXPECT_NE(attributes.value("praenora.event", std::string()), "teardown.finalize_failed")
            << event.dump();
        if (attributes.value("praenora.event", std::string()) == "teardown.destroy_failed") {
            EXPECT_EQ(event.at("severity_text"), "WARN") << event.dump();
            EXPECT_EQ(attributes.value("praenora.step", std::string()), "a") << event.dump();
            warnings.push_back(event.value("body", std::string()));
        }
    }
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_EQ(warnings.front(), message);
    EXPECT_TRUE(skipped_in_teardown(fixture).empty());

    // The run record's final status names it too.
    const json record = json::parse(read_file(fixture.out() / "run-record.json"));
    EXPECT_TRUE(schema_of("run-record").validate(record).empty()) << record.dump(2);
    EXPECT_EQ(record.at("execution").at("status"), "completed");
    const json& recorded = record.at("execution").at("final_status").at("steps").at(0);
    EXPECT_EQ(recorded.at("step"), "a");
    EXPECT_EQ(recorded.at("state"), "unresponsive");
    EXPECT_EQ(recorded.at("last_error").at("name"), "MODULE_UNRESPONSIVE");
    EXPECT_EQ(recorded.at("last_error").at("message"), message);
    EXPECT_EQ(recorded.at("last_error").at("details"), json({{"phase", "destroy"}}));
    EXPECT_EQ(recorded.at("last_error").at("cause"), nullptr);
    fixture.engine.reset(); // the unresponsive instance is left alone

    // Release the detached thread, so it finishes before the test ends.
    gate.open();
    EXPECT_TRUE(praenora::test::wait_until_loadable("fx-hang"));
}

TEST(Engine, ADestroyThatReturnsWithinTheGraceLeavesOnlyItsWarning) {
    // a's destroy returns after its deadline but within the cancellation grace: a helper opens the
    // gate once the deadline's warning is logged. The instance is gone, so a is destroyed. Unlike
    // a late finalize (STEP_TIMEOUT), the late destroy sets no last error and the run stays
    // healthy: only the warning call.deadline says it was late.
    static TestGate gate; // static: should the call outlive its grace, its thread polls it later
    gate.close();
    ServiceRegistry services;
    services.add("test.gate", 0, gate.table());
    EngineFixture fixture;
    Engine& engine = fixture.open(single("fx-hang", "{ hang: destroy }",
                                         "    timeouts: { lifecycle: 500ms, cancel_grace: 10s }\n"),
                                  {}, &services);
    const auto destroy_is_late = [&fixture] {
        for (const json& event : fixture.logs.events()) {
            if (event.at("attributes").value("praenora.event", std::string()) == "call.deadline" &&
                contains(event.value("body", std::string()), "destroy did not return")) {
                return true;
            }
        }
        return false;
    };
    std::atomic<bool> run_over{false};
    std::thread opener([&destroy_is_late, &run_over] {
        // a's destroy has begun once fx-hang asks for the gate; only then does the wait for its
        // deadline's warning start, so a slow run before it does not count against that wait.
        while (gate.polled() == 0 && !run_over.load()) {
            std::this_thread::sleep_for(milliseconds(1));
        }
        EXPECT_TRUE(wait_for(destroy_is_late));
        gate.open();
    });
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
    }
    run_over.store(true);
    opener.join();
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_FALSE(status.last_error.has_value());
    EXPECT_EQ(status.health, Health::healthy);
    const StepStatus& a = fixture.step_status(status, "a");
    EXPECT_EQ(a.state, StepState::destroyed);
    EXPECT_FALSE(a.last_error.has_value()) << a.last_error->message;
    std::size_t deadlines = 0;
    for (const json& event : fixture.logs.events()) {
        const std::string name = event.at("attributes").value("praenora.event", std::string());
        EXPECT_NE(name, "teardown.finalize_failed") << event.dump();
        EXPECT_NE(name, "teardown.destroy_failed") << event.dump();
        EXPECT_NE(name, "instance.unresponsive") << event.dump();
        if (name == "call.deadline") {
            ++deadlines;
        }
    }
    EXPECT_EQ(deadlines, 1u);
    const json record = json::parse(read_file(fixture.out() / "run-record.json"));
    const json& recorded = record.at("execution").at("final_status").at("steps").at(0);
    EXPECT_EQ(recorded.at("state"), "destroyed");
    EXPECT_EQ(recorded.at("last_error"), nullptr);
}

TEST(Engine, ExistingRunRecordIsNotOverwritten) {
    EngineFixture fixture;
    write_text_file(fixture.out() / "run-record.json", "{\"earlier\": true}\n");
    Engine& engine = fixture.open(single("fx-lifecycle"));
    const Error error = error_of([&] { engine.start(); });
    EXPECT_EQ(error.code(), ErrorCode::IO_ERROR) << error.to_json();
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    // Nothing ran and the earlier record is untouched.
    EXPECT_TRUE(fixture.lifecycle().empty());
    EXPECT_EQ(read_file(fixture.out() / "run-record.json"), "{\"earlier\": true}\n");
    // The error is located at that file, and so is the run's error record.
    EXPECT_TRUE(contains(error.location().file, "run-record.json")) << error.to_json();
    const RunSummary summary = engine.summary();
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->location.file, error.location().file);
    const json status = json::parse(fixture.metrics.snapshot().to_json());
    EXPECT_EQ(status.at("workflow").at("last_error").at("location"),
              json({{"file", error.location().file}}));
    EXPECT_EQ(status.at("workflow").at("last_error").at("details"), nullptr);
}

// The create document gives each step its directories (fx-files reports them with
// report_directories, which only the tests that look at them set): the base is the configuration
// file's directory, the work root is work/ in the output directory, and the step's work directory
// is in it, made before the step was created. All are absolute and lexically normal.
TEST(Engine, CreateDocumentGivesTheDirectories) {
    EngineFixture fixture;
    Engine& engine = fixture.open(config("test.single", "run: { ticks: 1 }\n", kJsonSource,
                                         "steps:\n" +
                                             step("a", "fx-files", "{ report_directories: true }"),
                                         "outputs: { directory: out }\n"));
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const std::vector<json> lines = json_lines(fixture.out() / "outputs" / "result.jsonl");
    ASSERT_EQ(lines.size(), 1u);
    const fs::path dir = fixture.dir.path().lexically_normal();
    EXPECT_EQ(lines.front().at("data").at("directories"),
              json({{"base", path_to_utf8(dir)},
                    {"work", path_to_utf8(dir / "out" / "work" / "a")},
                    {"work_root", path_to_utf8(dir / "out" / "work")}}));
    EXPECT_TRUE(fs::is_directory(fixture.out() / "work" / "a"));
}

// A module resolves a relative path of its parameters against the base, the configuration's
// directory, which is not the test's current directory.
TEST(Engine, ARelativeParameterPathResolvesAgainstTheConfigurationsDirectory) {
    EngineFixture fixture;
    write_text_file(fixture.dir.path() / "data" / "greeting.txt", "hello");
    ASSERT_NE(fs::current_path().lexically_normal(), fixture.dir.path().lexically_normal());
    Engine& engine = fixture.open(single("fx-files", "{ read: data/greeting.txt }"));
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const std::vector<json> lines = json_lines(fixture.out() / "outputs" / "result.jsonl");
    ASSERT_EQ(lines.size(), 3u);
    for (const json& line : lines) {
        EXPECT_EQ(line.at("data"), json({{"text", "hello"}}));
    }
}

// A step leaves a file in its work directory and names it, relative to the work root, in its
// output; the next step reads it. Every step has its work directory, used or not.
TEST(Engine, AStepReadsWhatTheStepBeforeItWrote) {
    EngineFixture fixture;
    write_text_file(fixture.dir.path() / "data" / "greeting.txt", "hello");
    Engine& engine = fixture.open(writing_chain());
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const std::vector<json> lines = json_lines(fixture.out() / "outputs" / "result.jsonl");
    ASSERT_EQ(lines.size(), 3u);
    for (const json& line : lines) {
        EXPECT_EQ(line.at("data"), json({{"read_back", "hello"}}));
    }
    EXPECT_EQ(read_file(fixture.out() / "work" / "a" / "note.txt"), "hello");
    EXPECT_TRUE(fs::is_directory(fixture.out() / "work" / "b"));
    EXPECT_TRUE(fs::is_empty(fixture.out() / "work" / "b"));
}

// Steps that pass files on by relative hrefs give the same outputs, message trace and fingerprint
// in another directory: no directory enters any of them.
TEST(Engine, RunsInOtherDirectoriesGiveTheSameOutputs) {
    std::string outputs[2], traces[2], fingerprints[2];
    fs::path dirs[2];
    for (int run = 0; run < 2; ++run) {
        EngineFixture fixture;
        dirs[run] = fixture.dir.path();
        write_text_file(fixture.dir.path() / "data" / "greeting.txt", "hello");
        Engine& engine = fixture.open(writing_chain());
        run_to_end(engine);
        EXPECT_EQ(engine.state(), WorkflowState::completed);
        outputs[run] = read_file(fixture.out() / "outputs" / "result.jsonl");
        traces[run] = read_file(fixture.out() / "trace" / "messages.jsonl");
        fingerprints[run] = engine.fingerprint();
    }
    EXPECT_NE(dirs[0], dirs[1]);
    EXPECT_TRUE(contains(outputs[0], "read_back")) << outputs[0];
    EXPECT_TRUE(contains(traces[0], "a/note.txt")) << traces[0];
    EXPECT_EQ(outputs[0], outputs[1]);
    EXPECT_EQ(traces[0], traces[1]);
    EXPECT_EQ(fingerprints[0], fingerprints[1]);
}

// Without an output directory the work root is a private temporary directory, praenora-run-XXXXXX
// below the real path of the system's temporary directory, which goes once the run has ended.
TEST(Engine, WithoutAnOutputDirectoryTheWorkRootIsTemporary) {
    EngineFixture fixture;
    Engine& engine = fixture.open(
        config("test.single", "run: { ticks: 2 }\n", kJsonSource,
               "steps:\n" + step("a", "fx-files", "{ report_directories: true, write: note.txt }"),
               "outputs: {}\n"));
    engine.start();
    engine.run_tick();
    const json directories =
        json::parse(engine.latest_outputs_json()).at("result").at("data").at("directories");
    const std::string work_root = directories.at("work_root").get<std::string>();
    const std::string system = path_to_utf8(fs::canonical(fs::temp_directory_path()));
    EXPECT_EQ(work_root.rfind(system, 0), 0u) << work_root;
    const fs::path root = path_from_utf8(work_root);
    EXPECT_EQ(path_to_utf8(root.parent_path()), system);
    EXPECT_EQ(path_to_utf8(root.filename()).rfind("praenora-run-", 0), 0u) << work_root;
    EXPECT_EQ(directories.at("work"), path_to_utf8(root / "a"));
    EXPECT_TRUE(fs::exists(root / "a" / "note.txt")) << work_root;

    while (!engine.finished()) {
        engine.run_tick();
    }
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    std::error_code ec;
    EXPECT_FALSE(fs::exists(root, ec)) << work_root;
    EXPECT_FALSE(fs::exists(fixture.out(), ec));
    for (const json& event : fixture.logs.events()) {
        EXPECT_NE(event.at("attributes").value("praenora.event", std::string()),
                  "run.work_directory_left")
            << event.dump();
    }
}

// A work directory that cannot be made (here a file is in the way of the work root) fails the
// start with IO_ERROR, located at the step's work directory, before any step is created.
TEST(Engine, AWorkDirectoryThatCannotBeMadeFailsTheStart) {
    EngineFixture fixture;
    write_text_file(fixture.out() / "work", "in the way");
    Engine& engine = fixture.open(single("fx-lifecycle"));
    const Error error = error_of([&] { engine.start(); });
    EXPECT_EQ(error.code(), ErrorCode::IO_ERROR) << error.to_json();
    const std::string work = path_to_utf8((fixture.out() / "work" / "a").lexically_normal());
    EXPECT_TRUE(contains(error.what(), "'" + work + "'")) << error.what();
    EXPECT_EQ(error.location().file, work);
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_TRUE(fixture.lifecycle().empty()); // no step was created
    const RunSummary summary = engine.summary();
    ASSERT_TRUE(summary.error.has_value());
    EXPECT_EQ(summary.error->location.file, work);
    EXPECT_EQ(read_file(fixture.out() / "work"), "in the way");
}

#if defined(__APPLE__)
// What cannot be removed of a temporary work root (here a file made immutable in a step's work
// directory, as a module may) is left, with a warning that names it.
TEST(Engine, ATemporaryWorkRootThatCannotBeRemovedIsLeftWithAWarning) {
    EngineFixture fixture;
    Engine& engine = fixture.open(config("test.single", "run: { ticks: 2 }\n", kJsonSource,
                                         "steps:\n" +
                                             step("a", "fx-files", "{ report_directories: true }"),
                                         "outputs: {}\n"));
    engine.start();
    engine.run_tick();
    const std::string work_root = json::parse(engine.latest_outputs_json())
                                      .at("result")
                                      .at("data")
                                      .at("directories")
                                      .at("work_root")
                                      .get<std::string>();
    const fs::path root = path_from_utf8(work_root);
    const praenora::test::RemoveAllEvenImmutable cleanup(root);
    const fs::path file = root / "a" / "kept";
    write_text_file(file, "kept");
    ASSERT_EQ(::chflags(file.c_str(), UF_IMMUTABLE), 0);

    while (!engine.finished()) {
        engine.run_tick();
    }
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_TRUE(fs::exists(file));
    int warnings = 0;
    for (const json& event : fixture.logs.events()) {
        const json& attributes = event.at("attributes");
        if (attributes.value("praenora.event", std::string()) == "run.work_directory_left") {
            ++warnings;
            EXPECT_EQ(event.at("severity_text"), "WARN") << event.dump();
            EXPECT_EQ(attributes.at("praenora.path"), work_root) << event.dump();
            EXPECT_TRUE(contains(event.value("body", std::string()),
                                 "the run's work directory could not be removed completely: " +
                                     work_root))
                << event.dump();
        }
    }
    EXPECT_EQ(warnings, 1);
}
#endif

namespace {

// The model files of the model-files tests, in models/ of the configuration's directory: sir.xml,
// and a second whose name has a space and a non-ASCII character; both hold UTF-8 text.
const char* const kModelTwo = "m\xC3\xB6"
                              "del 2.ant";
const char* const kSirText = "<sbml level=\"3\">sir</sbml>\n";
const char* const kTwoText = "model two\n  k = 1 # \xC3\xA9t\xC3\xA9\nend\n";

void write_models(const fs::path& dir) {
    write_text_file(dir / "models" / "sir.xml", kSirText);
    write_text_file(dir / "models" / path_from_utf8(kModelTwo), kTwoText);
}

// The model-files input of the files write_models() writes.
std::string model_files() {
    return std::string("{ source: model-files, models: { sir: models/sir.xml, two: \"models/") +
           kModelTwo + "\" } }";
}

// A configuration of test.models whose input `models` is `input` (a YAML flow mapping), with step
// a bound to fx-models with `parameters`.
std::string models_config(const std::string& input,
                          const std::string& outputs = "outputs: { directory: out }\n",
                          const std::string& parameters = "{}") {
    return config("test.models", "run: { ticks: 2, seed: 3 }\n",
                  "inputs:\n  models: " + input + "\n",
                  "steps:\n" + step("a", "fx-models", parameters), outputs);
}

// Checks that `envelope`, of output candidates, gives the models of model_files() as fx-models
// read them through their hrefs.
void expect_the_model_files(const json& envelope) {
    const json& candidates = envelope.at("data").at("candidates");
    ASSERT_EQ(candidates.size(), 2u) << envelope.dump();
    EXPECT_EQ(candidates[0].at("id"), "sir");
    EXPECT_EQ(candidates[0].at("x-text"), kSirText);
    EXPECT_EQ(candidates[0].at("model"),
              json({{"href", "inputs/models/sir/sir.xml"},
                    {"sha256", praenora::detail::sha256_hex(kSirText)}}));
    EXPECT_EQ(candidates[1].at("id"), "two");
    EXPECT_EQ(candidates[1].at("x-text"), kTwoText);
    EXPECT_EQ(candidates[1].at("model"),
              json({{"href", std::string("inputs/models/two/") + kModelTwo},
                    {"sha256", praenora::detail::sha256_hex(kTwoText)}}));
}

// A json-document model set of one model, d, given by the data: URI `href` with `sha256`.
std::string data_model_set(EngineFixture& fixture, const std::string& href,
                           const std::string& sha256) {
    write_text_file(
        fixture.dir.path() / "models.json",
        json{{"models", json::array({{{"id", "d"}, {"href", href}, {"sha256", sha256}}})}}.dump());
    return "{ source: json-document, path: models.json }";
}

#ifndef _WIN32
// Takes the owner's write right from directory `dir` (mode 0500) while it lives, and gives the
// owner all rights back when it goes.
class Unwritable {
public:
    explicit Unwritable(fs::path dir) : dir_(std::move(dir)) {
        fs::permissions(dir_, fs::perms::owner_read | fs::perms::owner_exec);
    }
    ~Unwritable() {
        std::error_code ec;
        fs::permissions(dir_, fs::perms::owner_all, ec);
    }
    Unwritable(const Unwritable&) = delete;
    Unwritable& operator=(const Unwritable&) = delete;

    // Whether this process writes in the directory all the same (as root does), so that a test
    // cannot make a write there fail.
    bool written_all_the_same() const {
        std::error_code ec;
        const fs::path probe = dir_ / "probe";
        if (!fs::create_directory(probe, ec)) {
            return false;
        }
        fs::remove(probe, ec);
        return true;
    }

private:
    fs::path dir_;
};

// Checks that the run loaded no provider and no step's module: the metrics hold no time for
// either.
void expect_nothing_loaded(const EngineFixture& fixture) {
    const StatusSnapshot status = fixture.metrics.snapshot();
    EXPECT_FALSE(status.timings.providers_ns.has_value());
    ASSERT_FALSE(status.steps.empty());
    for (const StepStatus& step : status.steps) {
        EXPECT_FALSE(step.timings.load_ns.has_value()) << step.step;
    }
}
#endif

} // namespace

// The runtime copies the files of a model-files input to inputs/<input>/<id>/ of the work root
// before any module is loaded; the module reads each through the href the model set gives it, at
// every tick. With an output directory the copies stay in work/inputs/. That the copies come
// before any load is pinned by AModelFileCopyThatCannotBeWrittenFailsTheStart.
TEST(Engine, ModelFilesAreCopiedBeforeModulesLoad) {
    EngineFixture fixture;
    write_models(fixture.dir.path());
    Engine& engine = fixture.open(models_config(model_files()));
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const std::vector<json> lines = json_lines(fixture.out() / "outputs" / "candidates.jsonl");
    ASSERT_EQ(lines.size(), 2u);
    for (const json& line : lines) {
        expect_the_model_files(line);
    }
    const fs::path copies = fixture.out() / "work" / "inputs" / "models";
    EXPECT_EQ(read_file(copies / "sir" / "sir.xml"), kSirText);
    EXPECT_EQ(read_file(copies / "two" / path_from_utf8(kModelTwo)), kTwoText);
}

// The same model files read from another directory into another output directory give the same
// outputs and fingerprint: neither directory enters them.
TEST(Engine, ModelFilesSameOutputsInTwoOutputDirectories) {
    std::string outputs[2], fingerprints[2];
    fs::path dirs[2];
    for (int run = 0; run < 2; ++run) {
        EngineFixture fixture;
        dirs[run] = fixture.dir.path();
        write_models(fixture.dir.path());
        Engine& engine = fixture.open(models_config(model_files()));
        run_to_end(engine);
        EXPECT_EQ(engine.state(), WorkflowState::completed);
        outputs[run] = read_file(fixture.out() / "outputs" / "candidates.jsonl");
        fingerprints[run] = engine.fingerprint();
    }
    EXPECT_NE(dirs[0], dirs[1]);
    EXPECT_TRUE(contains(outputs[0], "inputs/models/sir/sir.xml")) << outputs[0];
    EXPECT_EQ(outputs[0], outputs[1]);
    EXPECT_EQ(fingerprints[0], fingerprints[1]);
}

// What work/inputs/ of the output directory held before the run is removed when the run starts:
// only the copies of this run's model files are there.
TEST(Engine, StaleInputCopiesAreRemoved) {
    EngineFixture fixture;
    write_models(fixture.dir.path());
    const fs::path stale = fixture.out() / "work" / "inputs" / "models" / "old" / "x.xml";
    write_text_file(stale, "stale");
    write_text_file(fixture.out() / "work" / "inputs" / "models" / "sir" / "sir.xml", "stale");
    Engine& engine = fixture.open(models_config(model_files()));
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_FALSE(fs::exists(stale));
    EXPECT_FALSE(fs::exists(stale.parent_path()));
    EXPECT_EQ(read_file(fixture.out() / "work" / "inputs" / "models" / "sir" / "sir.xml"),
              kSirText);
    for (const json& line : json_lines(fixture.out() / "outputs" / "candidates.jsonl")) {
        expect_the_model_files(line);
    }
}

#ifndef _WIN32
// A symbolic link named inputs in the work root is removed, not followed: what it points to is
// left as it was, and the copies go to a directory of their own.
TEST(Engine, AnInputsLinkInTheWorkRootIsRemovedNotFollowed) {
    EngineFixture fixture;
    write_models(fixture.dir.path());
    const fs::path elsewhere = fixture.dir.path() / "elsewhere";
    write_text_file(elsewhere / "kept.txt", "kept");
    fs::create_directories(fixture.out() / "work");
    fs::create_directory_symlink(elsewhere, fixture.out() / "work" / "inputs");
    Engine& engine = fixture.open(models_config(model_files()));
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_EQ(read_file(elsewhere / "kept.txt"), "kept");
    EXPECT_FALSE(fs::exists(elsewhere / "models"));
    const fs::path inputs = fixture.out() / "work" / "inputs";
    EXPECT_FALSE(fs::is_symlink(inputs));
    EXPECT_EQ(read_file(inputs / "models" / "sir" / "sir.xml"), kSirText);
}

// A copy that cannot be written (here the work root may not be written to; the step's work
// directory exists already) fails the start with IO_ERROR, located at the copy, before any
// provider or module is loaded and any step created.
TEST(Engine, AModelFileCopyThatCannotBeWrittenFailsTheStart) {
    EngineFixture fixture;
    write_models(fixture.dir.path());
    const fs::path work = (fixture.out() / "work").lexically_normal();
    fs::create_directories(work / "a");
    const Unwritable unwritable(work);
    if (unwritable.written_all_the_same()) {
        GTEST_SKIP() << "this process may write to a directory that is not writable";
    }
    Engine& engine = fixture.open(models_config(model_files()));
    const Error error = error_of([&] { engine.start(); });
    EXPECT_EQ(error.code(), ErrorCode::IO_ERROR) << error.to_json();
    const std::string copy = path_to_utf8(work / "inputs" / "models" / "sir" / "sir.xml");
    EXPECT_TRUE(contains(error.what(), "cannot write the model file copy '" + copy + "': "))
        << error.what();
    EXPECT_EQ(error.location().file, copy);
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_TRUE(fixture.lifecycle().empty()); // no step was created
    expect_nothing_loaded(fixture);
}

// An inputs/ in the work root that cannot be removed (here a directory in it that may not be
// written to holds a file an earlier run left) fails the start with IO_ERROR, located at inputs/,
// before any provider or module is loaded and any step created.
TEST(Engine, AnInputsDirectoryThatCannotBeRemovedFailsTheStart) {
    EngineFixture fixture;
    write_models(fixture.dir.path());
    const fs::path work = (fixture.out() / "work").lexically_normal();
    fs::create_directories(work / "a");
    const fs::path old = work / "inputs" / "models" / "old";
    write_text_file(old / "x.xml", "stale");
    const Unwritable unwritable(old);
    if (unwritable.written_all_the_same()) {
        GTEST_SKIP() << "this process may write to a directory that is not writable";
    }
    Engine& engine = fixture.open(models_config(model_files()));
    const Error error = error_of([&] { engine.start(); });
    EXPECT_EQ(error.code(), ErrorCode::IO_ERROR) << error.to_json();
    const std::string inputs = path_to_utf8(work / "inputs");
    EXPECT_TRUE(contains(error.what(), "cannot remove directory '" + inputs + "': "))
        << error.what();
    EXPECT_EQ(error.location().file, inputs);
    EXPECT_EQ(engine.state(), WorkflowState::failed);
    EXPECT_TRUE(fixture.lifecycle().empty()); // no step was created
    expect_nothing_loaded(fixture);
    EXPECT_EQ(read_file(old / "x.xml"), "stale");
}
#endif

// Without an output directory the copies are in the temporary work root, and read the same.
TEST(Engine, ModelFilesWithoutOutputDirectory) {
    EngineFixture fixture;
    write_models(fixture.dir.path());
    Engine& engine = fixture.open(models_config(model_files(), "outputs: {}\n"));
    engine.start();
    while (!engine.finished()) {
        engine.run_tick();
        expect_the_model_files(json::parse(engine.latest_outputs_json()).at("candidates"));
    }
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    EXPECT_FALSE(fs::exists(fixture.out()));
}

// A model set from another source may give a model as a data: URI, which needs no copy.
TEST(Engine, DataHrefModelSet) {
    EngineFixture fixture;
    Engine& engine = fixture.open(models_config(
        data_model_set(fixture, "data:,hello", praenora::detail::sha256_hex("hello"))));
    run_to_end(engine);
    EXPECT_EQ(engine.state(), WorkflowState::completed);
    const std::vector<json> lines = json_lines(fixture.out() / "outputs" / "candidates.jsonl");
    ASSERT_EQ(lines.size(), 2u);
    for (const json& line : lines) {
        const json& candidates = line.at("data").at("candidates");
        ASSERT_EQ(candidates.size(), 1u) << line.dump();
        EXPECT_EQ(candidates[0].at("x-text"), "hello");
        EXPECT_EQ(candidates[0].at("model").at("href"), "data:,hello");
    }
}

// A model whose bytes do not have its sha256 fails the step that reads it: read_href's
// DATA_INVALID is the cause of STEP_FAILED.
TEST(Engine, ModelDigestMismatchFailsTheStep) {
    EngineFixture fixture;
    Engine& engine =
        fixture.open(models_config(data_model_set(fixture, "data:,hello", std::string(64, '0'))));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::STEP_FAILED) << error.to_json();
    EXPECT_EQ(details_of(error).at("cause").at("code"), 12); // PRAENORA_STATUS_DATA_INVALID
    EXPECT_EQ(engine.state(), WorkflowState::failed);
}

// A candidate whose model has an absolute href breaks pmp.candidate-set: OUTPUT_INVALID for port
// candidates.
TEST(Engine, CandidateWithAbsoluteHrefIsOutputInvalid) {
    EngineFixture fixture;
    Engine& engine = fixture.open(
        models_config(data_model_set(fixture, "data:,hello", praenora::detail::sha256_hex("hello")),
                      "outputs: { directory: out }\n", "{ href: /tmp/x.xml }"));
    engine.start();
    const Error error = error_of([&] { engine.run_tick(); });
    EXPECT_EQ(error.code(), ErrorCode::OUTPUT_INVALID) << error.to_json();
    EXPECT_EQ(error.location().pointer.rfind("/outputs/candidates/data", 0), 0u) << error.to_json();
    const json details = details_of(error);
    EXPECT_EQ(details.at("port"), "candidates");
    EXPECT_EQ(details.at("type"), "pmp.candidate-set@0.1.0");
    EXPECT_EQ(engine.state(), WorkflowState::failed);
}
