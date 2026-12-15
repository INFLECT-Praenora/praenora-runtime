// The documents of the provider sim-core's glue (sim_core_documents.hpp).
#include "sim_core_documents.hpp"

#include <praenora/sdk/python.h>

#include <nlohmann/json.hpp>

#include <initializer_list>
#include <stdexcept>
#include <utility>

namespace praenora::sim_core_provider {

namespace {

using json = nlohmann::json;
using detail::sim_core::Refusal;

constexpr const char* kService = PRAENORA_SIM_CORE_SERVICE;

// Canonical JSON: compact, keys sorted, text that is not valid UTF-8 replaced by U+FFFD.
std::string dump(const json& document) {
    return document.dump(-1, ' ', false, json::error_handler_t::replace);
}

json parse(std::string_view text) { return json::parse(text.begin(), text.end(), nullptr, false); }

bool is_list_of_names(const json& value) {
    if (!value.is_array()) {
        return false;
    }
    for (const json& name : value) {
        if (!name.is_string()) {
            return false;
        }
    }
    return true;
}

} // namespace

std::string describe_document(std::string_view engine_json, std::string_view python_json,
                              std::uint32_t minor) {
    const json engine = parse(engine_json);
    if (!engine.is_object()) {
        throw std::runtime_error("the provider's engine object is not a JSON object");
    }
    const json described = parse(python_json);
    if (!described.is_object()) {
        throw std::runtime_error("the Python object's describe returned no JSON object: " +
                                 std::string(python_json));
    }
    const std::initializer_list<const char*> members = {"model_kinds", "engines", "sbml_engines",
                                                        "default_engine"};
    for (const char* member : members) {
        if (!described.contains(member)) {
            throw std::runtime_error(std::string("the Python object's describe has no '") + member +
                                     "': " + dump(described));
        }
    }
    if (described.size() != members.size() || !is_list_of_names(described.at("model_kinds")) ||
        !is_list_of_names(described.at("engines")) ||
        !(described.at("sbml_engines").is_null() ||
          is_list_of_names(described.at("sbml_engines"))) ||
        !described.at("default_engine").is_string()) {
        throw std::runtime_error("the Python object's describe is not {model_kinds, engines, "
                                 "sbml_engines, default_engine}: " +
                                 dump(described));
    }
    json document = described;
    document["service"] = kService;
    document["version"] = {{"major", PRAENORA_SIM_CORE_SERVICE_MAJOR}, {"minor", minor}};
    document["engine"] = engine;
    return dump(document);
}

std::string simulate_arguments(const detail::sim_core::Request& request, std::string_view model) {
    json arguments = {{"request", request.document}, {"model_text", nullptr}};
    if (request.model.kind == "sbml" || request.model.kind == "antimony") {
        arguments["model_text"] = std::string(model);
    }
    return dump(arguments);
}

std::optional<Refusal> arguments_refusal(std::size_t size) {
    if (size <= PRAENORA_PYTHON_MAX_DOCUMENT_SIZE) {
        return std::nullopt;
    }
    return Refusal{PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   std::string(kService) + ": the request and the model's text, escaped as JSON " +
                       "for the provider's Python object, are " + std::to_string(size) +
                       " bytes: at most " + std::to_string(PRAENORA_PYTHON_MAX_DOCUMENT_SIZE),
                   json{{"limit", "arguments"},
                        {"size", size},
                        {"maximum", PRAENORA_PYTHON_MAX_DOCUMENT_SIZE},
                        {"service", kService}}};
}

std::string python_error(praenora_status status, std::string_view error_text) noexcept {
    try {
        const json document = parse(error_text);
        Refusal refusal{status, std::string(), json::object()};
        if (document.is_object()) {
            const json message = document.value("message", json());
            refusal.message = message.is_string() ? message.get<std::string>() : std::string();
            const json details = document.value("details", json::object());
            if (details.is_object()) {
                refusal.details = details;
            }
        } else {
            refusal.message =
                std::string(kService) + ": the call failed in Python: " + std::string(error_text);
        }
        // The Python core's limit of its documents, a number of bytes, refused the result.
        if (status == PRAENORA_STATUS_RESOURCE_EXHAUSTED && refusal.details.contains("limit") &&
            refusal.details.at("limit").is_number()) {
            json details = {{"limit", "result"}, {"maximum", refusal.details.at("limit")}};
            if (refusal.details.contains("size")) {
                details["size"] = refusal.details.at("size");
            }
            refusal.details = std::move(details);
        }
        return detail::sim_core::error_document(refusal);
    } catch (...) {
        return "{\"code\":" + std::to_string(status) +
               ",\"details\":{\"service\":\"praenora.sim-core\"},\"message\":\"\"}";
    }
}

std::variant<std::string, Refusal> result_document(std::string_view text) {
    const json document = parse(text);
    if (!document.is_object()) {
        return Refusal{PRAENORA_STATUS_INTERNAL,
                       std::string(kService) +
                           ": the provider's Python object returned no result document",
                       json{{"service", kService}}};
    }
    std::string canonical = dump(document);
    if (canonical.size() > kMaxResultSize) {
        return Refusal{PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                       std::string(kService) + ": the result document is " +
                           std::to_string(canonical.size()) + " bytes: at most " +
                           std::to_string(kMaxResultSize),
                       json{{"limit", "result"},
                            {"size", canonical.size()},
                            {"maximum", kMaxResultSize},
                            {"service", kService}}};
    }
    return canonical;
}

} // namespace praenora::sim_core_provider
