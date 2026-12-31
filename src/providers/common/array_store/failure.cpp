#include "array_store/failure.hpp"

#include <cstddef>
#include <filesystem>
#include <utility>

namespace praenora::detail::array_store {

void fail(praenora_status code, const std::string& message, json details) {
    details["service"] = kService;
    throw Failure{code, std::string(kService) + ": " + message, std::move(details)};
}

void invalid(const json::json_pointer& pointer, const std::string& message) {
    fail(PRAENORA_STATUS_INVALID_ARGUMENT, message, {{"pointer", pointer.to_string()}});
}

void exhausted(const char* limit, std::optional<std::uint64_t> size, std::uint64_t maximum,
               const std::string& message) {
    json details = {{"limit", limit}, {"maximum", maximum}};
    if (size) {
        details["size"] = *size;
    }
    fail(PRAENORA_STATUS_RESOURCE_EXHAUSTED, message, std::move(details));
}

bool is_utf8(std::string_view text) noexcept {
    const auto byte = [&text](std::size_t k) { return static_cast<unsigned char>(text[k]); };
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char lead = byte(i);
        std::size_t length = 1;
        unsigned char low = 0x80, high = 0xBF; // the allowed range of the second byte
        if (lead < 0x80) {
            ++i;
            continue;
        }
        if (lead >= 0xC2 && lead <= 0xDF) {
            length = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            length = 3;
            low = lead == 0xE0 ? 0xA0 : 0x80;
            high = lead == 0xED ? 0x9F : 0xBF;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            length = 4;
            low = lead == 0xF0 ? 0x90 : 0x80;
            high = lead == 0xF4 ? 0x8F : 0xBF;
        } else {
            return false;
        }
        if (length > text.size() - i || byte(i + 1) < low || byte(i + 1) > high) {
            return false;
        }
        for (std::size_t k = 2; k < length; ++k) {
            if (byte(i + k) < 0x80 || byte(i + k) > 0xBF) {
                return false;
            }
        }
        i += length;
    }
    return true;
}

std::string dump(const json& document) {
    return document.dump(-1, ' ', false, json::error_handler_t::replace);
}

void write_to(praenora_sink* sink, const std::string& text, const char* what) {
    const praenora_status status = sink->write(sink->context, text.data(), text.size());
    if (status != PRAENORA_STATUS_OK) {
        fail(status, std::string("the sink refused ") + what);
    }
}

void write_error(praenora_sink* error_json, const Failure& failure) noexcept {
    try {
        const std::string text = dump(json{
            {"code", failure.code}, {"message", failure.message}, {"details", failure.details}});
        static_cast<void>(error_json->write(error_json->context, text.data(), text.size()));
    } catch (...) {
        // Out of memory: the status alone reports the failure.
    }
}

Failure current_failure() noexcept {
    try {
        try {
            throw;
        } catch (const Failure& failure) {
            return failure;
        } catch (const std::bad_alloc&) {
            fail(PRAENORA_STATUS_RESOURCE_EXHAUSTED, "out of memory");
        } catch (const std::filesystem::filesystem_error& error) {
            // Not its what(), which names directories of the run.
            fail(PRAENORA_STATUS_IO_ERROR, error.code().message());
        } catch (const std::exception& error) {
            fail(PRAENORA_STATUS_INTERNAL, error.what());
        } catch (...) {
            fail(PRAENORA_STATUS_INTERNAL, "an unknown exception");
        }
    } catch (Failure& failure) {
        return std::move(failure);
    } catch (...) {
        // No memory for the texts either.
        return Failure{PRAENORA_STATUS_RESOURCE_EXHAUSTED, std::string(), json()};
    }
}

void log_debug(const praenora_host_api* host, const std::string& message) {
    if (host == nullptr ||
        host->struct_size < offsetof(praenora_host_api, log_enabled) + sizeof host->log_enabled ||
        host->log == nullptr || host->log_enabled == nullptr ||
        host->log_enabled(host->context, PRAENORA_LOG_DEBUG) == 0) {
        return;
    }
    host->log(host->context, PRAENORA_LOG_DEBUG, message.data(), message.size());
}

} // namespace praenora::detail::array_store
