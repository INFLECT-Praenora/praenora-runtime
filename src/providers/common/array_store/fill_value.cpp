#include "array_store/fill_value.hpp"

#include <praenora/sdk/array.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <string_view>

namespace praenora::detail::array_store {

namespace {

using json = nlohmann::json;

template <class T> std::string bytes_of(T value) {
    std::string bytes(sizeof value, '\0');
    std::memcpy(bytes.data(), &value, sizeof value);
    return bytes;
}

template <class T> std::optional<std::string> integer(const json& value) {
    using Limits = std::numeric_limits<T>;
    if (!value.is_number_integer()) {
        return std::nullopt;
    }
    if (!value.is_number_unsigned() && value.get<std::int64_t>() < 0) {
        if constexpr (Limits::is_signed) {
            const auto number = value.get<std::int64_t>();
            if (number >= static_cast<std::int64_t>(Limits::min())) {
                return bytes_of(static_cast<T>(number));
            }
        }
        return std::nullopt;
    }
    const auto number = value.get<std::uint64_t>();
    if (number > static_cast<std::uint64_t>(Limits::max())) {
        return std::nullopt;
    }
    return bytes_of(static_cast<T>(number));
}

// `value`, which is not negative, rounded to an integer, a tie to the even one. Not
// std::nearbyint, which follows the thread's rounding mode.
double round_to_even(double value) noexcept {
    const double below = std::floor(value);
    const double rest = value - below;
    const bool up = rest > 0.5 || (rest == 0.5 && std::fmod(below, 2.0) != 0.0);
    return up ? below + 1.0 : below;
}

// The bits of `number`, which is finite, as an IEEE 754 binary16 number, or nothing when it rounds
// to infinity.
std::optional<std::uint16_t> half_bits(double number) noexcept {
    const std::uint32_t sign = std::signbit(number) ? 0x8000U : 0U;
    const double magnitude = std::fabs(number);
    if (magnitude >= 65520.0) { // half way between the largest number, 65504, and 2^16
        return std::nullopt;
    }
    std::uint32_t bits = 0;
    if (magnitude < std::ldexp(1.0, -14)) { // zero or subnormal: a multiple of 2^-24
        bits = static_cast<std::uint32_t>(round_to_even(std::ldexp(magnitude, 24)));
    } else {
        int exponent = 0;
        std::frexp(magnitude, &exponent); // magnitude = m * 2^exponent, 0.5 <= m < 1
        const double digits = round_to_even(std::ldexp(magnitude, 11 - exponent)); // 1024 to 2048
        // Digits of 2048 carry into the exponent, as they should.
        bits = (static_cast<std::uint32_t>(exponent + 14) << 10U) +
               (static_cast<std::uint32_t>(digits) - 1024U);
    }
    return static_cast<std::uint16_t>(sign | bits);
}

std::optional<std::string> finite(std::uint32_t dtype, double number) {
    switch (dtype) {
    case PRAENORA_DTYPE_FLOAT16: {
        const std::optional<std::uint16_t> bits = half_bits(number);
        return bits ? std::optional<std::string>(bytes_of(*bits)) : std::nullopt;
    }
    case PRAENORA_DTYPE_FLOAT32:
        // Half way between the largest float and 2^128.
        if (std::fabs(number) >= std::ldexp(2.0 - std::ldexp(1.0, -24), 127)) {
            return std::nullopt;
        }
        return bytes_of(static_cast<float>(number));
    default:
        return bytes_of(number);
    }
}

// The bytes of a floating-point number from its bits, whose size is that of the type.
std::string from_bits(std::uint32_t dtype, std::uint64_t bits) {
    switch (dtype) {
    case PRAENORA_DTYPE_FLOAT16:
        return bytes_of(static_cast<std::uint16_t>(bits));
    case PRAENORA_DTYPE_FLOAT32:
        return bytes_of(static_cast<std::uint32_t>(bits));
    default:
        return bytes_of(bits);
    }
}

// The bits of NaN, Infinity and -Infinity by type.
std::optional<std::uint64_t> special_bits(std::uint32_t dtype, std::string_view name) noexcept {
    const int which = name == "NaN" ? 0 : name == "Infinity" ? 1 : name == "-Infinity" ? 2 : 3;
    if (which == 3) {
        return std::nullopt;
    }
    constexpr std::uint64_t kHalf[] = {0x7E00U, 0x7C00U, 0xFC00U};
    constexpr std::uint64_t kFloat[] = {0x7FC00000U, 0x7F800000U, 0xFF800000U};
    constexpr std::uint64_t kDouble[] = {0x7FF8000000000000U, 0x7FF0000000000000U,
                                         0xFFF0000000000000U};
    switch (dtype) {
    case PRAENORA_DTYPE_FLOAT16:
        return kHalf[which];
    case PRAENORA_DTYPE_FLOAT32:
        return kFloat[which];
    default:
        return kDouble[which];
    }
}

// "0x" and two hexadecimal digits for each byte of the type.
std::optional<std::uint64_t> written_bits(std::uint32_t dtype, std::string_view text) noexcept {
    if (text.size() != 2 + 2 * praenora_dtype_size(dtype) || text.substr(0, 2) != "0x") {
        return std::nullopt;
    }
    std::uint64_t bits = 0;
    for (const char c : text.substr(2)) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<unsigned>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<unsigned>(c - 'a') + 10U;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<unsigned>(c - 'A') + 10U;
        } else {
            return std::nullopt;
        }
        bits = bits << 4U | digit;
    }
    return bits;
}

