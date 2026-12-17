// Praenora module SDK: reading what the `href` of a model names, and checking it against its
// `sha256` (the items of pmp.model-set and pmp.candidate-set; docs/specs/protocol.md, "Documents
// and schemas").
//
// An `href` is a path relative to the run's work root (`directories.work_root` of the create
// document) or a `data:` URI. read_href() checks its form and the form of `sha256`, decodes the
// `data:` URI or reads the file <work_root>/<href> whole, and compares the SHA-256 of the bytes
// with `sha256` before returning them. It reads the file as the operating system opens it,
// following symbolic links: it checks the form of the path, not where the path leads. It throws
// praenora::sdk::Error with
//   - PRAENORA_STATUS_INVALID_ARGUMENT: an `href` of neither form, or a `sha256` that is not 64
//     lower-case hexadecimal digits;
//   - PRAENORA_STATUS_DATA_INVALID: a `data:` URI whose base64 or percent escapes do not decode,
//     or bytes whose SHA-256 is not `sha256`;
//   - PRAENORA_STATUS_RESOURCE_EXHAUSTED: more than `max_bytes` bytes (64 MiB by default);
//   - PRAENORA_STATUS_NOT_FOUND: no such file;
//   - PRAENORA_STATUS_IO_ERROR: not a regular file, or one that cannot be read.
// The message is "read_href: <reason>: '<href>'", an `href` longer than 64 bytes shortened to at
// most its first 64, ending on a whole UTF-8 character, and "...", with each control character
// (U+0000 to U+001F, U+007F) shown as '?'; the details are "{}". A `data:` URI that does not
// decode is DATA_INVALID whatever its size.
//
// Header-only, C++17 standard library only. It includes the C++ adapter (module.hpp), which
// defines praenora::sdk::Error.
#ifndef PRAENORA_SDK_HREF_HPP
#define PRAENORA_SDK_HREF_HPP

#include <praenora/sdk/module.hpp>
#include <praenora/sdk/status.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace praenora::sdk {

// The most bytes read_href() returns unless it is given another limit: 64 MiB.
inline constexpr std::uintmax_t href_max_bytes = std::uintmax_t{64} << 20;

namespace detail {

// SHA-256 (FIPS 180-4).
inline constexpr std::array<std::uint32_t, 64> kSha256Constants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
    0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
    0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
    0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
    0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
    0xc67178f2U};

constexpr std::uint32_t sha256_rotr(std::uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32U - n));
}

