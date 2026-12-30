// The array store service praenora.array-store@0 in runs, through the public API only (the shared
// library): anomaly-module reads an array from a store and publishes a new store, through the
// fixture provider test-array-store and, in a build with it, the provider tensorstore. A step reads
// what another published, by the reference in its message; a run in module hosts gives the same
// outputs, message trace, fingerprint and stores as one in the runtime's process, and so does a
// run repeated; and a refusal of the service fails its step with the service's error document.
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
using praenora::ErrorCode;
using praenora::Runtime;
using praenora::Workflow;
using praenora::test::ScratchDir;

namespace {

using namespace praenora::test::array_store_run;

class ArrayStoreRun : public ::testing::TestWithParam<bool> {
protected:
    Runtime runtime_{options_with(GetParam())};
};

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
        write_chain(dir.path(), 1, "anomaly-module", "anomaly-module",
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
    ScratchDir dir;
    const Completed run = run_completed(
        runtime_, write_chain(dir.path(), 1, "anomaly-module", "anomaly-eigen-module"),
        dir.path());
    EXPECT_EQ(run.data.at("store").at("href"), "b/anomaly-0.zarr");
    if (!GetParam()) {
        expect_same_arrays(run);
    }
}
#endif

#ifdef PRAENORA_TEST_WITH_TENSORSTORE
INSTANTIATE_TEST_SUITE_P(Providers, ArrayStoreRun, ::testing::Values(false, true), provider_name);
#else
INSTANTIATE_TEST_SUITE_P(Providers, ArrayStoreRun, ::testing::Values(false), provider_name);
#endif
