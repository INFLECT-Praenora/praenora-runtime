// The fill value of an array, as Zarr v3 writes it in JSON and as the element it stands for
// (https://zarr-specs.readthedocs.io, data types): a boolean; an integer within the data type's
// range; a number, "NaN", "Infinity" or "-Infinity"; for a complex type, an array of two of these.
// Stored metadata may besides give the bits of a floating-point number, "0x7fc00000".
//
// Internal, C++17 with nlohmann/json; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_FILL_VALUE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_FILL_VALUE_HPP

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace praenora::detail::array_store {

enum class FillFrom { module, metadata };

// The bytes of the element of type `dtype` (a PRAENORA_DTYPE_* value) that `value` stands for, in
// the machine's byte order, or nothing when `value` is none of that type: a number that rounds to
// infinity in the type is none. The bits of a floating-point number are taken from metadata only.
std::optional<std::string> fill_element(std::uint32_t dtype, const nlohmann::json& value,
                                        FillFrom from);

// What an array reads as where nothing was written, when the module does not say: "NaN" for a
// floating-point type, two of them for a complex one, false for bool and 0 for an integer type.
nlohmann::json default_fill_value(std::uint32_t dtype);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_FILL_VALUE_HPP