std::optional<std::string> floating(std::uint32_t dtype, const json& value, FillFrom from) {
    if (value.is_number()) {
        return finite(dtype, value.get<double>());
    }
    if (value.is_string()) {
        const std::string& text = value.get_ref<const std::string&>();
        std::optional<std::uint64_t> bits = special_bits(dtype, text);
        if (!bits && from == FillFrom::metadata) {
            bits = written_bits(dtype, text);
        }
        if (bits) {
            return from_bits(dtype, *bits);
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<std::string> fill_element(std::uint32_t dtype, const json& value, FillFrom from) {
    switch (dtype) {
    case PRAENORA_DTYPE_BOOL:
        return value.is_boolean() ? std::optional<std::string>(bytes_of(static_cast<std::uint8_t>(
                                        value.get<bool>() ? 1 : 0)))
                                  : std::nullopt;
    case PRAENORA_DTYPE_INT8:
        return integer<std::int8_t>(value);
    case PRAENORA_DTYPE_INT16:
        return integer<std::int16_t>(value);
    case PRAENORA_DTYPE_INT32:
        return integer<std::int32_t>(value);
    case PRAENORA_DTYPE_INT64:
        return integer<std::int64_t>(value);
    case PRAENORA_DTYPE_UINT8:
        return integer<std::uint8_t>(value);
    case PRAENORA_DTYPE_UINT16:
        return integer<std::uint16_t>(value);
    case PRAENORA_DTYPE_UINT32:
        return integer<std::uint32_t>(value);
    case PRAENORA_DTYPE_UINT64:
        return integer<std::uint64_t>(value);
    case PRAENORA_DTYPE_FLOAT16:
    case PRAENORA_DTYPE_FLOAT32:
    case PRAENORA_DTYPE_FLOAT64:
        return floating(dtype, value, from);
    case PRAENORA_DTYPE_COMPLEX64:
    case PRAENORA_DTYPE_COMPLEX128: {
        if (!value.is_array() || value.size() != 2) {
            return std::nullopt;
        }
        const std::uint32_t part =
            dtype == PRAENORA_DTYPE_COMPLEX64 ? PRAENORA_DTYPE_FLOAT32 : PRAENORA_DTYPE_FLOAT64;
        const std::optional<std::string> real = floating(part, value[0], from);
        const std::optional<std::string> imaginary = floating(part, value[1], from);
        return real && imaginary ? std::optional<std::string>(*real + *imaginary) : std::nullopt;
    }
    default:
        return std::nullopt;
    }
}

json default_fill_value(std::uint32_t dtype) {
    switch (dtype) {
    case PRAENORA_DTYPE_BOOL:
        return false;
    case PRAENORA_DTYPE_FLOAT16:
    case PRAENORA_DTYPE_FLOAT32:
    case PRAENORA_DTYPE_FLOAT64:
        return "NaN";
    case PRAENORA_DTYPE_COMPLEX64:
    case PRAENORA_DTYPE_COMPLEX128:
        return json::array({"NaN", "NaN"});
    default:
        return 0;
    }
}

} // namespace praenora::detail::array_store