// Processes one 64-byte block into the hash state.
inline void sha256_block(std::array<std::uint32_t, 8>& state, const unsigned char* block) noexcept {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t t = 0; t < 16; ++t) {
        w[t] = (std::uint32_t{block[4 * t]} << 24) | (std::uint32_t{block[4 * t + 1]} << 16) |
               (std::uint32_t{block[4 * t + 2]} << 8) | std::uint32_t{block[4 * t + 3]};
    }
    for (std::size_t t = 16; t < 64; ++t) {
        const std::uint32_t s0 =
            sha256_rotr(w[t - 15], 7) ^ sha256_rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
        const std::uint32_t s1 =
            sha256_rotr(w[t - 2], 17) ^ sha256_rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
        w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }
    std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (std::size_t t = 0; t < 64; ++t) {
        const std::uint32_t sum1 = sha256_rotr(e, 6) ^ sha256_rotr(e, 11) ^ sha256_rotr(e, 25);
        const std::uint32_t choose = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + sum1 + choose + kSha256Constants[t] + w[t];
        const std::uint32_t sum0 = sha256_rotr(a, 2) ^ sha256_rotr(a, 13) ^ sha256_rotr(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = sum0 + majority;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

// Why `href` is of neither form, or an empty view when it is a relative path or a `data:` URI.
// The rule is that of the schemas of pmp.model-set and pmp.candidate-set, U+0000 in a relative
// path and a line break (U+000A, U+000D) anywhere among it, checked over the whole `href`: the
// runtime's validator matches a pattern only up to a string's first U+0000. Lengths: a segment of
// a relative path at most 255 bytes, the whole path at most 4096 characters (code points of its
// UTF-8), the media type and parameters of a `data:` URI at most 256 bytes.
inline std::string_view href_form_error(std::string_view href) noexcept {
    constexpr std::size_t kDataPrefix = 5; // "data:"
    if (href.empty()) {
        return "it is empty";
    }
    if (href.find_first_of("\n\r") != std::string_view::npos) {
        return "a line break";
    }
    if (href.substr(0, kDataPrefix) == "data:") {
        const std::size_t comma = href.find(',', kDataPrefix);
        if (comma == std::string_view::npos) {
            return "a data: URI without a ','";
        }
        if (comma - kDataPrefix > 256) {
            return "the media type and parameters of a data: URI are longer than 256 bytes";
        }
        return {};
    }
    if (href.front() == '/') {
        return "an absolute path";
    }
    std::size_t characters = 0;
    for (const char c : href) {
        if ((static_cast<unsigned char>(c) & 0xC0U) != 0x80U) {
            ++characters;
        }
    }
    if (characters > 4096) {
        return "a path longer than 4096 characters";
    }
    std::size_t start = 0;
    for (bool first = true;; first = false) {
        const std::size_t slash = href.find('/', start);
        const std::string_view segment =
            href.substr(start, slash == std::string_view::npos ? slash : slash - start);
        if (segment.empty()) {
            return "an empty segment";
        }
        if (segment == "." || segment == "..") {
            return "a segment '.' or '..'";
        }
        if (segment.size() > 255) {
            return "a segment longer than 255 bytes";
        }
        for (const char c : segment) {
            if (c == '\\') {
                return "a '\\'";
            }
            if (c == '\0') {
                return "a U+0000";
            }
            if (c == ':' && first) {
                return "a ':' in the first segment, as in a URI scheme or a drive";
            }
        }
        if (slash == std::string_view::npos) {
            return {};
        }
        start = slash + 1;
    }
}

// `href` as a message shows it: whole up to 64 bytes, else its first 64 bytes or fewer, ending
// before a UTF-8 character that would be cut, and "..."; each control character (U+0000 to
// U+001F, U+007F, one byte each) as '?', so that U+0000 cannot end what() early.
inline std::string href_shown(std::string_view href) {
    constexpr std::size_t kShown = 64;
    std::size_t cut = href.size();
    if (cut > kShown) {
        cut = kShown;
        while (cut > 0 && (static_cast<unsigned char>(href[cut]) & 0xC0U) == 0x80U) {
            --cut;
        }
    }
    std::string shown(href.substr(0, cut));
    for (char& c : shown) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20U || byte == 0x7FU) {
            c = '?';
        }
    }
    if (cut < href.size()) {
        shown += "...";
    }
    return shown;
}

[[noreturn]] inline void href_fail(praenora_status code, std::string_view reason,
                                   std::string_view href) {
    std::string message = "read_href: ";
    message.append(reason);
    message.append(": '");
    message.append(href_shown(href));
    message.append("'");
    throw Error(code, std::move(message));
}

[[noreturn]] inline void href_too_large(std::uintmax_t size, std::uintmax_t max_bytes,
                                        std::string_view href) {
    href_fail(PRAENORA_STATUS_RESOURCE_EXHAUSTED,
              std::to_string(size) + " bytes, more than the limit of " + std::to_string(max_bytes),
              href);
}

inline int base64_value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

inline int hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

inline char byte_of(unsigned value) noexcept {
    return static_cast<char>(static_cast<unsigned char>(value & 0xFFU));
}

