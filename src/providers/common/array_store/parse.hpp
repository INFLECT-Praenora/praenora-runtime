// The parser of every JSON text that praenora.array-store@0 reads: the documents of its calls and
// the zarr.json files of a store (docs/specs/array-store-service.md, "Conventions").
//
// Internal, C++17 with nlohmann/json; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_PARSE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_PARSE_HPP

#include "array_store/failure.hpp"

#include <string>
#include <string_view>

namespace praenora::detail::array_store {

// Parses text that is a strict JSON object, nested at most 128 deep and without a member given
// twice, in time linear in its size. Throws Failure (invalid()): `what` names the text in the
// message, and `root` is the pointer.
json parse_object(std::string_view text, const std::string& what,
                  const json::json_pointer& root = json::json_pointer());

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_PARSE_HPP
