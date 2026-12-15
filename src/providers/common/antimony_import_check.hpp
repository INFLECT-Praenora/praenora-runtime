// The check of imports in an Antimony source: libAntimony opens the file that an `import` names, so
// a provider that hands Antimony text to libAntimony refuses a source that holds one
// (docs/specs/model-conversion-service.md, the antimony provider's rule `import`). Used by the
// antimony provider (src/providers/antimony, its rules of format "antimony") and by the request
// checks that every provider of praenora.sim-core@0 shares (sim_core_request.hpp), so that both
// services refuse the same sources; tested in unit/antimony_source_checks_test.cpp and
// unit/sim_core_request_test.cpp.
//
// The check mirrors the lexer of libAntimony 3.3 (antimony.ypp, antimony_yylex), so that it never
// takes for a comment, a string or a block what libAntimony reads as code:
// - "//" and "#" start a line comment, which ends before the next CR or LF;
// - "/*" starts a block comment, which ends after the first "*/" that follows it;
// - '"' starts a string, in which a backslash takes the next character, whatever it is; the string
//   ends at the next quote without a backslash before it. A CR or a LF (without a backslash before
//   it) before that quote leaves the string unterminated: libAntimony then reads its content again
//   as code;
// - three backticks start a block, which ends after the next three backticks; four backticks are
//   one token of code, two an empty string, one a character;
// - a word is a letter or '_' followed by letters, digits and '_'; a number starts with a digit, or
//   with '.' and a digit, and libAntimony reads its digits, letters, '.', '+' and '-' as far as the
//   C++ library's number parser takes them, so a word may follow it directly.
// Each of these starts only where libAntimony starts a token, and in code every one of their first
// characters does: no word, number or operator of libAntimony holds '/', '#', '"' or '`'.
//
// Internal, header-only C++17 with the standard library only; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ANTIMONY_IMPORT_CHECK_HPP
#define PRAENORA_PROVIDERS_COMMON_ANTIMONY_IMPORT_CHECK_HPP

#include <cstddef>
#include <string>
#include <string_view>

namespace praenora::providers {

namespace antimony_import_detail {

inline bool is_letter(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

inline bool is_digit(char ch) noexcept { return ch >= '0' && ch <= '9'; }

// A character of a word: a letter, a digit or '_'.
inline bool is_word_character(char ch) noexcept {
    return is_letter(ch) || is_digit(ch) || ch == '_';
}

// Whether `text` at `at` holds "import" in any case of letters.
inline bool import_at(std::string_view text, std::size_t at) noexcept {
    constexpr std::string_view kImport = "import";
    if (at + kImport.size() > text.size()) {
        return false;
    }
    for (std::size_t k = 0; k < kImport.size(); ++k) {
        char ch = text[at + k];
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        if (ch != kImport[k]) {
            return false;
        }
    }
    return true;
}

} // namespace antimony_import_detail

// The first rule the source breaks, or "" when it passes: "import" or "unterminated". It finds
// comments, strings and triple-backtick blocks as libAntimony 3.3's lexer does, and refuses
// - "import": the word import, in any case of letters, in code: a run of letters, digits and '_'
//   that starts with a letter or '_' and is import, or a run of letters, digits, '_' and '.' that
//   starts with a digit (a number, which libAntimony may end before the letters) and holds import
//   followed by a character other than a letter, a digit and '_' (or the end);
// - "unterminated": a block comment, a string or a triple-backtick block that the source does not
//   close (a string is closed only on its own line).
inline std::string antimony_import_rule(std::string_view source) {
    using antimony_import_detail::import_at;
    using antimony_import_detail::is_digit;
    using antimony_import_detail::is_letter;
    using antimony_import_detail::is_word_character;
    const std::size_t size = source.size();
    std::size_t i = 0;
    while (i < size) {
        const char ch = source[i];
        const char next = i + 1 < size ? source[i + 1] : '\0';
        if ((ch == '/' && next == '/') || ch == '#') {
            // A line comment, to the next CR or LF.
            const std::size_t end = source.find_first_of("\r\n", i);
            if (end == std::string_view::npos) {
                return "";
            }
            i = end;
        } else if (ch == '/' && next == '*') {
            const std::size_t end = source.find("*/", i + 2);
            if (end == std::string_view::npos) {
                return "unterminated";
            }
            i = end + 2;
        } else if (ch == '"') {
            std::size_t j = i + 1;
            while (true) {
                if (j >= size) {
                    return "unterminated";
                }
                const char in_string = source[j];
                if (in_string == '\\') {
                    j += 2;
                } else if (in_string == '"') {
                    break;
                } else if (in_string == '\r' || in_string == '\n') {
                    return "unterminated";
                } else {
                    ++j;
                }
            }
            i = j + 1;
        } else if (ch == '`') {
            if (next == '`' && i + 2 < size && source[i + 2] == '`') {
                if (i + 3 >= size) {
                    return "unterminated";
                }
                if (source[i + 3] == '`') {
                    i += 4; // one token of code
                    continue;
                }
                const std::size_t end = source.find("```", i + 3);
                if (end == std::string_view::npos) {
                    return "unterminated";
                }
                i = end + 3;
            } else {
                i += next == '`' ? 2 : 1;
            }
        } else if (is_letter(ch) || ch == '_') {
            std::size_t j = i;
            while (j < size && is_word_character(source[j])) {
                ++j;
            }
            if (j - i == 6 && import_at(source, i)) {
                return "import";
            }
            i = j;
        } else if (is_digit(ch) || (ch == '.' && is_digit(next))) {
            // A number and what may follow it without a space: any import in it that a word could
            // end at.
            std::size_t j = i;
            while (j < size && (is_word_character(source[j]) || source[j] == '.')) {
                ++j;
            }
            for (std::size_t k = i; k < j; ++k) {
                if (import_at(source, k) && (k + 6 == size || !is_word_character(source[k + 6]))) {
                    return "import";
                }
            }
            i = j;
        } else {
            ++i;
        }
    }
    return "";
}

} // namespace praenora::providers

#endif // PRAENORA_PROVIDERS_COMMON_ANTIMONY_IMPORT_CHECK_HPP
