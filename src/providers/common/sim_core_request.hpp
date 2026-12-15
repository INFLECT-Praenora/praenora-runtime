// The request checks that every provider of praenora.sim-core@0 shares, so that each refuses the
// same requests with the same status and the same details.pointer (docs/specs/sim-core-service.md):
// the sizes of the request and the model, the request's members and their types, the rules of the
// model's bytes and of its text, and the size of the time grid. What depends on the provider (the
// model kinds and engines it offers) is not checked here: it is checked against the provider's own
// describe. The rules of the text read it alone, with no parser: they refuse SBML text that is not
// a document or that has a document type declaration, and Antimony text that is XML or that
// imports a file, as the simulation service and the model conversion service refuse such text, so
// that no engine reads a file or an address that the text names (the check of imports is the
// antimony provider's, antimony_import_check.hpp).
// Used by the fixture provider test-sim-core (tests/fixtures/providers/test-sim-core) and the
// provider sim-core (src/providers/sim-core), and tested in unit/sim_core_request_test.cpp.
//
// Internal, header-only C++17 with the module SDK's C headers and nlohmann/json; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_SIM_CORE_REQUEST_HPP
#define PRAENORA_PROVIDERS_COMMON_SIM_CORE_REQUEST_HPP

#include "antimony_import_check.hpp"

