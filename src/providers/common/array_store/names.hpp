// The names that a module may give a store or an array (docs/specs/array-store-service.md,
// "Names"): one path segment that every platform accepts, so that a store written on one platform
// can be copied to another.
//
// Internal, C++17 standard library only; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_NAMES_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_NAMES_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace praenora::detail::array_store {

enum class NameOf { store, array };

// `text` with its ASCII letters in lower case: names that are equal so are one name for a file
// system that does not tell cases apart.
std::string lower_case(std::string_view text);

// The last segment of `path` as UTF-8 text, or nothing when it has no such form: Windows allows a
// name that holds half of a surrogate pair. POSIX, where a name is bytes, gives them as they are.
std::optional<std::string> file_name(const std::filesystem::path& path);

// Why `name` is not allowed, or an empty string.
std::string name_error(std::string_view name, NameOf what);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_NAMES_HPP
