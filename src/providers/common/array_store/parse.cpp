#include "array_store/parse.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace praenora::detail::array_store {

namespace {

// The parser itself needs no limit; what copies, compares and writes the parsed document recurses.
constexpr std::size_t kMaxDepth = 128;

// Builds the document from the parser's events and stops at a member that is given twice, of which
// json::parse() keeps the last value, and at a level too deep. (json::parse() with a callback
// could tell both, but takes time quadratic in the number of the objects of an array.)
class Builder final : public nlohmann::json_sax<json> {
public:
    json& document() noexcept { return document_; }
    // Why the text was refused, or an empty string where it is not JSON.
    const std::string& refusal() const noexcept { return refusal_; }

    bool null() override { return value(nullptr); }
    bool boolean(bool given) override { return value(given); }
    // An integer that is not negative is always an unsigned one, also when it is written "-0".
    bool number_integer(json::number_integer_t given) override {
        return given < 0 ? value(given) : value(static_cast<json::number_unsigned_t>(given));
    }
    bool number_unsigned(json::number_unsigned_t given) override { return value(given); }
    bool number_float(json::number_float_t given, const std::string&) override {
        return value(given);
    }
    bool string(std::string& given) override { return value(std::move(given)); }
    bool binary(json::binary_t&) override { return false; } // JSON has none
    bool start_object(std::size_t) override { return open(json::object()); }
    bool start_array(std::size_t) override { return open(json::array()); }
    bool end_object() override { return close(); }
    bool end_array() override { return close(); }
    bool key(std::string& name) override {
        const auto [member, added] = open_.back()->emplace(std::move(name), nullptr);
        member_ = &*member;
        if (!added) {
            refusal_ = "gives a member twice";
        }
        return added;
    }
    bool parse_error(std::size_t, const std::string&, const json::exception&) override {
        return false;
    }

private:
    // Puts `given` where the next value belongs and returns its place, which stays valid while the
    // value is open: only the last element of an array can be.
    json* place(json given) {
        if (open_.empty()) {
            document_ = std::move(given);
            return &document_;
        }
        if (open_.back()->is_array()) {
            open_.back()->push_back(std::move(given));
            return &open_.back()->back();
        }
        *member_ = std::move(given);
        return member_;
    }
    bool value(json given) {
        place(std::move(given));
        return true;
    }
    bool open(json container) {
        if (open_.size() == kMaxDepth) {
            refusal_ = "is nested more than " + std::to_string(kMaxDepth) + " deep";
            return false;
        }
        open_.push_back(place(std::move(container)));
        return true;
    }
    bool close() {
        open_.pop_back();
        return true;
    }

    json document_;
    std::vector<json*> open_; // the objects and arrays that are not closed yet
    json* member_ = nullptr;  // the last member that was named, until it has its value
    std::string refusal_;
};

// nlohmann/json takes a U+0000 outside a string for the end of the text, and skips a byte order
// mark. Neither is JSON.
bool has_other_bytes(std::string_view text) noexcept {
    return text.find('\0') != std::string_view::npos || text.substr(0, 3) == "\xEF\xBB\xBF";
}

} // namespace

json parse_object(std::string_view text, const std::string& what,
                  const json::json_pointer& root) {
    Builder builder;
    const bool parsed =
        !has_other_bytes(text) && json::sax_parse(text.begin(), text.end(), &builder);
    if (!parsed || !builder.document().is_object()) {
        const std::string& refusal = builder.refusal();
        invalid(root, what + " " + (refusal.empty() ? "is not a JSON object" : refusal));
    }
    return std::move(builder.document());
}

} // namespace praenora::detail::array_store
