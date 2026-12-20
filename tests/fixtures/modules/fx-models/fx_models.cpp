// fx-models: reads each model of its input `models` (a pmp.model-set) through
// praenora::sdk::read_href(), for the tests of model-files inputs
// (docs/configuration.md#model-files) and of the href forms (docs/specs/protocol.md, "Documents and
// schemas"). It keeps the create document's `directories.work_root`, and fails create() with
// INVALID_ARGUMENT when it is not there or not a string. Parameter `href` (optional): the href that
// every candidate's model gives instead of its own (for the tests of an output with an href the
// message type refuses). Each invoke reads every model with read_href(href, sha256, work_root),
// whose sdk::Error fails the call with its status, and returns
// {"outputs":{"candidates":{"data":{"candidates":[...]}}}}, one candidate per model in the order of
// the model set: {"id", "model": {"href", "sha256"}, "parameters": {}, "status": "read", "origin":
// "fx-models", "x-text": <the model's bytes>}. The models are UTF-8 text. Only the SDK and
// nlohmann/json: every platform.
#include <praenora/sdk/href.hpp>
#include <praenora/sdk/module.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <string_view>

namespace {

namespace sdk = praenora::sdk;
namespace fs = std::filesystem;
using nlohmann::json;

json parse(std::string_view text, const char* what) {
    try {
        return json::parse(text.begin(), text.end());
    } catch (const json::parse_error& e) {
        throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                         std::string("fx-models: ") + what + " is not JSON: " + e.what());
    }
}

// The models of the data of input `models`, or an empty array when there are none.
json input_models(const json& invocation) {
    const json models =
        invocation.value(json::json_pointer("/inputs/models/data/models"), json::array());
    return models.is_array() ? models : json::array();
}

class ModelsModule final : public sdk::Module {
public:
    explicit ModelsModule(const sdk::CreateContext& context) {
        const json create = parse(context.create_json, "the create document");
        const json work_root =
            create.value(json::json_pointer("/directories/work_root"), json(nullptr));
        if (!work_root.is_string()) {
            throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                             "fx-models: the create document has no directories.work_root");
        }
        work_root_ = fs::u8path(work_root.get<std::string>());
        const json parameters = create.value("parameters", json::object());
        href_ = parameters.value("href", std::string());
    }

    std::string invoke(std::string_view invocation_json) override {
        const json invocation = parse(invocation_json, "the invocation document");
        json candidates = json::array();
        for (const json& model : input_models(invocation)) {
            const std::string href = model.value("href", std::string());
            const std::string sha256 = model.value("sha256", std::string());
            const std::string text = sdk::read_href(href, sha256, work_root_);
            candidates.push_back(
                {{"id", model.value("id", std::string())},
                 {"model", {{"href", href_.empty() ? href : href_}, {"sha256", sha256}}},
                 {"parameters", json::object()},
                 {"status", "read"},
                 {"origin", "fx-models"},
                 {"x-text", text}});
        }
        json result;
        result["outputs"]["candidates"]["data"] = {{"candidates", std::move(candidates)}};
        return result.dump();
    }

private:
    fs::path work_root_;
    std::string href_;
};

} // namespace

PRAENORA_SDK_DEFINE_MODULE(ModelsModule)
