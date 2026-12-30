// The array store service praenora.array-store@0 in runs, through the public API only (the shared
// library): anomaly-module reads an array from a store and publishes a new store, through the
// fixture provider test-array-store and, in a build with it, the provider tensorstore. A step reads
// what another published, by the reference in its message; a run in module hosts gives the same
// outputs, message trace, fingerprint and stores as one in the runtime's process, and so does a
// run repeated; and a refusal of the service fails its step with the service's error document.
#include <praenora/runtime/error.hpp>
#include <praenora/runtime/options.hpp>
#include <praenora/runtime/runtime.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/workflow.hpp>
#include <praenora/sdk/status.h>

#include "module_fixtures.hpp"
#include "temp_dir.hpp"
#include "test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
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
using praenora::Workflow;
using praenora::WorkflowOptions;
using praenora::WorkflowState;
using praenora::test::ScratchDir;
using praenora::test::write_text_file;

namespace {

std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Every file below `directory`, by its path relative to it.
std::map<std::string, std::string> files_of(const fs::path& directory) {
    std::map<std::string, std::string> files;
    for (const auto& entry : fs::recursive_directory_iterator(directory)) {
        if (entry.is_regular_file()) {
            files[entry.path().lexically_relative(directory).generic_u8string()] =
                read_text(entry.path());
        }
    }
    return files;
}

// The fixture modules, the test catalog and the provider test-array-store or, for `tensorstore`,
// the build tree's provider tensorstore, which the runtime finds by itself.
RuntimeOptions options_with(bool tensorstore) {
    RuntimeOptions options;
    options.module_paths = {PRAENORA_TEST_MODULES_DIR};
    options.catalog_paths = {PRAENORA_TEST_CATALOG_DIR};
    if (!tensorstore) {
        options.provider_paths = {PRAENORA_TEST_PROVIDERS_DIR "/test-array-store"};
    }
    options.use_environment = false;
    options.logging.to_stderr = false;
    return options;
}

// The store that the first step reads by its path: `concentration`, 3 times of 4 cells.
constexpr const char* kField = PRAENORA_TEST_FIXTURES_DIR "/stores/field.zarr";

std::string module_step(const std::string& id, const std::string& module,
                        const std::string& parameters) {
    return "  " + id + ":\n    module: { name: " + module +
           ", version: \"0.1.0\" }\n    parameters: " + parameters + "\n";
}

// test.chain for `ticks` ticks: step a (anomaly-module) reads a copy of the store kField that lies
// beside the configuration, and step b (`second`) the store that a published. The outputs and the
// message trace go to out/ below `dir`. Returns the configuration's path.
std::string write_chain(const fs::path& dir, int ticks,
                        const std::string& second = "anomaly-module",
                        const std::string& parameters = "{ path: field.zarr }") {
    fs::copy(kField, dir / "field.zarr", fs::copy_options::recursive);
    write_text_file(dir / "source.json", "{\"value\": 42}");
    const fs::path file = dir / "workflow.yaml";
    write_text_file(file, "kind: workflow-config\n"
                          "format_version: \"0.1.0\"\n"
                          "workflow: { name: test.chain, version: \"0.1.0\" }\n"
                          "run: { ticks: " +
                              std::to_string(ticks) +
                              ", seed: 7 }\n"
                              "inputs:\n"
                              "  source: { source: json-document, path: source.json }\n"
                              "steps:\n" +
                              module_step("a", "anomaly-module", parameters) +
                              module_step("b", second, "{}") +
                              "outputs: { directory: out, trace_messages: true }\n");
    return file.u8string();
}

// A run that completed: its last output and record, and the files it left.
struct Completed {
    json data, record;
    std::string result_file, trace_file;
    std::map<std::string, std::string> stores; // below the work root
};

Completed run_completed(const Runtime& runtime, const std::string& config, const fs::path& dir,
                        std::optional<praenora::IsolationMode> isolation = std::nullopt) {
    WorkflowOptions overrides;
    overrides.isolation = isolation;
    const std::unique_ptr<Workflow> workflow = runtime.open(config, overrides);
    const RunSummary summary = workflow->run();
    EXPECT_EQ(summary.final_state, WorkflowState::completed)
        << (summary.error ? summary.error->message : std::string());
    Completed completed;
    completed.data = json::parse(workflow->latest_outputs_json()).at("result").at("data");
    completed.record = json::parse(workflow->run_record_json());
    workflow->close();
    completed.result_file = read_text(dir / "out" / "outputs" / "result.jsonl");
    completed.trace_file = read_text(dir / "out" / "trace" / "messages.jsonl");
    completed.stores = files_of(dir / "out" / "work");
    return completed;
}

// What two runs of one configuration have in common, wherever they ran.
void expect_same_run(const Completed& other, const Completed& first) {
    EXPECT_EQ(other.record.at("fingerprint"), first.record.at("fingerprint"));
    EXPECT_EQ(other.record.at("reproducibility").dump(),
              first.record.at("reproducibility").dump());
    EXPECT_FALSE(first.result_file.empty());
    EXPECT_EQ(other.result_file, first.result_file);
    EXPECT_FALSE(first.trace_file.empty());
    EXPECT_EQ(other.trace_file, first.trace_file);
    EXPECT_FALSE(first.stores.empty());
    EXPECT_TRUE(other.stores == first.stores) << "the stores differ";
}

// The mean over time of each cell of kField: 0 to 11 as 3 rows of 4, times 0.5.
const std::vector<double> kMean{2, 2.5, 3, 3.5};

class ArrayStoreRun : public ::testing::TestWithParam<bool> {
protected:
    Runtime runtime_{options_with(GetParam())};
};

std::string provider_name(const ::testing::TestParamInfo<bool>& info) {
    return info.param ? "Tensorstore" : "TestArrayStore";
}

} // namespace

