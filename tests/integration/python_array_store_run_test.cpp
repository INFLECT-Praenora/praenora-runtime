// The array store service praenora.array-store@0 in runs with a Python module, through the public
// API only (the shared library): fx-py-anomaly and the C++ module anomaly-module hand arrays to
// each other in stores, in either direction, through the fixture provider test-array-store and, in
// a build with it, the provider tensorstore. Both compute the same; a run in module hosts gives the
// same outputs, message trace, fingerprint and stores as one in the runtime's process; and a
// refusal of the service fails the Python step with the service's error document. Built with
// PRAENORA_WITH_PYTHON_ENVIRONMENT only.
#include <praenora/runtime/error.hpp>
#include <praenora/runtime/options.hpp>
#include <praenora/runtime/runtime.hpp>
#include <praenora/runtime/workflow.hpp>
#include <praenora/sdk/status.h>

#include "array_store_run.hpp"
#include "temp_dir.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>

using nlohmann::json;
using praenora::Error;
using praenora::Runtime;
using praenora::RuntimeOptions;
using praenora::Workflow;
using praenora::test::ScratchDir;

namespace {

using namespace praenora::test::array_store_run;

RuntimeOptions options_with_python_modules(bool tensorstore) {
    RuntimeOptions options = options_with(tensorstore);
    options.module_paths.push_back(PRAENORA_TEST_PYTHON_MODULES_DIR);
    return options;
}

class PythonArrayStoreRun : public ::testing::TestWithParam<bool> {
protected:
    Runtime runtime_{options_with_python_modules(GetParam())};
};

} // namespace

TEST_P(PythonArrayStoreRun, ReadsWhatACppStepPublished) {
    ScratchDir dir;
    const Completed run = run_completed(
        runtime_, write_chain(dir.path(), 2, "anomaly-module", "fx-py-anomaly"), dir.path());
    EXPECT_EQ(run.data.at("mean"), json(kMean));
    EXPECT_EQ(run.data.at("store").at("href"), "b/anomaly-1.zarr");
    EXPECT_EQ(run.data.at("store").at("directory_sha256").get<std::string>().size(), 64u);
    EXPECT_EQ(run.record.at("reproducibility").at("steps").at("b").at("services"),
              json({"praenora.array-store@0", "praenora.python@0"}));
    if (!GetParam()) {
        expect_same_arrays(run);
    }
}

TEST_P(PythonArrayStoreRun, PublishesWhatACppStepReads) {
    ScratchDir dir;
    const Completed run = run_completed(
        runtime_, write_chain(dir.path(), 2, "fx-py-anomaly", "anomaly-module"), dir.path());
    EXPECT_EQ(run.data.at("mean"), json(kMean));
    EXPECT_EQ(run.data.at("store").at("href"), "b/anomaly-1.zarr");
    // Both wrote the same metadata: the same arrays with the same names, axes and attributes.
    for (const char* file : {"zarr.json", "mean/zarr.json", "deviation/zarr.json",
                             "anomaly/zarr.json", "concentration/zarr.json"}) {
        EXPECT_EQ(run.stores.at(std::string("a/anomaly-0.zarr/") + file),
                  run.stores.at(std::string("b/anomaly-0.zarr/") + file))
            << file;
    }
}

TEST_P(PythonArrayStoreRun, AFailedCallFailsTheStepWithTheServicesError) {
    ScratchDir dir;
    const std::string config =
        write_chain(dir.path(), 1, "fx-py-anomaly", "anomaly-module",
                    "{ path: field.zarr, directory_sha256: " + std::string(64, 'a') + " }");
    const std::unique_ptr<Workflow> workflow = runtime_.open(config);
    try {
        workflow->run();
        ADD_FAILURE() << "the run did not fail";
    } catch (const Error& failure) {
        const json cause = json::parse(failure.details_json()).at("cause");
        EXPECT_EQ(cause.at("code"), PRAENORA_STATUS_DATA_INVALID) << cause;
        EXPECT_EQ(cause.at("details").at("service"), "praenora.array-store") << cause;
        EXPECT_EQ(cause.at("details").at("reason"), "digest") << cause;
    }
}

// Windows refuses steps in module hosts in this version: the test is built elsewhere only.
#ifndef _WIN32
TEST_P(PythonArrayStoreRun, RunsInModuleHosts) {
    ScratchDir process_dir, in_process_dir;
    const auto run = [&](const ScratchDir& dir, praenora::IsolationMode isolation) {
        return run_completed(runtime_,
                             write_chain(dir.path(), 2, "anomaly-module", "fx-py-anomaly"),
                             dir.path(), isolation);
    };
    const Completed in_process = run(in_process_dir, praenora::IsolationMode::in_process);
    const Completed process = run(process_dir, praenora::IsolationMode::process);
    EXPECT_EQ(process.data.at("mean"), json(kMean));
    expect_same_run(process, in_process);
    EXPECT_EQ(process.record.at("execution").at("isolation").at("b").at("mode"), "process");
}
#endif

#ifdef PRAENORA_TEST_WITH_TENSORSTORE
INSTANTIATE_TEST_SUITE_P(Providers, PythonArrayStoreRun, ::testing::Values(false, true),
                         provider_name);
#else
INSTANTIATE_TEST_SUITE_P(Providers, PythonArrayStoreRun, ::testing::Values(false), provider_name);
#endif
