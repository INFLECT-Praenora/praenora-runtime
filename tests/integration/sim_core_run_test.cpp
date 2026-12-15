// The simulation core service praenora.sim-core@0 in runs, through the public API only (the shared
// library): sim-core-module requires the service, which the fixture provider test-sim-core offers,
// and simulates its model each tick. A run in the runtime's process and one in a module host give
// the same outputs, message trace and fingerprint; the run record names the service's provider and
// engine; a run repeated gives the same bytes; and a failed simulation fails its step with the
// service's error document.
#include <praenora/runtime/error.hpp>
#include <praenora/runtime/options.hpp>
#include <praenora/runtime/runtime.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/workflow.hpp>

#include "json_compare.hpp"
#include "module_fixtures.hpp"
#include "temp_dir.hpp"
#include "test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::Error;
using praenora::ErrorCode;
using praenora::RunSummary;
using praenora::Runtime;
using praenora::RuntimeOptions;
using praenora::ValidationReport;
using praenora::Workflow;
using praenora::WorkflowOptions;
using praenora::WorkflowState;
using praenora::test::ScratchDir;
using praenora::test::write_text_file;

namespace {

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// The fixture modules, the test catalog and the fixture provider test-sim-core, without the
// environment and without logging to standard error.
RuntimeOptions sim_core_options() {
    RuntimeOptions options;
    options.module_paths = {PRAENORA_TEST_MODULES_DIR};
    options.catalog_paths = {PRAENORA_TEST_CATALOG_DIR};
    options.provider_paths = {PRAENORA_TEST_PROVIDERS_DIR "/test-sim-core"};
    options.use_environment = false;
    options.logging.to_stderr = false;
    return options;
}

// test.single with step a bound to sim-core-module with `parameters` (a YAML flow mapping), for
// `ticks` ticks, and its outputs and message trace written to out/ below `dir`; returns the
// configuration's path.
std::string write_config(const fs::path& dir, int ticks, const std::string& parameters) {
    write_text_file(dir / "source.json", "{\"value\": 42}");
    const fs::path file = dir / "workflow.yaml";
    write_text_file(file, "kind: workflow-config\n"
                          "format_version: \"0.1.0\"\n"
                          "workflow: { name: test.single, version: \"0.1.0\" }\n"
                          "run: { ticks: " +
                              std::to_string(ticks) + ", seed: 7 }\n"
                              "inputs:\n"
                              "  source: { source: json-document, path: source.json }\n"
                              "steps:\n"
                              "  a:\n"
                              "    module: { name: sim-core-module, version: \"0.1.0\" }\n"
                              "    parameters: " +
                              parameters +
                              "\n"
                              "outputs: { directory: out, trace_messages: true }\n");
    return utf8(file);
}

// The data of the module's last output: the service's result document.
json result_of(const Workflow& workflow) {
    return json::parse(workflow.latest_outputs_json()).at("result").at("data");
}

// y(t) = 10 * exp(-0.1 * t) at t = 0, 1, ..., 10: the toy decay of the fixture provider, with its
// default parameters, at the module's grid (a duration of 10 and an interval of 1).
json expected_decay() {
    json time = json::array(), y = json::array();
    for (int i = 0; i <= 10; ++i) {
        time.push_back(static_cast<double>(i));
        y.push_back(10.0 * std::exp(-0.1 * i));
    }
    return {{"time", time}, {"y", y}};
}

// Checks the service's result for the default model, the composite test.decay, on `engine`.
void expect_decay_result(const json& data, const std::string& engine = "test-exact",
                         const std::string& kind = "composite") {
    EXPECT_EQ(data.at("engine"), engine) << data.dump();
    std::string where;
    EXPECT_TRUE(praenora::test::json_near(data.at("results"), expected_decay(), 1e-12, 0.0, &where))
        << where << "\n"
        << data.dump();
    const json& settings = data.at("settings");
    EXPECT_EQ(settings.at("duration"), 10.0) << data.dump();
    EXPECT_EQ(settings.at("interval"), 1.0) << data.dump();
    EXPECT_EQ(settings.at("model_kind"), kind) << data.dump();
    EXPECT_EQ(settings.at("engine"), engine) << data.dump();
    const json& verification = data.at("verification");
    EXPECT_EQ(verification.at("ran"), true) << data.dump();
    EXPECT_EQ(verification.at("finite"), true) << data.dump();
    EXPECT_EQ(verification.at("passed"), true) << data.dump();
}

// Runs `config` with `runtime`, completing; returns its last outputs, the run record and the files
// of its outputs and trace.
struct Completed {
    json data;
    json record;
    std::string result_file, trace_file;
    std::string fingerprint;
};

Completed run_completed(const Runtime& runtime, const std::string& config, const fs::path& out,
                        std::optional<praenora::IsolationMode> isolation = std::nullopt) {
    WorkflowOptions overrides;
    overrides.isolation = isolation;
    const std::unique_ptr<Workflow> workflow = runtime.open(config, overrides);
    const RunSummary summary = workflow->run();
    EXPECT_EQ(summary.final_state, WorkflowState::completed)
        << (summary.error ? summary.error->message : std::string());
    Completed completed;
    completed.data = result_of(*workflow);
    completed.record = json::parse(workflow->run_record_json());
    completed.fingerprint = completed.record.at("fingerprint").get<std::string>();
    workflow->close();
    completed.result_file = read_text(out / "outputs" / "result.jsonl");
    completed.trace_file = read_text(out / "trace" / "messages.jsonl");
    return completed;
}

} // namespace

