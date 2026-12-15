// The service checks of the simulation core service praenora.sim-core@0
// (include/praenora/sdk/sim_core.h, docs/specs/sim-core-service.md): a parameterized GoogleTest
// suite, SimCoreService, that loads a provider of the service through the runtime's provider loader
// and exercises its table: describe against the manifest and its own rules, a simulation on the
// time grid, repeated and concurrent calls, the refusals that every provider shares (compared with
// the shared request checks, src/providers/common/sim_core_request.hpp), the verification and the
// notes of a cross-engine check that cannot run, engines that are not installed, NULL and refusing
// sinks, NULL and short host APIs, cancellation, the rule for engines that cannot share a process,
// composite models and the kinds a provider does not offer.
//
// The checks (sim_core_service_checks.cpp) know nothing of a particular provider or engine. A
// parameter set, a SimCoreCase, names a provider manifest, a model's text that the provider runs
// as SBML with the observables to read, and, when the provider offers composite models, one
// composite's id; everything else a check needs, the model kinds, the engines and the default
// engine, comes from the provider's describe(). A provider is checked by instantiating the suite in
// a source file of its own:
//
//   INSTANTIATE_TEST_SUITE_P(MyProvider, SimCoreService, ::testing::Values(my_case()),
//                            praenora::test::sim_core_case_name);
//
// sim_core_service_test.cpp instantiates it for the fixture provider test-sim-core.
#ifndef PRAENORA_TESTS_CONTRACT_SIM_CORE_SERVICE_CHECKS_HPP
#define PRAENORA_TESTS_CONTRACT_SIM_CORE_SERVICE_CHECKS_HPP

#include <praenora/sdk/sim_core.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace praenora::test {

// One parameter set of the service checks: a provider and the models it runs.
struct SimCoreCase {
    // The parameter set's name in the test names: letters, digits and '_' only.
    std::string name;
    // The manifest of the provider of praenora.sim-core@0 that is checked.
    std::filesystem::path manifest;
    // The text of a model of the kind "sbml" that the provider runs, and the ids of some of its
    // observables (at least one), which the checks read.
    std::string sbml_text;
    std::vector<std::string> sbml_observables;
    // The id of a composite model that the provider runs, when it offers the kind "composite".
    std::optional<std::string> composite_id;
};

// What one call of simulate() returned and wrote.
struct SimCoreResult {
    praenora_status status = -1;
    std::string result, error;
};

inline bool operator==(const SimCoreResult& a, const SimCoreResult& b) {
    return a.status == b.status && a.result == b.result && a.error == b.error;
}

// For tests of a provider beyond the checks: loads the provider of `manifest` (once per process, as
// the runtime always does) and returns its praenora.sim-core@0 table, or NULL when it offers none.
// Throws praenora::Error when the provider does not load.
const praenora_sim_core_v0* load_sim_core_table(const std::filesystem::path& manifest);

// Calls `table`'s simulate() with `request_json` and `model`, without a host.
SimCoreResult simulate_request(const praenora_sim_core_v0* table, std::string_view request_json,
                               std::string_view model = "");

// Shown in test failures instead of the bytes of the struct.
void PrintTo(const SimCoreCase& sim_core_case, std::ostream* out);

// The test-name suffix of a parameter set: its name.
std::string sim_core_case_name(const ::testing::TestParamInfo<SimCoreCase>& info);

// The suite. SetUp() loads the parameter set's provider (once per process, as the runtime always
// does), takes its praenora.sim-core@0 table and reads its describe() document.
class SimCoreService : public ::testing::TestWithParam<SimCoreCase> {
protected:
    void SetUp() override;

    // The table under test.
    const praenora_sim_core_v0* table() const { return table_; }

private:
    const praenora_sim_core_v0* table_ = nullptr;
};

} // namespace praenora::test

#endif // PRAENORA_TESTS_CONTRACT_SIM_CORE_SERVICE_CHECKS_HPP
