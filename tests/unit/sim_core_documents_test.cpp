// The documents of the provider sim-core's glue (src/providers/sim-core/sim_core_documents.hpp),
// which need no Python: the table's describe document, the argument document of the Python
// object's simulate, the error document of a failed call and the result document with its limit.
// Compiled into the unit tests of every build, with or without the Python environment.
#include "sim_core_documents.hpp"

#include <praenora/sdk/python.h>
#include <praenora/sdk/sim_core.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>
#include <variant>

namespace {

using nlohmann::json;
using praenora::detail::sim_core::Refusal;
using praenora::detail::sim_core::Request;
namespace provider = praenora::sim_core_provider;

constexpr const char* kEngine =
    "{\"name\": \"inflect-sim-core\", \"version\": \"0.0.0\", \"commit\": "
    "\"9a10a27dd8b12f15ea2ccdd0bba2ba4ecdd77665\", \"environment\": {\"lock_sha256\": \"ab\", "
    "\"name\": \"praenora-runtime-pyenv\", \"package\": \"p\", \"version\": \"0.1.0\"}}";

constexpr const char* kPythonDescription =
    "{\"model_kinds\": [\"antimony\", \"sbml\"], \"engines\": [\"e1\", \"tellurium\"], "
    "\"sbml_engines\": null, \"default_engine\": \"tellurium\"}";

Request request_of(const json& document, const std::string& kind) {
    Request request;
    request.model.kind = kind;
    request.document = document;
    return request;
}

} // namespace

TEST(SimCoreDocuments, DescribeComposesTheManifestsEngine) {
    const std::string text = provider::describe_document(kEngine, kPythonDescription, 0);
    const json document = json::parse(text);
    EXPECT_EQ(document.dump(), text) << "not canonical";
    EXPECT_EQ(document.at("service"), "praenora.sim-core");
    EXPECT_EQ(document.at("version"), json({{"major", 0}, {"minor", 0}}));
    EXPECT_EQ(document.at("engine"), json::parse(kEngine));
    EXPECT_EQ(document.at("model_kinds"), json::array({"antimony", "sbml"}));
    EXPECT_EQ(document.at("engines"), json::array({"e1", "tellurium"}));
    EXPECT_TRUE(document.at("sbml_engines").is_null());
    EXPECT_EQ(document.at("default_engine"), "tellurium");
    EXPECT_EQ(document.size(), 7u);
    // The same bytes for the same inputs.
    EXPECT_EQ(provider::describe_document(kEngine, kPythonDescription, 0), text);
}

TEST(SimCoreDocuments, DescribeRefusesWhatIsNotTheFourMembers) {
    for (const char* python : {"null", "[]", "{\"model_kinds\": [\"sbml\"]}",
                               "{\"model_kinds\": \"sbml\", \"engines\": [], "
                               "\"sbml_engines\": null, \"default_engine\": \"e\"}",
                               "{\"model_kinds\": [\"sbml\"], \"engines\": [\"e\"], "
                               "\"sbml_engines\": 1, \"default_engine\": \"e\"}",
                               "{\"model_kinds\": [\"sbml\"], \"engines\": [\"e\"], "
                               "\"sbml_engines\": null, \"default_engine\": \"e\", \"x\": 1}",
                               "not json"}) {
        SCOPED_TRACE(python);
        EXPECT_THROW(provider::describe_document(kEngine, python, 0), std::runtime_error);
    }
    EXPECT_THROW(provider::describe_document("[]", kPythonDescription, 0), std::runtime_error);
}

TEST(SimCoreDocuments, ArgumentsCarryTheTextOfTextKindsOnly) {
    const json request = {{"model", {{"kind", "sbml"}}}, {"duration", 10}};
    const json sbml = json::parse(
        provider::simulate_arguments(request_of(request, "sbml"), "<sbml/>\n\"quoted\""));
    EXPECT_EQ(sbml, json({{"model_text", "<sbml/>\n\"quoted\""}, {"request", request}}));
    const json antimony =
        json::parse(provider::simulate_arguments(request_of(request, "antimony"), "S1 -> ;"));
    EXPECT_EQ(antimony.at("model_text"), "S1 -> ;");
    const json curated = {{"model", {{"kind", "curated"}, {"id", "slug"}}}};
    EXPECT_EQ(json::parse(provider::simulate_arguments(request_of(curated, "curated"), "")),
              json({{"model_text", nullptr}, {"request", curated}}));
}

