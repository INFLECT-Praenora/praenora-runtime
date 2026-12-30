// Runs in which steps hand arrays on in stores, through the public API only (the shared library):
// the workflow test.chain with the modules anomaly-module, anomaly-eigen-module and fx-py-anomaly,
// which compute the same (tests/fixtures/modules), and what such a run left. Used by
// integration/array_store_run_test.cpp and integration/python_array_store_run_test.cpp.
#ifndef PRAENORA_TESTS_SUPPORT_ARRAY_STORE_RUN_HPP
#define PRAENORA_TESTS_SUPPORT_ARRAY_STORE_RUN_HPP

#include <praenora/runtime/options.hpp>
#include <praenora/runtime/runtime.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/runtime/workflow.hpp>

#include "module_fixtures.hpp"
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
#include <vector>

namespace praenora::test::array_store_run {

namespace fs = std::filesystem;
using nlohmann::json;

inline std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Every file below `directory`, by its path relative to it.
inline std::map<std::string, std::string> files_of(const fs::path& directory) {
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
inline RuntimeOptions options_with(bool tensorstore) {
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

inline std::string module_step(const std::string& id, const std::string& module,
                               const std::string& parameters) {
    return "  " + id + ":\n    module: { name: " + module +
           ", version: \"0.1.0\" }\n    parameters: " + parameters + "\n";
}

// test.chain for `ticks` ticks: step a (module `first`, with `parameters`) reads a copy of the
// store kField that lies beside the configuration, and step b (`second`) the store that a
// published. The outputs and the message trace go to out/ below `dir`. Returns the configuration's
// path.
inline std::string write_chain(const fs::path& dir, int ticks,
                               const std::string& first = "anomaly-module",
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
                              module_step("a", first, parameters) +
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

inline Completed run_completed(const Runtime& runtime, const std::string& config,
                               const fs::path& dir,
                               std::optional<IsolationMode> isolation = std::nullopt) {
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
inline void expect_same_run(const Completed& other, const Completed& first) {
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

// The arrays that steps a and b published in tick 0 hold the same numbers, but for the last bits: a
// compiler may join a product and a sum into one operation, and numpy adds in its own order. For
// stores of test-array-store, which keeps an array as one file of its elements as they are.
inline void expect_same_arrays(const Completed& run) {
    for (const std::string& array :
         {std::string("mean/c/0"), std::string("deviation/c/0"), std::string("anomaly/c/0/0")}) {
        const std::string& of_a = run.stores.at("a/anomaly-0.zarr/" + array);
        const std::string& of_b = run.stores.at("b/anomaly-0.zarr/" + array);
        ASSERT_EQ(of_b.size(), of_a.size()) << array;
        ASSERT_FALSE(of_a.empty()) << array;
        for (std::size_t at = 0; at < of_a.size(); at += sizeof(double)) {
            double expected = 0, computed = 0;
            std::memcpy(&expected, of_a.data() + at, sizeof expected);
            std::memcpy(&computed, of_b.data() + at, sizeof computed);
            EXPECT_NEAR(computed, expected, 1e-12) << array << " at byte " << at;
        }
    }
}

// The mean over time of each cell of kField: 0 to 11 as 3 rows of 4, times 0.5.
inline const std::vector<double> kMean{2, 2.5, 3, 3.5};

// The name of a parameter of tests that run with each provider, as options_with() takes it.
inline std::string provider_name(const ::testing::TestParamInfo<bool>& info) {
    return info.param ? "Tensorstore" : "TestArrayStore";
}

} // namespace praenora::test::array_store_run

#endif // PRAENORA_TESTS_SUPPORT_ARRAY_STORE_RUN_HPP
