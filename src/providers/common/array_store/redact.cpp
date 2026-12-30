#include "array_store/redact.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace praenora::detail::array_store {

namespace {

// Whether a name goes on with `c`; a byte beyond ASCII is part of one.
bool in_name(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.' || static_cast<unsigned char>(c) >= 0x80;
}

} // namespace

std::string without_directory(const std::string& text, const std::filesystem::path& directory,
                              const std::string& name) {
    // Each directory with what replaces it, the longest first.
    std::vector<std::pair<std::string, std::string>> directories;
    std::string by = name;
    for (std::filesystem::path path = directory; path.has_relative_path();
         path = path.parent_path()) {
        directories.emplace_back(path.u8string(), by);
        directories.emplace_back(path.generic_u8string(), by);
        by += "/..";
    }
    // In one pass, so that nothing is replaced in a name that was put in: the name of a store that
    // was opened by an absolute path begins with the directories above it.
    std::string result;
    for (std::size_t at = 0; at < text.size();) {
        const auto starts = [&](const auto& each) {
            const std::size_t end = at + each.first.size();
            return text.compare(at, each.first.size(), each.first) == 0 &&
                   !in_name(text[end]); // a NUL at the end of the text
        };
        const auto found = at == 0 || !in_name(text[at - 1])
                               ? std::find_if(directories.begin(), directories.end(), starts)
                               : directories.end();
        if (found == directories.end()) {
            result += text[at++];
        } else {
            result += found->second;
            at += found->first.size();
        }
    }
    return result;
}

} // namespace praenora::detail::array_store