#include <praenora/sdk/sim_core.h>

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace praenora::detail::sim_core {

// The model a request names: its kind ("sbml", "antimony", "composite" or "curated"), and for the
// kinds that name a model, its id (a composite's id, a curated model's slug) and, for "curated"
// only, its scenario.
struct ModelSpec {
    std::string kind;
    std::optional<std::string> id;
    std::optional<std::string> scenario;
};

// A request that passed the checks: the model it names, the request document as parsed (its
// members unchanged, so a member the request leaves out is left out here too) and the number of
// points of its time grid, max(2, round(duration / interval) + 1) with the defaults of the
// library, a duration of 3600 and an interval of 60 (docs/specs/sim-core-service.md).
struct Request {
    ModelSpec model;
    nlohmann::json document;
    std::uint64_t points = 0;
};

// A request a check refused: the status, the message and the details of the error document.
// details is an object that holds "service": "praenora.sim-core".
struct Refusal {
    praenora_status code;
    std::string message;
    nlohmann::json details;
};

namespace request_checks {

using json = nlohmann::json;

constexpr const char* kService = PRAENORA_SIM_CORE_SERVICE;
constexpr double kDefaultDuration = 3600.0;
constexpr double kDefaultInterval = 60.0;

// The largest whole number that a double holds exactly (2^53): a larger grid is refused without
// its size.
constexpr double kExactLimit = 9007199254740992.0;

struct Stop {
    Refusal refusal;
};

[[noreturn]] inline void refuse(praenora_status code, const std::string& message,
                                json details = json::object()) {
    details["service"] = kService;
    throw Stop{Refusal{code, std::string(kService) + ": " + message, std::move(details)}};
}

// The request is wrong at `pointer`: INVALID_ARGUMENT with details.pointer.
[[noreturn]] inline void invalid(const json::json_pointer& pointer, const std::string& message) {
    refuse(PRAENORA_STATUS_INVALID_ARGUMENT, message, json{{"pointer", pointer.to_string()}});
}

inline std::string where(const json::json_pointer& pointer) {
    return pointer.empty() ? std::string("the request") : pointer.to_string();
}

inline bool readable(praenora_bytes bytes) noexcept {
    return bytes.data != nullptr || bytes.size == 0;
}

inline bool is_text_kind(const std::string& kind) noexcept {
    return kind == "sbml" || kind == "antimony";
}

inline bool is_named_kind(const std::string& kind) noexcept {
    return kind == "composite" || kind == "curated";
}

// A string member: a non-empty string.
inline std::string read_name(const json& value, const json::json_pointer& pointer) {
    if (!value.is_string()) {
        invalid(pointer, where(pointer) + " is not a string");
    }
    const std::string& text = value.get_ref<const std::string&>();
    if (text.empty()) {
        invalid(pointer, where(pointer) + " is empty");
    }
    return text;
}

// A number that is finite. (The parser refuses a number that no double holds, so this check only
// guards against a parser that reads such a number as infinity.)
inline double read_finite(const json& value, const json::json_pointer& pointer) {
    if (!value.is_number()) {
        invalid(pointer, where(pointer) + " is not a number");
    }
    const double number = value.get<double>();
    if (!std::isfinite(number)) {
        invalid(pointer, where(pointer) + " is not a finite number");
    }
    return number;
}

inline double read_positive(const json& value, const json::json_pointer& pointer) {
    const double number = read_finite(value, pointer);
    if (!(number > 0.0)) {
        invalid(pointer, where(pointer) + " is not greater than 0");
    }
    return number;
}

inline void check_members(const json& object, const json::json_pointer& pointer,
                          std::initializer_list<const char*> known) {
    // nlohmann/json keeps an object's members in the order of their names (UTF-8 bytes): the
    // first unknown member reported is the first by name.
    for (const auto& item : object.items()) {
        bool found = false;
        for (const char* name : known) {
            found = found || item.key() == name;
        }
        if (!found) {
            invalid(pointer / item.key(), "the request has an unknown member " +
                                              (pointer / item.key()).to_string());
        }
    }
}

inline ModelSpec read_model(const json& document) {
    const json::json_pointer root;
    const json::json_pointer pointer = root / "model";
    if (!document.contains("model")) {
        invalid(pointer, "the request has no /model");
    }
    const json& model = document.at("model");
    if (!model.is_object()) {
        invalid(pointer, "/model is not an object");
    }
    check_members(model, pointer, {"kind", "id", "scenario"});
    ModelSpec spec;
    const json::json_pointer kind_pointer = pointer / "kind";
    if (!model.contains("kind")) {
        invalid(kind_pointer, "/model has no /model/kind");
    }
    if (!model.at("kind").is_string() ||
        !(is_text_kind(model.at("kind").get_ref<const std::string&>()) ||
          is_named_kind(model.at("kind").get_ref<const std::string&>()))) {
        invalid(kind_pointer, "/model/kind is not one of sbml, antimony, composite, curated");
    }
    spec.kind = model.at("kind").get<std::string>();
    const json::json_pointer id_pointer = pointer / "id";
    if (model.contains("id")) {
        spec.id = read_name(model.at("id"), id_pointer);
        if (is_text_kind(spec.kind)) {
            invalid(id_pointer, "/model/id is not allowed with the kind " + spec.kind +
                                    ": the model is the text");
        }
    } else if (is_named_kind(spec.kind)) {
        invalid(id_pointer, "/model/id is required with the kind " + spec.kind);
    }
    const json::json_pointer scenario_pointer = pointer / "scenario";
    if (model.contains("scenario")) {
        spec.scenario = read_name(model.at("scenario"), scenario_pointer);
        if (spec.kind != "curated") {
            invalid(scenario_pointer,
                    "/model/scenario is allowed only with the kind curated, not " + spec.kind);
        }
    }
    return spec;
}

inline void check_observables(const json& value, const json::json_pointer& pointer) {
    if (!value.is_array()) {
        invalid(pointer, where(pointer) + " is not an array");
    }
    std::set<std::string> seen;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const json::json_pointer element = pointer / i;
        const std::string name = read_name(value[i], element);
        if (!seen.insert(name).second) {
            invalid(element, where(element) + " repeats the observable '" + name + "'");
        }
    }
}

inline void check_parameters(const json& value, const json::json_pointer& pointer) {
    if (!value.is_object()) {
        invalid(pointer, where(pointer) + " is not an object");
    }
    for (const auto& item : value.items()) {
        static_cast<void>(read_finite(item.value(), pointer / item.key()));
    }
}

inline void check_verify(const json& value, const json::json_pointer& pointer) {
    if (!value.is_array()) {
        invalid(pointer, where(pointer) + " is not an array");
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (!value[i].is_string()) {
            invalid(pointer / i, where(pointer / i) + " is not a string");
        }
    }
}

inline void check_bounds(const json& value, const json::json_pointer& pointer) {
    if (!value.is_object()) {
        invalid(pointer, where(pointer) + " is not an object");
    }
    for (const auto& item : value.items()) {
        const json::json_pointer entry = pointer / item.key();
        if (!item.value().is_array() || item.value().size() != 2) {
            invalid(entry, where(entry) + " is not an array [lower, upper] of two entries");
        }
        for (std::size_t i = 0; i < 2; ++i) {
            if (!item.value()[i].is_null()) {
                static_cast<void>(read_finite(item.value()[i], entry / i));
            }
        }
    }
}

// The members after "model", in this order. Returns the duration and the interval as given, when
// they are.
inline void check_members_after_model(const json& document, std::optional<double>& duration,
                                      std::optional<double>& interval) {
    const json::json_pointer root;
    if (document.contains("duration")) {
        duration = read_positive(document.at("duration"), root / "duration");
    }
    if (document.contains("interval")) {
        interval = read_positive(document.at("interval"), root / "interval");
    }
    if (document.contains("observables")) {
        check_observables(document.at("observables"), root / "observables");
    }
    if (document.contains("engine")) {
        static_cast<void>(read_name(document.at("engine"), root / "engine"));
    }
    if (document.contains("parameters")) {
        check_parameters(document.at("parameters"), root / "parameters");
    }
    if (document.contains("verify")) {
        check_verify(document.at("verify"), root / "verify");
    }
    if (document.contains("bounds")) {
        check_bounds(document.at("bounds"), root / "bounds");
    }
    if (document.contains("cross_engine")) {
        static_cast<void>(read_name(document.at("cross_engine"), root / "cross_engine"));
    }
    if (document.contains("tolerance")) {
        static_cast<void>(read_positive(document.at("tolerance"), root / "tolerance"));
    }
    if (duration && interval && *interval > *duration) {
        invalid(root / "interval", "/interval is larger than /duration");
    }
}

// The length of the valid UTF-8 sequence that starts at text[i], or 0 where there is none:
// overlong forms, surrogates and code points above U+10FFFF are not valid.
inline std::size_t utf8_length(std::string_view text, std::size_t i) noexcept {
    const auto byte = [&](std::size_t k) { return static_cast<unsigned char>(text[k]); };
    const unsigned char lead = byte(i);
    if (lead < 0x80) {
        return 1;
    }
    std::size_t length = 0;
    unsigned char low = 0x80;
    unsigned char high = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF) {
        length = 2;
    } else if (lead == 0xE0) {
        length = 3;
        low = 0xA0;
    } else if (lead == 0xED) {
        length = 3;
        high = 0x9F;
    } else if (lead >= 0xE1 && lead <= 0xEF) {
        length = 3;
    } else if (lead == 0xF0) {
        length = 4;
        low = 0x90;
    } else if (lead >= 0xF1 && lead <= 0xF3) {
        length = 4;
    } else if (lead == 0xF4) {
        length = 4;
        high = 0x8F;
    } else {
        return 0;
    }
    if (i + length > text.size() || byte(i + 1) < low || byte(i + 1) > high) {
        return 0;
    }
    for (std::size_t k = 2; k < length; ++k) {
        if (byte(i + k) < 0x80 || byte(i + k) > 0xBF) {
            return 0;
        }
    }
    return length;
}

