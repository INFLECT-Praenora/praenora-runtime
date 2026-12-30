// How a call of praenora.array-store@0 fails, and what every function of the service's table does
// with a failure (docs/specs/array-store-service.md, "Conventions"): the status, the error
// document, the sinks, and the text that may stand in a document.
//
// Internal, C++17 with the module SDK's C headers and nlohmann/json; never installed. Used by
// every provider of the service in this repository.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_FAILURE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_FAILURE_HPP

#include <praenora/sdk/array_store.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <exception>
#include <new>
#include <optional>
#include <string>
#include <string_view>

namespace praenora::detail::array_store {

using json = nlohmann::json;

constexpr const char* kService = PRAENORA_ARRAY_STORE_SERVICE;

// A call that fails: its status, and the message and details of its error document. fail() and the
// functions below make one whose details hold "service".
struct Failure {
    praenora_status code;
    std::string message;
    json details;
};

// Throws a Failure; the message is prefixed with the service's name.
[[noreturn]] void fail(praenora_status code, const std::string& message,
                       json details = json::object());

// INVALID_ARGUMENT with details.pointer.
[[noreturn]] void invalid(const json::json_pointer& pointer, const std::string& message);

// RESOURCE_EXHAUSTED with details.limit and details.maximum, and details.size when the size is
// known exactly.
[[noreturn]] void exhausted(const char* limit, std::optional<std::uint64_t> size,
                            std::uint64_t maximum, const std::string& message);

// Whether `text` is valid UTF-8 (no overlong forms, surrogates or code points above U+10FFFF).
bool is_utf8(std::string_view text) noexcept;

// Canonical JSON (compact, keys sorted), with any text that is not valid UTF-8 replaced by U+FFFD.
std::string dump(const json& document);

inline bool usable(const praenora_sink* sink) noexcept {
    return sink != nullptr && sink->write != nullptr;
}

inline bool readable(praenora_bytes bytes) noexcept {
    return bytes.data != nullptr || bytes.size == 0;
}

// Writes `text` to `sink`; a refused write fails the call with the status that the sink returned.
void write_to(praenora_sink* sink, const std::string& text, const char* what);

// Writes the error document, when error_json takes it.
void write_error(praenora_sink* error_json, const Failure& failure) noexcept;

// The failure that the exception being handled stands for; call it in a catch block only.
Failure current_failure() noexcept;

// Runs `body`, turning what it throws into a status and an error document. A NULL error_json, or
// one without a write function, is INVALID_ARGUMENT, and nothing is written.
template <class Body> praenora_status guarded(praenora_sink* error_json, Body&& body) noexcept {
    if (!usable(error_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    try {
        body();
        return PRAENORA_STATUS_OK;
    } catch (...) {
        const Failure failure = current_failure();
        write_error(error_json, failure);
        return failure.code;
    }
}

// Logs `message` at debug level through the calling instance's host, when it can and wants it.
void log_debug(const praenora_host_api* host, const std::string& message);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_FAILURE_HPP