TEST(SimCoreDocuments, ArgumentsOverThePythonLimitAreRefused) {
    // The argument document has a limit of its own, "arguments": "model" is the model's bytes
    // over PRAENORA_SIM_CORE_MAX_MODEL_SIZE only.
    EXPECT_FALSE(provider::arguments_refusal(PRAENORA_PYTHON_MAX_DOCUMENT_SIZE).has_value());
    const auto refusal = provider::arguments_refusal(PRAENORA_PYTHON_MAX_DOCUMENT_SIZE + 1);
    ASSERT_TRUE(refusal.has_value());
    EXPECT_EQ(refusal->code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(refusal->details.at("limit"), "arguments");
    EXPECT_EQ(refusal->details.at("size"), PRAENORA_PYTHON_MAX_DOCUMENT_SIZE + 1);
    EXPECT_EQ(refusal->details.at("maximum"), PRAENORA_PYTHON_MAX_DOCUMENT_SIZE);
}

TEST(SimCoreDocuments, PythonErrorsGainTheService) {
    const std::string text =
        provider::python_error(PRAENORA_STATUS_DATA_INVALID,
                               "{\"message\":\"the model was "
                               "refused\",\"details\":{\"engine_error\":\"bad\"},\"code\":12}");
    const json document = json::parse(text);
    EXPECT_EQ(document.dump(), text) << "not canonical";
    EXPECT_EQ(document,
              json({{"code", PRAENORA_STATUS_DATA_INVALID},
                    {"message", "the model was refused"},
                    {"details", {{"engine_error", "bad"}, {"service", "praenora.sim-core"}}}}));

    // Cancelled, without details.
    EXPECT_EQ(json::parse(provider::python_error(PRAENORA_STATUS_CANCELLED,
                                                 "{\"code\":11,\"message\":\"cancelled\"}"))
                  .at("details"),
              json({{"service", "praenora.sim-core"}}));

    // Text that is no error document is the message of one.
    const json garbled = json::parse(provider::python_error(PRAENORA_STATUS_INTERNAL, "oops"));
    EXPECT_EQ(garbled.at("code"), PRAENORA_STATUS_INTERNAL);
    EXPECT_NE(garbled.at("message").get<std::string>().find("oops"), std::string::npos);
    EXPECT_EQ(garbled.at("details").at("service"), "praenora.sim-core");
}

TEST(SimCoreDocuments, ThePythonCoresLimitIsTheResults) {
    const json document = json::parse(provider::python_error(
        PRAENORA_STATUS_RESOURCE_EXHAUSTED,
        "{\"code\":4,\"message\":\"the result is 20000000 bytes\",\"details\":{\"size\":20000000,"
        "\"limit\":16777216}}"));
    EXPECT_EQ(document.at("code"), PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(document.at("details"), json({{"limit", "result"},
                                            {"maximum", 16777216},
                                            {"service", "praenora.sim-core"},
                                            {"size", 20000000}}));
    // Running out of memory is not a limit.
    const json memory = json::parse(provider::python_error(
        PRAENORA_STATUS_RESOURCE_EXHAUSTED,
        "{\"code\":4,\"message\":\"out of memory\",\"details\":{\"engine_error\":\"x\"}}"));
    EXPECT_EQ(memory.at("details"),
              json({{"engine_error", "x"}, {"service", "praenora.sim-core"}}));
}

TEST(SimCoreDocuments, ResultsAreCanonicalAndWithinTheLimit) {
    const auto canonical =
        provider::result_document("{\"results\": {\"time\": [0.0, 1.0]}, \"engine\": \"e\"}");
    ASSERT_TRUE(std::holds_alternative<std::string>(canonical));
    EXPECT_EQ(std::get<std::string>(canonical),
              "{\"engine\":\"e\",\"results\":{\"time\":[0.0,1.0]}}");

    for (const char* text : {"", "[1]", "null", "{"}) {
        SCOPED_TRACE(text);
        const auto refused = provider::result_document(text);
        ASSERT_TRUE(std::holds_alternative<Refusal>(refused));
        EXPECT_EQ(std::get<Refusal>(refused).code, PRAENORA_STATUS_INTERNAL);
    }

    // Over 16 MiB once canonical: refused, nothing to write.
    const std::string big(provider::kMaxResultSize, 'a');
    const auto refused = provider::result_document("{\"a\":\"" + big + "\"}");
    ASSERT_TRUE(std::holds_alternative<Refusal>(refused));
    const Refusal& refusal = std::get<Refusal>(refused);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(refusal.details.at("limit"), "result");
    EXPECT_EQ(refusal.details.at("maximum"), provider::kMaxResultSize);
    EXPECT_EQ(refusal.details.at("size"), provider::kMaxResultSize + 8);
}