// The model's text: not empty, valid UTF-8, no NUL byte.
inline void check_model_text(std::string_view text) {
    if (text.empty()) {
        refuse(PRAENORA_STATUS_INVALID_ARGUMENT, "the model's text is empty",
               json{{"reason", "model-text"}, {"problem", "empty"}});
    }
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '\0') {
            refuse(PRAENORA_STATUS_INVALID_ARGUMENT,
                   "the model's text holds a NUL byte at offset " + std::to_string(i),
                   json{{"reason", "model-text"}, {"problem", "nul"}, {"offset", i}});
        }
        const std::size_t length = utf8_length(text, i);
        if (length == 0) {
            refuse(PRAENORA_STATUS_INVALID_ARGUMENT,
                   "the model's text is not valid UTF-8 at offset " + std::to_string(i),
                   json{{"reason", "model-text"}, {"problem", "utf8"}, {"offset", i}});
        }
        i += length;
    }
}

// Space, tab, line feed, vertical tab, form feed and carriage return.
inline bool is_white_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' || ch == '\r';
}

// The position of the first character other than white space, after an optional UTF-8 byte order
// mark, or the text's size when there is none.
inline std::size_t first_markup(std::string_view text) noexcept {
    constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";
    std::size_t at = text.substr(0, kByteOrderMark.size()) == kByteOrderMark ? kByteOrderMark.size()
                                                                              : 0;
    while (at < text.size() && is_white_space(text[at])) {
        ++at;
    }
    return at;
}

