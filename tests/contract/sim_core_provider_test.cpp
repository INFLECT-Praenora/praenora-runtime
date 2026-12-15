// The provider sim-core (src/providers/sim-core): the simulation core service praenora.sim-core@0
// with the Python environment's library inflect-sim-core, which runs in the process's one embedded
// interpreter (docs/specs/sim-core-service.md, the provider sim-core). It is loaded through the
// runtime's provider loader from the build tree, once per process, and its start imports the
// library, which takes seconds: each test runs in a process of its own. The service checks
// (sim_core_service_checks.hpp) are instantiated for it with tests/fixtures/models/sbml/decay.xml;
// SimCoreProvider tests what the checks cannot: the engine object that names the library's commit,
// the values of decay.xml, an Antimony model on one line, the refusals of the library and of the
// provider, and the rule for engines that cannot share a process with the engines the library
// offers. No engine is named here but tellurium, which translates Antimony models: "another
// engine" comes from describe. Built with PRAENORA_WITH_PYTHON_ENVIRONMENT only.
#include "sim_core_service_checks.hpp"

#include "test_support.hpp"
#include "text_sink.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/sdk/sim_core.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::test::SimCoreCase;
using praenora::test::SimCoreResult;

constexpr const char* kService = "praenora.sim-core";

// The engine that translates an Antimony model to SBML in the library.
constexpr const char* kTranslatingEngine = "tellurium";

// The build tree's provider sim-core: its manifest, where the build tree's runtime library looks
// for its installation's providers.
fs::path manifest_path() { return praenora::test::utf8_path(PRAENORA_TEST_SIM_CORE_MANIFEST); }