// The bytes of a `data:` URI whose form href_form_error() accepted. The whole data is checked
// before its size, so a URI that does not decode is DATA_INVALID whatever its size, and no more
// than `max_bytes` bytes are ever held.
inline std::string decode_data_uri(std::string_view href, std::uintmax_t max_bytes) {
    constexpr std::string_view kBase64 = ";base64";
    const std::size_t comma = href.find(',');
    const std::string_view media = href.substr(5, comma - 5);
    const std::string_view data = href.substr(comma + 1);
    bool base64 = media.size() >= kBase64.size();
    for (std::size_t i = 0; base64 && i < kBase64.size(); ++i) {
        char c = media[media.size() - kBase64.size() + i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        base64 = c == kBase64[i];
    }
    std::string bytes;
    if (base64) {
        if (data.size() % 4 != 0) {
            href_fail(PRAENORA_STATUS_DATA_INVALID,
                      "base64 whose length is not a multiple of 4 in a data: URI", href);
        }
        std::size_t padding = 0;
        while (padding < 2 && padding < data.size() && data[data.size() - 1 - padding] == '=') {
            ++padding;
        }
        for (std::size_t i = 0; i < data.size() - padding; ++i) {
            if (base64_value(data[i]) < 0) {
                href_fail(PRAENORA_STATUS_DATA_INVALID,
                          "a character that is not base64 in a data: URI", href);
            }
        }
        const std::size_t size = data.size() / 4 * 3 - padding;
        if (size > max_bytes) {
            href_too_large(size, max_bytes, href);
        }
        bytes.reserve(size);
        for (std::size_t i = 0; i < data.size(); i += 4) {
            unsigned group = 0;
            for (std::size_t k = 0; k < 4; ++k) {
                const int value = data[i + k] == '=' ? 0 : base64_value(data[i + k]);
                group = (group << 6) | static_cast<unsigned>(value);
            }
            const bool last = i + 4 == data.size();
            bytes.push_back(byte_of(group >> 16));
            if (!last || padding < 2) {
                bytes.push_back(byte_of(group >> 8));
            }
            if (!last || padding < 1) {
                bytes.push_back(byte_of(group));
            }
        }
        return bytes;
    }
    std::uintmax_t size = 0;
    for (std::size_t i = 0; i < data.size(); ++size) {
        if (data[i] != '%') {
            ++i;
        } else if (i + 2 < data.size() && hex_value(data[i + 1]) >= 0 &&
                   hex_value(data[i + 2]) >= 0) {
            i += 3;
        } else {
            href_fail(PRAENORA_STATUS_DATA_INVALID,
                      "a '%' without two hexadecimal digits after it in a data: URI", href);
        }
    }
    if (size > max_bytes) {
        href_too_large(size, max_bytes, href);
    }
    bytes.reserve(static_cast<std::size_t>(size));
    for (std::size_t i = 0; i < data.size(); ++i) {
        if (data[i] == '%') {
            bytes.push_back(byte_of(
                static_cast<unsigned>(hex_value(data[i + 1]) * 16 + hex_value(data[i + 2]))));
            i += 2;
        } else {
            bytes.push_back(data[i]);
        }
    }
    return bytes;
}

// The bytes of the file <work_root>/<href>, `href` a relative path that href_form_error()
// accepted.
inline std::string read_href_file(std::string_view href, const std::filesystem::path& work_root,
                                  std::uintmax_t max_bytes) {
    namespace fs = std::filesystem;
#if defined(__cpp_lib_char8_t)
    // C++20 deprecates u8path(); a path made from char8_t is read as UTF-8 there.
    const fs::path path = work_root / fs::path(std::u8string(href.begin(), href.end()));
#else
    const fs::path path = work_root / fs::u8path(href.begin(), href.end());
#endif
    std::error_code error;
    const fs::file_status status = fs::status(path, error);
    if (status.type() == fs::file_type::not_found) {
        href_fail(PRAENORA_STATUS_NOT_FOUND, "no such file", href);
    }
    if (error) {
        href_fail(PRAENORA_STATUS_IO_ERROR, "the file cannot be read (" + error.message() + ")",
                  href);
    }
    if (status.type() != fs::file_type::regular) {
        href_fail(PRAENORA_STATUS_IO_ERROR, "not a regular file", href);
    }
    const std::uintmax_t size = fs::file_size(path, error);
    if (error) {
        href_fail(PRAENORA_STATUS_IO_ERROR, "the file cannot be read (" + error.message() + ")",
                  href);
    }
    // (std::min), (...::max)(): <windows.h> without NOMINMAX defines min and max macros.
    const std::uintmax_t limit = (std::min)(
        max_bytes, static_cast<std::uintmax_t>((std::numeric_limits<std::size_t>::max)() / 2));
    if (size > limit) {
        href_too_large(size, max_bytes, href);
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        href_fail(PRAENORA_STATUS_IO_ERROR, "the file cannot be opened", href);
    }
    std::string bytes;
    bytes.reserve(static_cast<std::size_t>(size));
    std::vector<char> buffer(std::size_t{1} << 16);
    for (;;) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = static_cast<std::size_t>(in.gcount());
        if (static_cast<std::uintmax_t>(bytes.size()) + count > limit) {
            href_too_large(static_cast<std::uintmax_t>(bytes.size()) + count, max_bytes, href);
        }
        bytes.append(buffer.data(), count);
        if (!in) {
            break;
        }
    }
    if (in.bad() || !in.eof()) {
        href_fail(PRAENORA_STATUS_IO_ERROR, "the file cannot be read", href);
    }
    return bytes;
}

} // namespace detail