// Whether `text` holds "<!doctype" in any case of letters.
inline bool holds_document_type(std::string_view text) noexcept {
    constexpr std::string_view kDoctype = "<!doctype";
    for (std::size_t i = 0; i + kDoctype.size() <= text.size(); ++i) {
        bool found = true;
        for (std::size_t k = 0; k < kDoctype.size() && found; ++k) {
            char ch = text[i + k];
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
            found = ch == kDoctype[k];
        }
        if (found) {
            return true;
        }
    }
    return false;
}

// A model's text that a rule refuses: DATA_INVALID, details.reason "model" (as the simulation
// service refuses a model text) and details.rule, the rule's name (as the model conversion service
// names the rule that refused a source).
[[noreturn]] inline void refuse_text(const char* rule, const std::string& why) {
    refuse(PRAENORA_STATUS_DATA_INVALID, why, json{{"reason", "model"}, {"rule", rule}});
}

// The rules of the model's text, which read the text alone, in order. For "sbml": "not_document",
// a text whose first character other than white space, after an optional byte order mark, is not
// '<' (the text is the document, never a path or a URI that an engine would read); then
// "document_type", a text that holds a document type declaration (<!DOCTYPE, in any case of
// letters), which can declare entities that name files. For "antimony": "xml", a text whose first
// character other than white space, after an optional byte order mark, is '<' (an XML document,
// which an engine would read as SBML outside these rules); then the check of imports: "import", a
// text that imports a file, or "unterminated", a block comment, a string or a block that it does
// not close.
inline void check_text_rules(const std::string& kind, std::string_view text) {
    const std::size_t at = first_markup(text);
    const bool markup = at < text.size() && text[at] == '<';
    if (kind == "sbml") {
        if (!markup) {
            refuse_text("not_document",
                        "the sbml model's text does not start with '<': it must be the document's "
                        "text, never a path or a URI");
        }
        if (holds_document_type(text)) {
            refuse_text("document_type",
                        "the sbml model's text has a document type declaration (<!DOCTYPE), which "
                        "can declare entities that name files");
        }
        return;
    }
    if (markup) {
        refuse_text("xml", "the antimony model's text is an XML document, which would be read as "
                           "SBML; send it as a model of the kind sbml");
    }
    const std::string rule = praenora::providers::antimony_import_rule(text);
    if (rule == "import") {
        refuse_text("import", "the antimony model's text imports a file, which would be read");
    }
    if (rule == "unterminated") {
        refuse_text("unterminated", "the antimony model's text does not close a block comment, a "
                                    "string or a triple-backtick block");
    }
}

// Round half to even, as Python's round() does, whatever the floating-point rounding mode.
inline double round_half_even(double value) noexcept {
    double whole = std::floor(value);
    const double fraction = value - whole;
    if (fraction > 0.5 || (fraction == 0.5 && std::fmod(whole, 2.0) != 0.0)) {
        whole += 1.0;
    }
    return whole;
}

// max(2, round(duration / interval) + 1) points, at most PRAENORA_SIM_CORE_MAX_POINTS.
inline std::uint64_t grid_points(std::optional<double> duration, std::optional<double> interval) {
    const double span = duration.value_or(kDefaultDuration);
    const double step = interval.value_or(kDefaultInterval);
    double points = round_half_even(span / step) + 1.0;
    if (points < 2.0) {
        points = 2.0;
    }
    if (!(points <= static_cast<double>(PRAENORA_SIM_CORE_MAX_POINTS))) {
        json details = {{"limit", "points"}, {"maximum", PRAENORA_SIM_CORE_MAX_POINTS}};
        std::string message = "the time grid holds more than " +
                              std::to_string(PRAENORA_SIM_CORE_MAX_POINTS) + " points";
        if (points <= kExactLimit) {
            details["size"] = static_cast<std::uint64_t>(points);
            message = "the time grid holds " + std::to_string(static_cast<std::uint64_t>(points)) +
                      " points: at most " + std::to_string(PRAENORA_SIM_CORE_MAX_POINTS);
        }
        refuse(PRAENORA_STATUS_RESOURCE_EXHAUSTED, message, std::move(details));
    }
    return static_cast<std::uint64_t>(points);
}