TEST(SimCoreRun, RunsInTheRuntimesProcess) {
    // The default model, the composite test.decay, simulated each tick through test-sim-core with
    // the grid the module asks for; the module looks the service up once, in create.
    ScratchDir dir;
    const std::string config = write_config(dir.path(), 2, "{}");
    const Runtime runtime(sim_core_options());
    praenora::ValidateOptions load;
    load.load = true;
    const ValidationReport report = runtime.validate(config, load);
    EXPECT_TRUE(report.ok()) << report.to_text();

    const std::unique_ptr<Workflow> workflow = runtime.open(config);
    const RunSummary summary = workflow->run();
    ASSERT_EQ(summary.final_state, WorkflowState::completed);
    EXPECT_EQ(summary.ticks_completed, 2u);
    expect_decay_result(result_of(*workflow));
    workflow->close();

    const std::string trace = read_text(dir.path() / "out" / "trace" / "messages.jsonl");
    EXPECT_TRUE(contains(trace, "{\"count\":1,\"major\":0,\"phase\":\"create\",\"provided\":true,"
                                "\"service\":\"praenora.sim-core\",\"step\":\"a\","
                                "\"tick\":null}"))
        << trace;
    EXPECT_FALSE(contains(trace, "\"phase\":\"invoke\"")) << trace;
}

TEST(SimCoreRun, ParametersChooseTheModelAndTheEngine) {
    // The model's text is the model of the call and its kind and id are in the request; the
    // engine is the request's: an SBML model on the second engine of the fixture, which gives the
    // same values.
    ScratchDir dir;
    const std::string config =
        write_config(dir.path(), 1,
                     "{ engine: test-alternate, "
                     "model: { kind: sbml, text: '<sbml level=\"3\" version=\"2\"/>' } }");
    const Runtime runtime(sim_core_options());
    const Completed completed = run_completed(runtime, config, dir.path() / "out");
    expect_decay_result(completed.data, "test-alternate", "sbml");
}

TEST(SimCoreRun, FingerprintNamesTheProvider) {
    // The run record names the service, its minor, its provider and its engine, and the step's
    // services; the fingerprint is the record's.
    ScratchDir dir;
    const std::string config = write_config(dir.path(), 1, "{}");
    const Runtime runtime(sim_core_options());
    const Completed completed = run_completed(runtime, config, dir.path() / "out");
    const json& reproducibility = completed.record.at("reproducibility");
    const json& service = reproducibility.at("services").at("praenora.sim-core@0");
    EXPECT_EQ(service.at("minor"), 0);
    EXPECT_EQ(service.at("provider").at("name"), "test-sim-core");
    EXPECT_EQ(service.at("provider").at("version"), "0.1.0");
    EXPECT_EQ(service.at("engine"),
              json({{"name", "test-sim-core-engine"}, {"version", "1.0.0"}}));
    EXPECT_EQ(reproducibility.at("steps").at("a").at("services"),
              json({"praenora.sim-core@0"}));
    EXPECT_EQ(completed.fingerprint.size(), 64u);
    EXPECT_EQ(completed.record.at("fingerprint"), completed.fingerprint);
}

