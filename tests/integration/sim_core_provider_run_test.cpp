// The provider sim-core (src/providers/sim-core) in runs, through the public API only (the shared
// library): sim-core-module simulates tests/fixtures/models/sbml/decay.xml each tick through
// praenora.sim-core@0, which the build tree's provider sim-core serves without a provider path,
// as an installation's providers are found. Its start imports inflect-sim-core into the process's
// one embedded interpreter, in the runtime's process or in the step's module host. A run in each
// gives the same outputs, message trace and fingerprint, and the run record names the provider and
// its engine object, which holds the library's commit. And the Python fixture module
// fx-py-service (tests/fixtures/modules/python) simulating decay.xml through the provider, in the
// runtime's process and in a module host, with the provider antimony hidden. Built with
// PRAENORA_WITH_PYTHON_ENVIRONMENT only; each test imports the library, which takes seconds.
#include <praenora/runtime/options.hpp>
#include <praenora/runtime/runtime.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/workflow.hpp>

#include "module_fixtures.hpp"
#include "provider_fixtures.hpp"
#include "temp_dir.hpp"
#include "test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::RunSummary;
using praenora::Runtime;
using praenora::RuntimeOptions;
using praenora::Workflow;
using praenora::WorkflowOptions;
using praenora::WorkflowState;
using praenora::test::ScratchDir;
using praenora::test::write_text_file;

namespace {

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The fixture modules and the test catalog, without the environment and without logging to
// standard error; no provider path, so the build tree's installation providers serve the run.
RuntimeOptions sim_core_options() {
    RuntimeOptions options;
    options.module_paths = {PRAENORA_TEST_MODULES_DIR};
    options.catalog_paths = {PRAENORA_TEST_CATALOG_DIR};
    options.use_environment = false;
    options.logging.to_stderr = false;
    return options;
}

// The parameters of sim-core-module that simulate decay.xml (its text in the parameters) with the
// observables x and y.
std::string decay_parameters() {
    const json parameters = {
        {"model",
         {{"kind", "sbml"},
          {"text", read_text(praenora::test::fixture_path("models/sbml/decay.xml"))}}},
        {"observables", json::array({"x", "y"})}};
    return parameters.dump();
}

// test.single with step a bound to `module` with `parameters` (a JSON flow mapping; by default
// sim-core-module simulating decay.xml), for `ticks` ticks, its outputs and message trace written
// to out/ below `dir`; returns the configuration's path.
std::string write_config(const fs::path& dir, int ticks,
                         const std::string& module = "sim-core-module",
                         const std::string& parameters = decay_parameters()) {
    write_text_file(dir / "source.json", "{\"value\": 42}");
    const fs::path file = dir / "workflow.yaml";
    write_text_file(file, "kind: workflow-config\n"
                          "format_version: \"0.1.0\"\n"
                          "workflow: { name: test.single, version: \"0.1.0\" }\n"
                          "run: { ticks: " +
                              std::to_string(ticks) +
                              ", seed: 7 }\n"
                              "inputs:\n"
                              "  source: { source: json-document, path: source.json }\n"
                              "steps:\n"
                              "  a:\n"
                              "    module: { name: " +
                              module +
                              ", version: \"0.1.0\" }\n"
                              "    parameters: " +
                              parameters +
                              "\n"
                              "outputs: { directory: out, trace_messages: true }\n");
    return utf8(file);
}

// Checks the service's result: decay.xml on the module's grid 0, 1, ..., 10, x and y decaying, the
// verification passed.
void expect_decay_result(const json& data) {
    ASSERT_TRUE(data.is_object()) << data.dump();
    const json& results = data.at("results");
    json time = json::array();
    for (int i = 0; i <= 10; ++i) {
        time.push_back(static_cast<double>(i));
    }
    EXPECT_EQ(results.at("time"), time) << data.dump();
    for (const char* name : {"x", "y"}) {
        const json& series = results.at(name);
        ASSERT_TRUE(series.is_array()) << name << ": " << data.dump();
        ASSERT_EQ(series.size(), 11u) << name << ": " << data.dump();
        for (std::size_t i = 1; i < series.size(); ++i) {
            EXPECT_LT(series[i].get<double>(), series[i - 1].get<double>()) << data.dump();
        }
    }
    EXPECT_TRUE(data.at("engine").is_string()) << data.dump();
    EXPECT_EQ(data.at("settings").at("engine"), data.at("engine")) << data.dump();
    EXPECT_EQ(data.at("settings").at("model_kind"), "sbml") << data.dump();
    EXPECT_EQ(data.at("settings").at("duration"), 10.0) << data.dump();
    EXPECT_EQ(data.at("settings").at("interval"), 1.0) << data.dump();
    EXPECT_EQ(data.at("verification").at("passed"), true) << data.dump();
}

struct Completed {
    json data;
    json record;
    std::string result_file, trace_file;
};

// Runs `config` with `runtime`, completing, in the isolation mode `isolation` when it is given.
Completed run_completed(const Runtime& runtime, const std::string& config, const fs::path& out,
                        std::optional<praenora::IsolationMode> isolation = std::nullopt) {
    WorkflowOptions overrides;
    overrides.isolation = isolation;
    const std::unique_ptr<Workflow> workflow = runtime.open(config, overrides);
    const RunSummary summary = workflow->run();
    EXPECT_EQ(summary.final_state, WorkflowState::completed)
        << (summary.error ? summary.error->message + " " + summary.error->details_json
                          : std::string());
    Completed completed;
    completed.data = json::parse(workflow->latest_outputs_json()).at("result").at("data");
    completed.record = json::parse(workflow->run_record_json());
    workflow->close();
    completed.result_file = read_text(out / "outputs" / "result.jsonl");
    completed.trace_file = read_text(out / "trace" / "messages.jsonl");
    return completed;
}

} // namespace