inline void check_size(std::size_t size, std::size_t maximum, const char* what) {
    if (size > maximum) {
        refuse(PRAENORA_STATUS_RESOURCE_EXHAUSTED,
               std::string("the ") + what + " holds " + std::to_string(size) +
                   " bytes: at most " + std::to_string(maximum),
               json{{"limit", what}, {"size", size}, {"maximum", maximum}});
    }
}

inline Request check(praenora_bytes request_json, praenora_bytes model) {
    if (!readable(request_json) || !readable(model)) {
        refuse(PRAENORA_STATUS_INVALID_ARGUMENT, "bytes have a size and no data");
    }
    check_size(request_json.size, PRAENORA_SIM_CORE_MAX_REQUEST_SIZE, "request");
    check_size(model.size, PRAENORA_SIM_CORE_MAX_MODEL_SIZE, "model");

    const json::json_pointer root;
    json document = json::parse(request_json.data, request_json.data + request_json.size, nullptr,
                                false);
    if (document.is_discarded()) {
        invalid(root, "the request is not valid JSON (a number that no double holds, such as "
                      "1e999, is not valid either)");
    }
    if (!document.is_object()) {
        invalid(root, "the request is not a JSON object");
    }
    check_members(document, root,
                  {"model", "duration", "interval", "observables", "engine", "parameters", "verify",
                   "bounds", "cross_engine", "tolerance"});
    Request request;
    request.model = read_model(document);
    std::optional<double> duration;
    std::optional<double> interval;
    check_members_after_model(document, duration, interval);

    const std::string_view text =
        model.size == 0 ? std::string_view() : std::string_view(model.data, model.size);
    if (is_text_kind(request.model.kind)) {
        check_model_text(text);
        check_text_rules(request.model.kind, text);
    } else if (!text.empty()) {
        invalid(root / "model", "the kind " + request.model.kind +
                                    " names its model: the model's bytes must be empty");
    }
    request.points = grid_points(duration, interval);
    request.document = std::move(document);
    return request;
}

// A refusal that no check made: what went wrong in a check itself. Never throws.
inline Refusal failure(praenora_status code, const char* what) noexcept {
    try {
        return Refusal{code, std::string(kService) + ": " + what,
                       json{{"service", kService}}};
    } catch (...) {
        return Refusal{code, std::string(), json()};
    }
}

} // namespace request_checks

// Checks a request and its model: in this order, the arguments, the size of the request and of the
// model (RESOURCE_EXHAUSTED, details.limit "request" or "model"), the request as a JSON object,
// its unknown members (the first by name), the model's kind, id and scenario, the other members
// and their types (INVALID_ARGUMENT, details.pointer), the model's bytes (INVALID_ARGUMENT:
// details.reason "model-text" for text that is empty, holds a NUL byte or is not UTF-8, or
// details.pointer "/model" for bytes where the kind has none), the rules of the model's text
// (DATA_INVALID, details.reason "model" and details.rule: "not_document" or "document_type" for
// sbml, "xml", "import" or "unterminated" for antimony) and the number of points of the time grid
// (RESOURCE_EXHAUSTED, details.limit "points"). Never throws.
inline std::variant<Request, Refusal> check_request(praenora_bytes request_json,
                                                    praenora_bytes model) noexcept {
    try {
        return request_checks::check(request_json, model);
    } catch (request_checks::Stop& stop) {
        return std::move(stop.refusal);
    } catch (const std::bad_alloc&) {
        return request_checks::failure(PRAENORA_STATUS_RESOURCE_EXHAUSTED, "out of memory");
    } catch (...) {
        return request_checks::failure(PRAENORA_STATUS_INTERNAL, "the request check failed");
    }
}

// The error document of a refusal, canonical JSON: {"code", "details", "message"}, compact, keys
// sorted, text that is not valid UTF-8 replaced by U+FFFD. details always holds "service".
inline std::string error_document(const Refusal& refusal) {
    nlohmann::json details =
        refusal.details.is_object() ? refusal.details : nlohmann::json::object();
    details["service"] = request_checks::kService;
    const nlohmann::json document = {{"code", static_cast<int>(refusal.code)},
                                     {"message", refusal.message},
                                     {"details", std::move(details)}};
    return document.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

} // namespace praenora::detail::sim_core

#endif // PRAENORA_PROVIDERS_COMMON_SIM_CORE_REQUEST_HPP
