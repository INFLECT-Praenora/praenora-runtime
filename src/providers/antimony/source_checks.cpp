// The antimony provider's rules that read a source's text alone (source_checks.hpp). The check of
// imports, which mirrors the lexer of libAntimony 3.3, is src/providers/common/
// antimony_import_check.hpp.

#include "source_checks.hpp"

#include <cstddef>

namespace praenora::antimony_provider {

namespace {

constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";

// The position of the first character that is not white space, after an optional byte order
// mark, or the text's size when there is none.
std::size_t first_markup(std::string_view text) noexcept {
    const std::string_view rest = without_byte_order_mark(text);
    std::size_t at = text.size() - rest.size();
    while (at < text.size() && is_white_space(text[at])) {
        ++at;
    }
    return at;
}

} // namespace

bool is_white_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' || ch == '\r';
}

std::string_view without_byte_order_mark(std::string_view source) noexcept {
    return source.substr(0, kByteOrderMark.size()) == kByteOrderMark
               ? source.substr(kByteOrderMark.size())
               : source;
}

std::string without_trailing_white_space(std::string text) {
    while (!text.empty() && is_white_space(text.back())) {
        text.pop_back();
    }
    return text;
}

std::string antimony_engine_text(std::string_view source) {
    const std::string_view rest = without_byte_order_mark(source);
    std::string text;
    text.reserve(rest.size());
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] != '\r' || i + 1 >= rest.size() || rest[i + 1] != '\n') {
            text += rest[i];
        }
    }
    return text;
}

SbmlDocumentText sbml_engine_text(std::string_view source) {
    const std::string_view rest = without_byte_order_mark(source);
    SbmlDocumentText text;
    std::size_t at = 0;
    while (at < rest.size() && is_white_space(rest[at])) {
        if (rest[at] == '\n' || rest[at] == '\r') {
            if (rest[at] == '\r' && at + 1 < rest.size() && rest[at + 1] == '\n') {
                ++at;
            }
            ++text.lines_before;
            text.columns_before = 0;
        } else {
            ++text.columns_before;
        }
        ++at;
    }
    const std::string_view document = rest.substr(at);
    if (document.substr(0, 14) != "<?xml version=") {
        text.document = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        text.lines_added = 1;
    }
    text.document += document;
    return text;
}

SourceLocation source_location(const SbmlDocumentText& text, std::size_t line,
                               std::size_t column) noexcept {
    if (line <= text.lines_added) {
        return {};
    }
    const std::size_t document_line = line - text.lines_added;
    return {document_line + text.lines_before,
            column + 1 + (document_line == 1 ? text.columns_before : 0)};
}

std::string antimony_text_rule(std::string_view source) {
    const std::size_t at = first_markup(source);
    if (at < source.size() && source[at] == '<') {
        return "xml";
    }
    return antimony_import_rule(source);
}

std::string sbml_text_rule(std::string_view source) {
    const std::size_t at = first_markup(source);
    if (at >= source.size() || source[at] != '<') {
        return "not_document";
    }
    constexpr std::string_view kDoctype = "<!doctype";
    for (std::size_t i = at; i + kDoctype.size() <= source.size(); ++i) {
        bool found = true;
        for (std::size_t k = 0; k < kDoctype.size() && found; ++k) {
            char ch = source[i + k];
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
            found = ch == kDoctype[k];
        }
        if (found) {
            return "document_type";
        }
    }
    return "";
}

} // namespace praenora::antimony_provider
