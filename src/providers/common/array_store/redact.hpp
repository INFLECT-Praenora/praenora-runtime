// The text of an engine's failure, for details.engine_error of an error document, which names no
// directory of the run (docs/specs/array-store-service.md, "Conventions").
//
// Internal, C++17 standard library only; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_REDACT_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_REDACT_HPP

#include <filesystem>
#include <string>

namespace praenora::detail::array_store {

// `text` with every occurrence of the store's `directory` replaced by `name`, and of a directory
// above it by its path from there ("<name>/.."), whether written with the platform's separators or
// with '/'.
std::string without_directory(const std::string& text, const std::filesystem::path& directory,
                              const std::string& name);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_REDACT_HPP