TEST(SimCoreRun, SameOutputsTwice) {
    // Two runs of one configuration, in directories of their own: the same fingerprint, the same
    // outputs and the same message trace, byte for byte. Nothing measured is in the result.
    ScratchDir first_dir, second_dir;
    const Runtime runtime(sim_core_options());
    const Completed first = run_completed(runtime, write_config(first_dir.path(), 3, "{}"),
                                          first_dir.path() / "out");
    const Completed second = run_completed(runtime, write_config(second_dir.path(), 3, "{}"),
                                           second_dir.path() / "out");
    EXPECT_EQ(second.fingerprint, first.fingerprint);
    EXPECT_FALSE(first.result_file.empty());
    EXPECT_EQ(second.result_file, first.result_file);
    EXPECT_EQ(second.trace_file, first.trace_file);
    EXPECT_EQ(second.record.at("reproducibility").dump(),
              first.record.at("reproducibility").dump());
}

TEST(SimCoreRun, FailedSimulationFailsTheStepWithTheServicesError) {
    // An engine the provider does not offer: simulate refuses the request, and sim-core-module's
    // invoke fails with the service's status and its error document as the cause.
    ScratchDir dir;
    const std::string config = write_config(dir.path(), 1, "{ engine: no-such-engine }");
    const Runtime runtime(sim_core_options());
    const std::unique_ptr<Workflow> workflow = runtime.open(config);
    try {
        workflow->run();
        ADD_FAILURE() << "the run did not fail";
    } catch (const Error& failure) {
        EXPECT_EQ(failure.code(), ErrorCode::STEP_FAILED) << failure.to_json();
        EXPECT_TRUE(contains(failure.what(), "simulate failed")) << failure.what();
        const json details = json::parse(failure.details_json());
        EXPECT_EQ(details.at("phase"), "invoke") << details.dump();
        EXPECT_EQ(details.at("module"), "sim-core-module@0.1.0") << details.dump();
        const json& service_error = details.at("cause").at("details").at("cause");
        EXPECT_EQ(service_error.at("details").at("service"), "praenora.sim-core")
            << details.dump();
        EXPECT_EQ(service_error.at("details").at("reason"), "engine-not-installed")
            << details.dump();
        EXPECT_EQ(service_error.at("details").at("pointer"), "/engine") << details.dump();
    }
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST(SimCoreRun, RunsInAModuleHost) {
    // The step in its module host, where test-sim-core is loaded and started: the outputs, the
    // message trace and the fingerprint are those of the runtime's process, byte for byte.
    ScratchDir process_dir, in_process_dir;
    const Runtime runtime(sim_core_options());
    const Completed in_process =
        run_completed(runtime, write_config(in_process_dir.path(), 2, "{}"),
                      in_process_dir.path() / "out", praenora::IsolationMode::in_process);
    const Completed process =
        run_completed(runtime, write_config(process_dir.path(), 2, "{}"),
                      process_dir.path() / "out", praenora::IsolationMode::process);
    expect_decay_result(process.data);
    EXPECT_EQ(process.fingerprint, in_process.fingerprint);
    EXPECT_EQ(process.result_file, in_process.result_file);
    EXPECT_EQ(process.trace_file, in_process.trace_file);
    EXPECT_EQ(process.record.at("reproducibility").dump(),
              in_process.record.at("reproducibility").dump());
    EXPECT_EQ(process.record.at("execution").at("isolation").at("a").at("mode"), "process");
    EXPECT_EQ(in_process.record.at("execution").at("isolation").at("a").at("mode"),
              "in-process");
    EXPECT_TRUE(contains(process.trace_file, "\"service\":\"praenora.sim-core\""))
        << process.trace_file;
}
#endif
