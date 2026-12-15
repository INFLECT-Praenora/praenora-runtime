// The service checks of praenora.sim-core@0 (sim_core_service_checks.hpp) against the fixture
// provider test-sim-core, which offers the kinds "sbml" and "composite" and the engines
// "test-exact" (the default) and "test-alternate" without an engine behind them: an SBML model's
// text is checked and not interpreted, and every observable has the values of the toy decay
// y(t) = y0 * exp(-k * t); its composites are "test.decay" and "test.blowup", whose y is not
// finite at one point. Beyond the checks, SimCoreFixture tests what the parameter set cannot hold:
// the fixture's values and its null for a value that is not finite, a cross-engine check that does
// not apply to a composite, one that runs, composites that the engine rule does not guard, and the
// verification of observables a composite lacks.
#include "sim_core_service_checks.hpp"

#include "provider_fixtures.hpp"
#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using nlohmann::json;
using praenora::test::SimCoreCase;

std::string read_model(const char* name) {
    std::ifstream in(praenora::test::fixture_path(std::string("models/sbml/") + name),
                     std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// decay.xml: two species, x and y, that the fixture reads as the names of observables.
SimCoreCase decay() {
    SimCoreCase c;
    c.name = "Decay";
    c.manifest = praenora::test::fixture_provider_manifest("test-sim-core");
    c.sbml_text = read_model("decay.xml");
    c.sbml_observables = {"x", "y"};
    c.composite_id = "test.decay";
    return c;
}

const praenora_sim_core_v0* fixture_table() {
    return praenora::test::load_sim_core_table(
        praenora::test::fixture_provider_manifest("test-sim-core"));
}

// Calls simulate() with `request`: the text of decay.xml is the model of the kind sbml, a composite
// has no bytes.
praenora::test::SimCoreResult run(const json& request) {
    const bool is_sbml = request.at("model").at("kind") == "sbml";
    return praenora::test::simulate_request(fixture_table(), request.dump(),
                                            is_sbml ? read_model("decay.xml") : std::string());
}

// The result document of a call that succeeded.
json result_of(const praenora::test::SimCoreResult& call) {
    EXPECT_EQ(call.status, PRAENORA_STATUS_OK) << call.error;
    return json::parse(call.result, nullptr, false);
}

json composite(const char* id) { return {{"kind", "composite"}, {"id", id}}; }

} // namespace

namespace praenora::test {

INSTANTIATE_TEST_SUITE_P(TestSimCore, SimCoreService, ::testing::Values(decay()),
                         sim_core_case_name);

} // namespace praenora::test

TEST(SimCoreFixture, SbmlValuesFollowTheDecay) {
    // The parameters k and y0 shape every requested observable; 5 points from 0 to 120.
    const json request = {{"model", {{"kind", "sbml"}}},
                          {"duration", 120.0},
                          {"interval", 30.0},
                          {"observables", {"x", "y"}},
                          {"parameters", {{"k", 0.5}, {"y0", 4.0}, {"ignored", 1.0}}}};
    const json result = result_of(run(request));
    ASSERT_TRUE(result.is_object());
    EXPECT_EQ(result.at("engine"), "test-exact");
    const json& results = result.at("results");
    ASSERT_EQ(results.size(), 3u);
    for (const char* name : {"x", "y"}) {
        ASSERT_EQ(results.at(name).size(), 5u) << name;
        for (std::size_t i = 0; i < 5; ++i) {
            EXPECT_DOUBLE_EQ(results.at(name)[i].get<double>(),
                             4.0 * std::exp(-0.5 * (30.0 * static_cast<double>(i))))
                << name << " " << i;
        }
    }
    EXPECT_EQ(results.at("time"), json({0.0, 30.0, 60.0, 90.0, 120.0}));
    EXPECT_EQ(result.at("settings").at("parameters"), request.at("parameters"));
}

TEST(SimCoreFixture, DefaultsAreTheToyDecayOfY) {
    // Nothing named: 61 points, the observable y, k 0.1 and y0 10, and the settings say so.
    const json result = result_of(run({{"model", {{"kind", "sbml"}}}}));
    ASSERT_TRUE(result.is_object());
    const json& results = result.at("results");
    ASSERT_EQ(results.size(), 2u);
    ASSERT_EQ(results.at("time").size(), 61u);
    EXPECT_DOUBLE_EQ(results.at("time")[1].get<double>(), 60.0);
    EXPECT_DOUBLE_EQ(results.at("y")[0].get<double>(), 10.0);
    EXPECT_DOUBLE_EQ(results.at("y")[1].get<double>(), 10.0 * std::exp(-0.1 * 60.0));
    EXPECT_EQ(result.at("settings"),
              json({{"cross_engine", nullptr},
                    {"duration", 3600.0},
                    {"engine", "test-exact"},
                    {"interval", 60.0},
                    {"model_kind", "sbml"},
                    {"observables", nullptr},
                    {"parameters", json::object()}}));
}

TEST(SimCoreFixture, ObservableNamedTimeCannotReplaceTheGrid) {
    const json result = result_of(
        run({{"model", {{"kind", "sbml"}}}, {"duration", 60.0}, {"interval", 30.0},
             {"observables", {"time", "x"}}}));
    ASSERT_TRUE(result.is_object());
    EXPECT_EQ(result.at("results").at("time"), json({0.0, 30.0, 60.0}));
    EXPECT_EQ(result.at("results").size(), 2u);
    EXPECT_TRUE(result.at("verification").at("ran").get<bool>());
}

TEST(SimCoreFixture, BlowupIsNull) {
    // y = 1 / (1 - i): the point of index 1 is the pole, written null; the other values follow.
    const json request = {{"model", composite("test.blowup")}, {"duration", 4.0},
                          {"interval", 1.0}};
    const praenora::test::SimCoreResult call = run(request);
    const json result = result_of(call);
    ASSERT_TRUE(result.is_object());
    const json& y = result.at("results").at("y");
    ASSERT_EQ(y.size(), 5u);
    EXPECT_EQ(y[0], 1.0);
    EXPECT_TRUE(y[1].is_null()) << call.result;
    EXPECT_EQ(y[2], -1.0);
    EXPECT_EQ(y[3], -0.5);
    EXPECT_DOUBLE_EQ(y[4].get<double>(), -1.0 / 3.0);
    // The values that are not finite fail the check finite, and so the verification.
    const json& verification = result.at("verification");
    EXPECT_TRUE(verification.at("ran").get<bool>());
    EXPECT_FALSE(verification.at("finite").get<bool>());
    EXPECT_FALSE(verification.at("passed").get<bool>());
    EXPECT_EQ(verification.at("admissible"), json::object());
    // Not asked for, the check does not fail: finite is true and the run passes.
    const json unchecked = result_of(
        run({{"model", composite("test.blowup")}, {"duration", 4.0}, {"interval", 1.0},
             {"verify", {"ran"}}}));
    ASSERT_TRUE(unchecked.is_object());
    EXPECT_TRUE(unchecked.at("results").at("y")[1].is_null());
    EXPECT_TRUE(unchecked.at("verification").at("finite").get<bool>());
    EXPECT_TRUE(unchecked.at("verification").at("passed").get<bool>());
}

TEST(SimCoreFixture, ValuesThatAreNotFiniteAreOutsideTheBounds) {
    const json result = result_of(
        run({{"model", composite("test.blowup")}, {"duration", 4.0}, {"interval", 1.0},
             {"bounds", {{"y", {nullptr, nullptr}}}}}));
    ASSERT_TRUE(result.is_object());
    EXPECT_EQ(result.at("verification").at("admissible"), json({{"y", false}}));
}

TEST(SimCoreFixture, CrossEngineOnCompositeIsANote) {
    // A composite runs its own engine: not an error, the first run's values, no cross-engine
    // object, passed false and the note.
    const praenora::test::SimCoreResult call = run(
        {{"model", composite("test.decay")}, {"duration", 60.0}, {"interval", 30.0},
         {"cross_engine", "test-alternate"}});
    const json result = result_of(call);
    ASSERT_TRUE(result.is_object());
    EXPECT_EQ(result.at("results").at("time"), json({0.0, 30.0, 60.0}));
    const json& verification = result.at("verification");
    EXPECT_TRUE(verification.at("cross_engine").is_null()) << call.result;
    EXPECT_FALSE(verification.at("passed").get<bool>());
    EXPECT_TRUE(verification.at("ran").get<bool>());
    EXPECT_EQ(verification.at("notes"),
              json::array({"cross-engine check (test-alternate) could not run: cross-engine "
                           "checks apply to SBML models only; a composite runs its own engine"}))
        << call.result;
    EXPECT_EQ(result.at("settings").at("cross_engine"), "test-alternate");
    // The note for a composite comes before the one for a cross engine equal to the engine.
    const json same = result_of(
        run({{"model", composite("test.decay")}, {"engine", "test-exact"},
             {"cross_engine", "test-exact"}}));
    ASSERT_TRUE(same.is_object());
    EXPECT_EQ(same.at("verification").at("notes"),
              json::array({"cross-engine check (test-exact) could not run: cross-engine checks "
                           "apply to SBML models only; a composite runs its own engine"}));
}

TEST(SimCoreFixture, CrossEngineOnSbmlAgrees) {
    const praenora::test::SimCoreResult call = run({{"model", {{"kind", "sbml"}}},
                                                    {"duration", 60.0},
                                                    {"interval", 30.0},
                                                    {"observables", {"x", "y"}},
                                                    {"engine", "test-exact"},
                                                    {"cross_engine", "test-alternate"}});
    const json result = result_of(call);
    ASSERT_TRUE(result.is_object());
    const json& verification = result.at("verification");
    EXPECT_EQ(verification.at("cross_engine"), json({{"compared", {"x", "y"}},
                                                      {"engine", "test-alternate"},
                                                      {"max_rel_diff", 0.0},
                                                      {"within_tolerance", true}}))
        << call.result;
    EXPECT_EQ(verification.at("notes"), json::array());
    EXPECT_TRUE(verification.at("passed").get<bool>());
}

TEST(SimCoreFixture, ObservablesACompositeLacks) {
    // The composite has y only: z has no values (null); with no observable that has any, ran is
    // false and so is passed.
    const json some = result_of(
        run({{"model", composite("test.decay")}, {"duration", 60.0}, {"interval", 30.0},
             {"observables", {"y", "z"}}, {"bounds", {{"y", {0.0, 10.0}}, {"z", {0.0, 1.0}}}}}));
    ASSERT_TRUE(some.is_object());
    EXPECT_TRUE(some.at("results").at("z").is_null());
    EXPECT_EQ(some.at("results").at("y").size(), 3u);
    EXPECT_TRUE(some.at("verification").at("ran").get<bool>());
    // Only an observable that has values has an entry.
    EXPECT_EQ(some.at("verification").at("admissible"), json({{"y", true}}));
    EXPECT_TRUE(some.at("verification").at("passed").get<bool>());

    const json none = result_of(
        run({{"model", composite("test.decay")}, {"duration", 60.0}, {"interval", 30.0},
             {"observables", {"z"}}}));
    ASSERT_TRUE(none.is_object());
    EXPECT_TRUE(none.at("results").at("z").is_null());
    EXPECT_FALSE(none.at("verification").at("ran").get<bool>());
    EXPECT_FALSE(none.at("verification").at("passed").get<bool>());
}

TEST(SimCoreFixture, UnknownCompositeIsDataInvalid) {
    const praenora::test::SimCoreResult call = run({{"model", composite("no.such.composite")}});
    EXPECT_EQ(call.status, PRAENORA_STATUS_DATA_INVALID) << call.error;
    EXPECT_EQ(call.result, "");
    const json document = json::parse(call.error, nullptr, false);
    ASSERT_TRUE(document.is_object()) << call.error;
    const json details = document.value("details", json::object());
    EXPECT_EQ(details.value("service", ""), "praenora.sim-core");
    ASSERT_TRUE(details.contains("engine_error") && details.at("engine_error").is_string())
        << call.error;
    EXPECT_FALSE(details.at("engine_error").get<std::string>().empty());
}

TEST(SimCoreFixture, CompositesAreNotGuarded) {
    // Both engines run composites, in the process of an sbml model run with one of them.
    EXPECT_EQ(run({{"model", {{"kind", "sbml"}}}, {"engine", "test-exact"}}).status,
              PRAENORA_STATUS_OK);
    for (const char* engine : {"test-alternate", "test-exact", "test-alternate"}) {
        const praenora::test::SimCoreResult call =
            run({{"model", composite("test.decay")}, {"engine", engine}});
        EXPECT_EQ(call.status, PRAENORA_STATUS_OK) << engine << ": " << call.error;
        const json result = json::parse(call.result, nullptr, false);
        ASSERT_TRUE(result.is_object()) << call.result;
        EXPECT_EQ(result.at("engine"), engine);
    }
}