std::string read_model(const char* relative) {
    std::ifstream in(praenora::test::fixture_path(std::string("models/") + relative),
                     std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// decay.xml: two species, x and y, that decay on their own (dx/dt = -0.5 x, dy/dt = -1.5 y).
SimCoreCase decay() {
    SimCoreCase c;
    c.name = "SimCore";
    c.manifest = manifest_path();
    c.sbml_text = read_model("sbml/decay.xml");
    c.sbml_observables = {"x", "y"};
    return c;
}

// The provider, loaded and started once per process, and its table; a test fails when it does not
// start.
const praenora_sim_core_v0* table() {
    static const praenora_sim_core_v0* const loaded =
        praenora::test::load_sim_core_table(manifest_path());
    return loaded;
}

#define ASSERT_TABLE()                                                                             \
    do {                                                                                           \
        try {                                                                                      \
            ASSERT_NE(table(), nullptr) << "the provider offers no praenora.sim-core@0 table";     \
        } catch (const praenora::Error& error) {                                                   \
            FAIL() << "the provider sim-core does not start: " << error.what() << " "              \
                   << error.details_json();                                                        \
        }                                                                                          \
    } while (false)

// describe's document.
json described() {
    praenora::test::TextSink out;
    EXPECT_EQ(table()->describe(table()->context, out.get()), PRAENORA_STATUS_OK);
    return json::parse(out.text(), nullptr, false);
}

std::vector<std::string> names_of(const json& list) {
    std::vector<std::string> names;
    if (list.is_array()) {
        for (const json& name : list) {
            names.push_back(name.get<std::string>());
        }
    }
    return names;
}

bool contains(const std::vector<std::string>& names, const std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

// The engines that run SBML models: sbml_engines, or engines when that is null.
std::vector<std::string> sbml_engines(const json& description) {
    const json& listed = description.at("sbml_engines");
    return names_of(listed.is_null() ? description.at("engines") : listed);
}

// Another engine than the default one that runs SBML models, when the library has one.
std::optional<std::string> other_sbml_engine(const json& description) {
    const std::string default_engine = description.at("default_engine").get<std::string>();
    for (const std::string& engine : sbml_engines(description)) {
        if (engine != default_engine) {
            return engine;
        }
    }
    return std::nullopt;
}

SimCoreResult simulate(const json& request, const std::string& model) {
    return praenora::test::simulate_request(table(), request.dump(), model);
}

// The result document of a call that must succeed.
json result_of(const SimCoreResult& call) {
    EXPECT_EQ(call.status, PRAENORA_STATUS_OK) << call.error;
    return json::parse(call.result, nullptr, false);
}

// The error document of a call that must fail with `status`; it names the service.
json error_of(const SimCoreResult& call, praenora_status status) {
    EXPECT_EQ(call.status, status) << call.error << call.result;
    EXPECT_EQ(call.result, "");
    const json document = json::parse(call.error, nullptr, false);
    EXPECT_TRUE(document.is_object()) << call.error;
    if (!document.is_object()) {
        return json::object();
    }
    EXPECT_EQ(document.dump(), call.error) << "the error document is not canonical";
    EXPECT_EQ(document.value("code", -1), status) << call.error;
    EXPECT_TRUE(document.value("message", json()).is_string()) << call.error;
    const json details = document.value("details", json::object());
    EXPECT_EQ(details.value("service", ""), kService) << call.error;
    return details;
}

// The grid 0, 1, ..., 10: a duration of 10 and an interval of 1.
json eleven_points() {
    json time = json::array();
    for (int i = 0; i <= 10; ++i) {
        time.push_back(static_cast<double>(i));
    }
    return time;
}

// Expects `series` to hold 11 finite, positive values, each `ratio` times the one before, within a
// relative 1%: a decay with the rate that `ratio` spells, whatever unit the engine reports in.
void expect_decay(const json& series, double ratio, const std::string& name) {
    ASSERT_TRUE(series.is_array()) << name << ": " << series.dump();
    ASSERT_EQ(series.size(), 11u) << name << ": " << series.dump();
    for (std::size_t i = 0; i < series.size(); ++i) {
        ASSERT_TRUE(series[i].is_number()) << name << "[" << i << "]: " << series.dump();
        EXPECT_TRUE(std::isfinite(series[i].get<double>())) << name << ": " << series.dump();
        EXPECT_GT(series[i].get<double>(), 0.0) << name << ": " << series.dump();
        if (i > 0) {
            EXPECT_NEAR(series[i].get<double>() / series[i - 1].get<double>(), ratio, ratio * 0.01)
                << name << " at " << i << ": " << series.dump();
        }
    }
}

} // namespace

namespace praenora::test {

INSTANTIATE_TEST_SUITE_P(SimCore, SimCoreService, ::testing::Values(decay()), sim_core_case_name);

} // namespace praenora::test

TEST(SimCoreProvider, DescribeNamesTheEnvironment) {
    // The engine object names the library, its version and the commit it was built from, and the
    // environment, as the manifest does, which the fingerprint records.
    ASSERT_TABLE();
    const json description = described();
    ASSERT_TRUE(description.is_object());
    EXPECT_EQ(description.at("service"), kService);
    EXPECT_EQ(description.at("version"), json({{"major", 0}, {"minor", 0}}));
    const json& engine = description.at("engine");
    EXPECT_EQ(engine.at("name"), "inflect-sim-core") << engine.dump();
    EXPECT_EQ(engine.at("version"), PRAENORA_TEST_SIM_CORE_VERSION) << engine.dump();
    const std::string commit = engine.at("commit").get<std::string>();
    EXPECT_EQ(commit, PRAENORA_TEST_SIM_CORE_COMMIT);
    EXPECT_EQ(commit.size(), 40u) << commit;
    EXPECT_EQ(commit.find_first_not_of("0123456789abcdef"), std::string::npos) << commit;
    EXPECT_EQ(engine.at("environment"),
              json({{"lock_sha256", PRAENORA_TEST_PYTHON_ENVIRONMENT_LOCK_SHA256},
                    {"name", PRAENORA_TEST_PYTHON_ENVIRONMENT_NAME},
                    {"package", PRAENORA_TEST_PYTHON_ENVIRONMENT_PACKAGE},
                    {"version", PRAENORA_TEST_PYTHON_ENVIRONMENT_VERSION}}))
        << engine.dump();
    EXPECT_EQ(engine.size(), 4u) << engine.dump();
    std::ifstream manifest_file(manifest_path(), std::ios::binary);
    const json manifest = json::parse(manifest_file);
    EXPECT_EQ(manifest.at("engine"), engine);
    EXPECT_EQ(manifest.at("provider"),
              json({{"name", "sim-core"}, {"version", PRAENORA_TEST_RUNTIME_VERSION}}));

    // The kinds: SBML and Antimony models, never composites; Antimony models are translated by
    // tellurium, which is an engine of the library.
    const std::vector<std::string> kinds = names_of(description.at("model_kinds"));
    EXPECT_TRUE(contains(kinds, "sbml")) << description.dump();
    EXPECT_TRUE(contains(kinds, "antimony")) << description.dump();
    EXPECT_FALSE(contains(kinds, "composite")) << description.dump();
    EXPECT_TRUE(contains(names_of(description.at("engines")), kTranslatingEngine))
        << description.dump();
}

TEST(SimCoreProvider, SimulatesDecaySbml) {
    // decay.xml with the default engine on the grid 0, 1, ..., 10: x decays at the rate 0.5 and y
    // at 1.5, every value finite, and the verification passed.
    ASSERT_TABLE();
    const json description = described();
    const json request = {{"model", {{"kind", "sbml"}}},
                          {"duration", 10.0},
                          {"interval", 1.0},
                          {"observables", json::array({"x", "y"})}};
    const SimCoreResult call = simulate(request, read_model("sbml/decay.xml"));
    const json result = result_of(call);
    ASSERT_TRUE(result.is_object()) << call.result;
    EXPECT_EQ(result.dump(), call.result) << "the result is not canonical";
    EXPECT_EQ(result.at("engine"), description.at("default_engine")) << call.result;
    const json& results = result.at("results");
    EXPECT_EQ(results.size(), 3u) << call.result;
    EXPECT_EQ(results.at("time"), eleven_points()) << call.result;
    expect_decay(results.at("x"), std::exp(-0.5), "x");
    expect_decay(results.at("y"), std::exp(-1.5), "y");
    EXPECT_EQ(result.at("settings"), json({{"cross_engine", nullptr},
                                           {"duration", 10.0},
                                           {"engine", description.at("default_engine")},
                                           {"interval", 1.0},
                                           {"model_kind", "sbml"},
                                           {"observables", json::array({"x", "y"})},
                                           {"parameters", json::object()}}))
        << call.result;
    EXPECT_EQ(result.at("verification"), json({{"admissible", json::object()},
                                               {"cross_engine", nullptr},
                                               {"finite", true},
                                               {"notes", json::array()},
                                               {"passed", true},
                                               {"ran", true},
                                               {"reproduces_card", nullptr}}))
        << call.result;
}

TEST(SimCoreProvider, AntimonyOnOneLine) {
    // An Antimony text of one line, without a line feed at its end, is a model, never a path or a
    // composite's id; tellurium translates and runs it.
    ASSERT_TABLE();
    const json request = {{"model", {{"kind", "antimony"}}},
                          {"duration", 10.0},
                          {"interval", 1.0},
                          {"observables", json::array({"S1"})}};
    const SimCoreResult call = simulate(request, "S1 -> ; k1*S1; S1 = 10; k1 = 0.1");
    const json result = result_of(call);
    ASSERT_TRUE(result.is_object()) << call.result;
    EXPECT_EQ(result.at("results").at("time"), eleven_points()) << call.result;
    expect_decay(result.at("results").at("S1"), std::exp(-0.1), "S1");
    EXPECT_NEAR(result.at("results").at("S1").at(0).get<double>(), 10.0, 1e-9) << call.result;
    EXPECT_EQ(result.at("settings").at("model_kind"), "antimony") << call.result;
    EXPECT_EQ(result.at("verification").at("passed"), true) << call.result;
}

TEST(SimCoreProvider, BrokenSbmlIsDataInvalid) {
    // A model the engine cannot read is refused by the library: DATA_INVALID with the engine's
    // text, and the same error every time.
    ASSERT_TABLE();
    const json request = {{"model", {{"kind", "sbml"}}}, {"observables", json::array({"x"})}};
    const SimCoreResult call = simulate(request, "<sbml><broken");
    const json details = error_of(call, PRAENORA_STATUS_DATA_INVALID);
    ASSERT_TRUE(details.contains("engine_error")) << call.error;
    EXPECT_TRUE(details.at("engine_error").is_string()) << call.error;
    EXPECT_FALSE(details.at("engine_error").get<std::string>().empty()) << call.error;
    EXPECT_EQ(simulate(request, "<sbml><broken"), call);
}

TEST(SimCoreProvider, CompDocumentIsRefusedBeforeTheLibrary) {
    // An SBML document that declares the package comp can name other documents by URI or path in
    // its external model definitions, which an engine would read: the provider reads the text with
    // the environment's libsbml and refuses it before the library sees it, DATA_INVALID with
    // details.rule "comp" and the package's namespace. The external model definition names a file
    // that does not exist.
    ASSERT_TABLE();
    const std::string comp = "http://www.sbml.org/sbml/level3/version1/comp/version1";
    const std::string text =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<sbml xmlns=\"http://www.sbml.org/sbml/level3/version1/core\" xmlns:comp=\"" +
        comp +
        "\" level=\"3\" version=\"1\" comp:required=\"true\">\n"
        "  <model id=\"m\"/>\n"
        "  <comp:listOfExternalModelDefinitions>\n"
        "    <comp:externalModelDefinition comp:id=\"external\"\n"
        "        comp:source=\"absent-model.xml\"/>\n"
        "  </comp:listOfExternalModelDefinitions>\n"
        "</sbml>\n";
    const json request = {{"model", {{"kind", "sbml"}}}, {"observables", json::array({"x"})}};
    const SimCoreResult call = simulate(request, text);
    const json details = error_of(call, PRAENORA_STATUS_DATA_INVALID);
    EXPECT_EQ(details, json({{"package", comp},
                             {"reason", "model"},
                             {"rule", "comp"},
                             {"service", kService}}))
        << call.error;
}

TEST(SimCoreProvider, CompositeIsUnsupported) {
    // The provider offers no composites: the library resolves them from the process's working
    // directory. A request for one is UNSUPPORTED before the library sees it.
    ASSERT_TABLE();
    const json description = described();
    const SimCoreResult call =
        simulate({{"model", {{"kind", "composite"}, {"id", "test.decay"}}}}, "");
    const json details = error_of(call, PRAENORA_STATUS_UNSUPPORTED);
    EXPECT_EQ(details.value("reason", ""), "model-kind") << call.error;
    EXPECT_EQ(details.value("pointer", ""), "/model/kind") << call.error;
    EXPECT_EQ(details.value("model_kinds", json()), description.at("model_kinds")) << call.error;
}

TEST(SimCoreProvider, AnotherEngineIsRefusedNotLoaded) {
    // The default engine runs an SBML model first and holds the process: another engine that runs
    // SBML models is refused before the library loads it, naming both, and the default engine still
    // runs, giving the same bytes. An Antimony model with the other engine is refused for the
    // engine that translates it, tellurium.
    ASSERT_TABLE();
    const json description = described();
    const std::optional<std::string> other = other_sbml_engine(description);
    if (!other.has_value()) {
        GTEST_SKIP() << "the library has one engine for SBML models: " << description.dump();
    }
    const std::string default_engine = description.at("default_engine").get<std::string>();
    const std::string model = read_model("sbml/decay.xml");
    const json request = {{"model", {{"kind", "sbml"}}},
                          {"duration", 10.0},
                          {"interval", 1.0},
                          {"observables", json::array({"x", "y"})}};
    const SimCoreResult first = simulate(request, model);
    ASSERT_EQ(first.status, PRAENORA_STATUS_OK) << first.error;

    json other_request = request;
    other_request["engine"] = *other;
    const SimCoreResult clash = simulate(other_request, model);
    const json details = error_of(clash, PRAENORA_STATUS_INVALID_STATE);
    EXPECT_EQ(details.value("reason", ""), "engine-clash") << clash.error;
    EXPECT_EQ(details.value("engine", ""), *other) << clash.error;
    EXPECT_EQ(details.value("engine_in_use", ""), default_engine) << clash.error;
    EXPECT_NE(json::parse(clash.error).at("message").get<std::string>().find("isolation: process"),
              std::string::npos)
        << clash.error;

    // Nothing was recorded or loaded for the refused engine: the default one runs as before.
    EXPECT_EQ(simulate(request, model), first);

    if (*other != kTranslatingEngine) {
        const json antimony = {{"model", {{"kind", "antimony"}}},
                               {"engine", *other},
                               {"observables", json::array({"S1"})}};
        const SimCoreResult translated = simulate(antimony, "S1 -> ; k1*S1; S1 = 10; k1 = 0.1");
        const json translated_details = error_of(translated, PRAENORA_STATUS_INVALID_STATE);
        EXPECT_EQ(translated_details.value("reason", ""), "engine-clash") << translated.error;
        EXPECT_EQ(translated_details.value("engine", ""), *other) << translated.error;
        EXPECT_EQ(translated_details.value("engine_in_use", ""), kTranslatingEngine)
            << translated.error;
    }
}

TEST(SimCoreProvider, EngineGatingNeedsTheNewerLibrary) {
    // An engine of the library that runs only its own models, not SBML ones, is UNSUPPORTED for an
    // SBML model, as engine and as cross engine, before anything runs. It needs a library that says
    // which of its engines run SBML models.
    ASSERT_TABLE();
    const json description = described();
    std::optional<std::string> model_bound;
    if (!description.at("sbml_engines").is_null()) {
        const std::vector<std::string> sbml = sbml_engines(description);
        for (const std::string& engine : names_of(description.at("engines"))) {
            if (!contains(sbml, engine)) {
                model_bound = engine;
                break;
            }
        }
    }
    if (!model_bound.has_value()) {
        GTEST_SKIP() << "needs inflect-sim-core that tells which kinds each engine runs: "
                     << description.dump();
    }
    const std::string model = read_model("sbml/decay.xml");
    for (const char* member : {"engine", "cross_engine"}) {
        SCOPED_TRACE(member);
        const json request = {{"model", {{"kind", "sbml"}}},
                              {"observables", json::array({"x"})},
                              {member, *model_bound}};
        const SimCoreResult call = simulate(request, model);
        const json details = error_of(call, PRAENORA_STATUS_UNSUPPORTED);
        EXPECT_EQ(details.value("reason", ""), "engine-not-applicable") << call.error;
        EXPECT_EQ(details.value("pointer", ""), std::string("/") + member) << call.error;
        EXPECT_EQ(details.value("engine", ""), *model_bound) << call.error;
    }
}
