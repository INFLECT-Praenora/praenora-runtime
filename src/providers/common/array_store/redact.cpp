#include "array_store/redact.hpp"

#include <cstddef>

namespace praenora::detail::array_store {

namespace {

// Whether a name goes on with `c`; a byte beyond ASCII is part of one.
bool in_name(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.' || static_cast<unsigned char>(c) >= 0x80;
}

// Replaces `path` in `text` where it is the whole of a path or its first names.
void replace(std::string& text, const std::string& path, const std::string& by) {
    for (std::size_t at = 0; (at = text.find(path, at)) != std::string::npos;) {
        const std::size_t end = at + path.size();
        const bool starts = at == 0 || !in_name(text[at - 1]);
        const bool ends = end == text.size() || !in_name(text[end]);
        if (starts && ends) {
            text.replace(at, path.size(), by);
            at += by.size();
        } else {
            ++at;
        }
    }
}

} // namespace

std::string without_directory(std::string text, const std::filesystem::path& directory,
                              const std::string& name) {
    std::string by = name;
    for (std::filesystem::path path = directory; path.has_relative_path();
         path = path.parent_path()) {
        replace(text, path.u8string(), by);
        replace(text, path.generic_u8string(), by);
        by += "/..";
    }
    return text;
}

} // namespace praenora::detail::array_store