// The lower-case hexadecimal SHA-256 of `bytes`.
inline std::string sha256_hex(std::string_view bytes) {
    std::array<std::uint32_t, 8> state = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                                          0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    // rest is computed with % so that the compiler sees it is below 64: from bytes.size() -
    // whole, GCC 13 at -O3 cannot, and reports tail[rest] below as a write past tail's end
    // (-Wstringop-overflow).
    const std::size_t rest = bytes.size() % 64;
    const std::size_t whole = bytes.size() - rest;
    for (std::size_t i = 0; i < whole; i += 64) {
        detail::sha256_block(state, reinterpret_cast<const unsigned char*>(bytes.data()) + i);
    }
    // The rest, 0x80, zeros, and the length in bits as a big-endian 64-bit number: one block or
    // two.
    std::array<unsigned char, 128> tail{};
    for (std::size_t i = 0; i < rest; ++i) {
        tail[i] = static_cast<unsigned char>(bytes[whole + i]);
    }
    tail[rest] = 0x80U;
    const std::size_t tail_size = rest < 56 ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(bytes.size()) * 8U;
    for (std::size_t k = 0; k < 8; ++k) {
        tail[tail_size - 1 - k] = static_cast<unsigned char>((bits >> (8 * k)) & 0xFFU);
    }
    for (std::size_t i = 0; i < tail_size; i += 64) {
        detail::sha256_block(state, tail.data() + i);
    }
    constexpr char kDigits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (const std::uint32_t word : state) {
        for (unsigned shift = 32; shift > 0; shift -= 4) {
            hex.push_back(kDigits[(word >> (shift - 4)) & 0xFU]);
        }
    }
    return hex;
}

// The bytes `href` yields, a `data:` URI decoded or the file <work_root>/<href> read whole
// (symbolic links followed), after checking that their SHA-256 is `sha256`. Throws
// praenora::sdk::Error (the codes are above).
inline std::string read_href(std::string_view href, std::string_view sha256,
                             const std::filesystem::path& work_root,
                             std::uintmax_t max_bytes = href_max_bytes) {
    const std::string_view form = detail::href_form_error(href);
    if (!form.empty()) {
        detail::href_fail(PRAENORA_STATUS_INVALID_ARGUMENT,
                          "not a relative path or a data: URI (" + std::string(form) + ")", href);
    }
    bool hex = sha256.size() == 64;
    for (std::size_t i = 0; hex && i < sha256.size(); ++i) {
        hex = (sha256[i] >= '0' && sha256[i] <= '9') || (sha256[i] >= 'a' && sha256[i] <= 'f');
    }
    if (!hex) {
        detail::href_fail(PRAENORA_STATUS_INVALID_ARGUMENT,
                          "the sha256 is not 64 lower-case hexadecimal digits", href);
    }
    std::string bytes = href.substr(0, 5) == "data:"
                            ? detail::decode_data_uri(href, max_bytes)
                            : detail::read_href_file(href, work_root, max_bytes);
    const std::string digest = sha256_hex(bytes);
    if (digest != sha256) {
        detail::href_fail(PRAENORA_STATUS_DATA_INVALID,
                          "the SHA-256 of its bytes is " + digest + ", not the sha256 " +
                              std::string(sha256),
                          href);
    }
    return bytes;
}

} // namespace praenora::sdk

#endif // PRAENORA_SDK_HREF_HPP