TEST_P(ArrayStoreRun, AStepReadsTheStoreThatAnotherPublished) {
    ScratchDir dir;
    const Completed run = run_completed(runtime_, write_chain(dir.path(), 2), dir.path());
    EXPECT_EQ(run.data.at("mean"), json(kMean));
    EXPECT_EQ(run.data.at("store").at("href"), "b/anomaly-1.zarr");
    EXPECT_EQ(run.data.at("store").at("directory_sha256").get<std::string>().size(), 64u);
    for (const char* store : {"a/anomaly-0.zarr/zarr.json", "a/anomaly-1.zarr/mean/zarr.json",
                              "b/anomaly-0.zarr/zarr.json", "b/anomaly-1.zarr/zarr.json"}) {
        EXPECT_EQ(run.stores.count(store), 1u) << store;
    }
    // The messages hold the references, never the elements.
    EXPECT_NE(run.trace_file.find("a/anomaly-0.zarr"), std::string::npos);
    EXPECT_LT(run.trace_file.size(), 32768u);

    const json& reproducibility = run.record.at("reproducibility");
    const json& service = reproducibility.at("services").at("praenora.array-store@0");
    EXPECT_EQ(service.at("minor"), 0);
    EXPECT_EQ(service.at("provider").at("name"), GetParam() ? "tensorstore" : "test-array-store");
    EXPECT_EQ(reproducibility.at("steps").at("b").at("services"),
              json({"praenora.array-store@0"}));
}

TEST_P(ArrayStoreRun, SameStoresTwice) {
    ScratchDir first_dir, second_dir;
    const Completed first =
        run_completed(runtime_, write_chain(first_dir.path(), 2), first_dir.path());
    const Completed second =
        run_completed(runtime_, write_chain(second_dir.path(), 2), second_dir.path());
    expect_same_run(second, first);
}

TEST_P(ArrayStoreRun, AFailedCallFailsTheStepWithTheServicesError) {
    ScratchDir dir;
    const std::string config =
        write_chain(dir.path(), 1, "anomaly-module",
                    "{ path: field.zarr, directory_sha256: " + std::string(64, 'a') + " }");
    const std::unique_ptr<Workflow> workflow = runtime_.open(config);
    try {
        workflow->run();
        ADD_FAILURE() << "the run did not fail";
    } catch (const Error& failure) {
        EXPECT_EQ(failure.code(), ErrorCode::STEP_FAILED) << failure.to_json();
        const json details = json::parse(failure.details_json());
        EXPECT_EQ(details.at("step"), "a") << details.dump();
        EXPECT_EQ(details.at("phase"), "invoke") << details.dump();
        const json& cause = details.at("cause");
        EXPECT_EQ(cause.at("code"), PRAENORA_STATUS_DATA_INVALID) << details.dump();
        EXPECT_EQ(cause.at("details").at("service"), "praenora.array-store") << details.dump();
        EXPECT_EQ(cause.at("details").at("reason"), "digest") << details.dump();
        EXPECT_NE(std::string(failure.what()).find(cause.at("message").get<std::string>()),
                  std::string::npos)
            << failure.what();
    }
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST_P(ArrayStoreRun, RunsInModuleHosts) {
    ScratchDir process_dir, in_process_dir;
    const Completed in_process =
        run_completed(runtime_, write_chain(in_process_dir.path(), 2), in_process_dir.path(),
                      praenora::IsolationMode::in_process);
    const Completed process =
        run_completed(runtime_, write_chain(process_dir.path(), 2), process_dir.path(),
                      praenora::IsolationMode::process);
    EXPECT_EQ(process.data.at("mean"), json(kMean));
    expect_same_run(process, in_process);
    EXPECT_EQ(process.record.at("execution").at("isolation").at("b").at("mode"), "process");
}
#endif

#ifdef PRAENORA_TEST_WITH_EIGEN
TEST_P(ArrayStoreRun, TheEigenModuleComputesTheSame) {
    // Step a publishes the store with plain loops, and anomaly-eigen-module computes the same from
    // the same field: where the compiler joins a product and a sum into one operation, the last
    // bits may differ, so the chunks are compared as numbers. test-array-store alone keeps an
    // array as one file of its elements as they are.
    ScratchDir dir;
    const Completed run = run_completed(
        runtime_, write_chain(dir.path(), 1, "anomaly-eigen-module"), dir.path());
    EXPECT_EQ(run.data.at("store").at("href"), "b/anomaly-0.zarr");
    if (GetParam()) {
        return;
    }
    for (const std::string& array :
         {std::string("mean/c/0"), std::string("deviation/c/0"), std::string("anomaly/c/0/0")}) {
        const std::string plain = run.stores.at("a/anomaly-0.zarr/" + array);
        const std::string eigen = run.stores.at("b/anomaly-0.zarr/" + array);
        ASSERT_EQ(eigen.size(), plain.size()) << array;
        ASSERT_FALSE(plain.empty()) << array;
        for (std::size_t at = 0; at < plain.size(); at += sizeof(double)) {
            double expected = 0, computed = 0;
            std::memcpy(&expected, plain.data() + at, sizeof expected);
            std::memcpy(&computed, eigen.data() + at, sizeof computed);
            EXPECT_NEAR(computed, expected, 1e-12) << array << " at byte " << at;
        }
    }
}
#endif

#ifdef PRAENORA_TEST_WITH_TENSORSTORE
INSTANTIATE_TEST_SUITE_P(Providers, ArrayStoreRun, ::testing::Values(false, true), provider_name);
#else
INSTANTIATE_TEST_SUITE_P(Providers, ArrayStoreRun, ::testing::Values(false), provider_name);
#endif
