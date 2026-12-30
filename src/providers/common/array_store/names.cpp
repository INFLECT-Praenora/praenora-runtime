#include "array_store/names.hpp"

#include <algorithm>
#include <cstddef>
#include <system_error>

namespace praenora::detail::array_store {

namespace {

constexpr std::size_t kMaxNameSize = 128;

bool allowed(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.';
}

// Whether Windows takes `stem`, in lower case and without what follows a first '.', for a device.
bool is_device(std::string_view stem) noexcept {
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") {
        return true;
    }
    return stem.size() == 4 && (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") &&
           stem[3] >= '1' && stem[3] <= '9';
}

} // namespace

std::string lower_case(std::string_view text) {
    std::string lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return lower;
}

std::optional<std::string> file_name(const std::filesystem::path& path) {
    try {
        return path.filename().u8string();
    } catch (const std::system_error&) {
        return std::nullopt;
    }
}

std::string name_error(std::string_view name, NameOf what) {
    if (name.empty()) {
        return "it is empty";
    }
    if (name.size() > kMaxNameSize) {
        return "it is longer than " + std::to_string(kMaxNameSize) + " bytes";
    }
    if (!std::all_of(name.begin(), name.end(), allowed)) {
        return "it holds something other than ASCII letters, digits, '_', '-' and '.'";
    }
    if (name.front() == '.' || name.back() == '.') {
        return "it starts or ends with '.'";
    }
    const std::string lower = lower_case(name);
    if (is_device(std::string_view(lower).substr(0, lower.find('.')))) {
        return "it is the name of a device on Windows";
    }
    constexpr std::string_view lock = ".__lock";
    if (lower.size() >= lock.size() && lower.substr(lower.size() - lock.size()) == lock) {
        return "it ends with '.__lock', as the temporary files of an engine do";
    }
    if (what == NameOf::array) {
        if (name.substr(0, 2) == "__") {
            return "it starts with '__', which Zarr reserves";
        }
        if (lower == "zarr.json") {
            return "it is the name of a store's metadata file";
        }
    }
    return {};
}

} // namespace praenora::detail::array_store