TEST(SimCoreRun, WithTheProviderSimCoreInProcess) {
    // The step in the runtime's process: validation with --load starts the provider, and the run
    // simulates decay.xml each tick with the library's default engine.
    ScratchDir dir;
    const std::string config = write_config(dir.path(), 2);
    const Runtime runtime(sim_core_options());
    praenora::ValidateOptions load;
    load.load = true;
    const praenora::ValidationReport report = runtime.validate(config, load);
    EXPECT_TRUE(report.ok()) << report.to_text();

    const Completed completed =
        run_completed(runtime, config, dir.path() / "out", praenora::IsolationMode::in_process);
    expect_decay_result(completed.data);
    const json& service =
        completed.record.at("reproducibility").at("services").at("praenora.sim-core@0");
    EXPECT_EQ(service.at("provider").at("name"), "sim-core") << service.dump();
    EXPECT_NE(completed.trace_file.find("\"service\":\"praenora.sim-core\""), std::string::npos)
        << completed.trace_file;
    EXPECT_EQ(completed.record.at("execution").at("isolation").at("a").at("mode"), "in-process");
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST(SimCoreRun, WithTheProviderSimCoreInAModuleHost) {
    // The step in its module host, which starts the provider for the step: the outputs, the
    // message trace and the fingerprint are those of a run in the runtime's process, byte for byte.
    ScratchDir process_dir, in_process_dir;
    const Runtime runtime(sim_core_options());
    const Completed in_process =
        run_completed(runtime, write_config(in_process_dir.path(), 2),
                      in_process_dir.path() / "out", praenora::IsolationMode::in_process);
    const Completed process =
        run_completed(runtime, write_config(process_dir.path(), 2), process_dir.path() / "out",
                      praenora::IsolationMode::process);
    expect_decay_result(process.data);
    EXPECT_EQ(process.record.at("fingerprint"), in_process.record.at("fingerprint"));
    EXPECT_FALSE(process.result_file.empty());
    EXPECT_EQ(process.result_file, in_process.result_file);
    EXPECT_EQ(process.trace_file, in_process.trace_file);
    EXPECT_EQ(process.record.at("reproducibility").dump(),
              in_process.record.at("reproducibility").dump());
    EXPECT_EQ(process.record.at("execution").at("isolation").at("a").at("mode"), "process");
}
#endif

TEST(SimCoreRun, FingerprintHasTheCommit) {
    // The run record names the service's provider sim-core, at the runtime's version, from the
    // installation's provider directory, and its engine object, which the fingerprint covers: the
    // library, its version, the commit it was built from and the Python environment.
    ScratchDir dir;
    const Runtime runtime(sim_core_options());
    const Completed completed =
        run_completed(runtime, write_config(dir.path(), 1), dir.path() / "out");
    const json& reproducibility = completed.record.at("reproducibility");
    const json& service = reproducibility.at("services").at("praenora.sim-core@0");
    EXPECT_EQ(service.at("minor"), 0);
    EXPECT_EQ(service.at("provider").at("name"), "sim-core");
    EXPECT_EQ(service.at("provider").at("version"), PRAENORA_TEST_RUNTIME_VERSION);
    const json& engine = service.at("engine");
    EXPECT_EQ(engine.at("name"), "inflect-sim-core") << engine.dump();
    EXPECT_EQ(engine.at("version"), PRAENORA_TEST_SIM_CORE_VERSION) << engine.dump();
    EXPECT_EQ(engine.at("commit"), PRAENORA_TEST_SIM_CORE_COMMIT) << engine.dump();
    EXPECT_EQ(engine.at("environment").at("lock_sha256"),
              PRAENORA_TEST_PYTHON_ENVIRONMENT_LOCK_SHA256)
        << engine.dump();
    EXPECT_EQ(reproducibility.at("steps").at("a").at("services"),
              json::array({"praenora.sim-core@0"}));
    const json& found =
        completed.record.at("execution").at("manifests").at("services").at("praenora.sim-core@0");
    EXPECT_EQ(found.at("search_path").at("origin"), "installation") << found.dump();
    EXPECT_EQ(found.at("file"), "sim-core/sim-core.provider.json") << found.dump();
    const std::string fingerprint = completed.record.at("fingerprint").get<std::string>();
    EXPECT_EQ(fingerprint.size(), 64u) << fingerprint;
}

TEST(SimCoreRun, PythonModuleWithTheProviderSimCore) {
    // The Python module fx-py-service simulates decay.xml through the provider sim-core, whose
    // table is implemented in Python too: the module's call into the service re-enters the one
    // interpreter. In the runtime's process and in a module host, each tick gives the results of
    // sim-core-module's runs, both modes the same outputs and fingerprint, and the run record names
    // the provider for the step's services. fx-py-service also declares praenora.model-conversion@0
    // optional, which a build with the provider antimony would resolve, loading antimony beside
    // sim-core in one process, a pairing this test is not about: a provider path first holds a copy
    // of test-echo named antimony, which shadows the installation's antimony (the first manifest of
    // a provider name and platform wins) and offers test.echo@0 only, so that the service stays
    // unresolved in every build and the step's services are python and sim-core alone.
    const json parameters = {
        {"action", "simulate"},
        {"request",
         {{"model", {{"kind", "sbml"}}},
          {"duration", 10},
          {"interval", 1},
          {"observables", json::array({"x", "y"})}}},
        {"model", read_text(praenora::test::fixture_path("models/sbml/decay.xml"))}};
    ScratchDir providers;
    praenora::test::copy_fixture_provider(
        "test-echo", providers.path() / "antimony",
        [](json& manifest) { manifest["provider"]["name"] = "antimony"; });
    RuntimeOptions options = sim_core_options();
    options.module_paths = {PRAENORA_TEST_PYTHON_MODULES_DIR};
    options.provider_paths = {utf8(providers.path())};
    const Runtime runtime(options);
    std::vector<Completed> runs;
    std::vector<praenora::IsolationMode> modes = {praenora::IsolationMode::in_process};
#ifndef _WIN32
    modes.push_back(praenora::IsolationMode::process);
#endif
    for (const praenora::IsolationMode mode : modes) {
        const bool in_process = mode == praenora::IsolationMode::in_process;
        SCOPED_TRACE(in_process ? "in-process" : "process");
        ScratchDir dir;
        const std::string config = write_config(dir.path(), 2, "fx-py-service", parameters.dump());
        const Completed completed = run_completed(runtime, config, dir.path() / "out", mode);
        expect_decay_result(completed.data);
        const json& reproducibility = completed.record.at("reproducibility");
        EXPECT_EQ(
            reproducibility.at("services").at("praenora.sim-core@0").at("provider").at("name"),
            "sim-core");
        EXPECT_EQ(reproducibility.at("steps").at("a").at("services"),
                  json::array({"praenora.python@0", "praenora.sim-core@0"}));
        EXPECT_FALSE(reproducibility.at("services").contains("praenora.model-conversion@0"));
        EXPECT_EQ(completed.record.at("execution").at("isolation").at("a").at("mode"),
                  in_process ? "in-process" : "process");
        runs.push_back(completed);
    }
    for (std::size_t i = 1; i < runs.size(); ++i) {
        EXPECT_FALSE(runs[i].result_file.empty());
        EXPECT_EQ(runs[i].result_file, runs[0].result_file);
        EXPECT_EQ(runs[i].record.at("fingerprint"), runs[0].record.at("fingerprint"));
    }
}
