// Praenora module SDK: optional C++ classes over the array store service praenora.array-store@0
// (array_store.h; docs/specs/array-store-service.md, which is normative).
//
//   sdk::ArrayStores stores(context);                       // in the module's constructor; kept
//   sdk::StoreReader source = stores.open(reference_json);  // a store that a message names
//   sdk::ArrayBuffer buffer = source.read("concentration"); // the module's own copy
//   const double* elements = buffer.view().data<double>();  // C-contiguous
//   sdk::StoreWriter result = stores.create("anomaly-0.zarr");
//   result.write("mean", sdk::ArrayView(mean.data(), {mean.size()}), {"cell"});
//   std::string reference = result.commit();                // what the module sends on
//
// Each class owns one handle of the service and closes it in its destructor; they can be moved,
// not copied. They add no rule to the service's: a reader and a writer may outlive the ArrayStores
// that made them, an ArrayBuffer everything, the module's instance included; the first three end
// before the instance's destroy() returns, as members and local variables of a module do. Several
// threads may call one ArrayStores or one StoreReader at the same time, and their calls on one
// StoreWriter take turns; none may move or destroy an object while another uses it.
//
// An ArrayView describes elements in memory, with their data type, shape and strides, and owns
// none of them: whoever makes one keeps the elements alive while it is used. praenora/sdk/eigen.hpp
// turns one into an Eigen map, and an Eigen object into one.
//
// A call that fails throws praenora::sdk::Error with the service's code, message and details, which
// a module passes on by not catching it. Parameters whose names end in `_json` are the text of one
// JSON value. This header sees to it that they are no more than that; what the value says, the
// service checks. Text is UTF-8: any other is refused (INVALID_ARGUMENT), never changed.
//
// The header uses only the C++17 standard library, and needs no engine: a module that includes it
// links nothing for it, and declares the service with REQUIRES_SERVICES praenora.array-store@0.0
// in praenora_add_module().
#ifndef PRAENORA_SDK_ARRAY_STORE_HPP
#define PRAENORA_SDK_ARRAY_STORE_HPP

#include <praenora/sdk/array.h>
#include <praenora/sdk/array_store.h>
#include <praenora/sdk/module.hpp>
#include <praenora/sdk/status.h>

#include <algorithm>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace praenora::sdk {

namespace detail {

template <class T> constexpr bool is_character() noexcept {
    return std::is_same_v<T, char> || std::is_same_v<T, wchar_t> || std::is_same_v<T, char16_t> ||
#if defined(__cpp_char8_t)
           std::is_same_v<T, char8_t> ||
#endif
           std::is_same_v<T, char32_t>;
}

template <class T> constexpr std::uint32_t dtype_of() noexcept {
    if constexpr (std::is_same_v<T, bool>) {
        return sizeof(bool) == 1 ? PRAENORA_DTYPE_BOOL : 0u;
    } else if constexpr (std::is_integral_v<T> && !is_character<T>()) {
        constexpr bool is_signed = std::is_signed_v<T>;
        switch (sizeof(T)) {
        case 1:
            return is_signed ? PRAENORA_DTYPE_INT8 : PRAENORA_DTYPE_UINT8;
        case 2:
            return is_signed ? PRAENORA_DTYPE_INT16 : PRAENORA_DTYPE_UINT16;
        case 4:
            return is_signed ? PRAENORA_DTYPE_INT32 : PRAENORA_DTYPE_UINT32;
        case 8:
            return is_signed ? PRAENORA_DTYPE_INT64 : PRAENORA_DTYPE_UINT64;
        default:
            return 0u;
        }
    } else if constexpr (std::is_same_v<T, float>) {
        return PRAENORA_DTYPE_FLOAT32;
    } else if constexpr (std::is_same_v<T, double>) {
        return PRAENORA_DTYPE_FLOAT64;
    } else if constexpr (std::is_same_v<T, std::complex<float>>) {
        return PRAENORA_DTYPE_COMPLEX64;
    } else if constexpr (std::is_same_v<T, std::complex<double>>) {
        return PRAENORA_DTYPE_COMPLEX128;
    } else {
        return 0u;
    }
}

static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559 && sizeof(double) == 8 &&
                  std::numeric_limits<double>::is_iec559,
              "praenora/sdk/array_store.hpp needs IEEE 754 float and double");

} // namespace detail

// The data type of the C++ type T, a PRAENORA_DTYPE_* value: of bool, of the integers of 8 to 64
// bits by their size and sign (not of the character types), of float and double, and of
// std::complex of either; 0 for any other type. A module that has a type of its own with the
// layout of one of the data types, such as a 16-bit floating-point number, specializes it.
template <class T> struct ArrayType {
    static constexpr std::uint32_t dtype = detail::dtype_of<T>();
};
template <class T> struct ArrayType<const T> : ArrayType<T> {};

// Elements in memory: their data type, their shape, and the strides from one element to the next
// on each axis, in bytes. It holds the shape and the strides, and borrows the elements. A view that
// was moved from has no elements and no data type.
class ArrayView {
public:
    // The elements of type T at `data`, C-contiguous: the last axis varies fastest, without gaps.
    // Those of a const T stay constant: the view gives them out as such only.
    template <class T>
    ArrayView(T* data, std::vector<std::uint64_t> shape)
        : ArrayView(elements_at(data), std::move(shape)) {
        static_assert(ArrayType<T>::dtype != 0u, "an array cannot hold elements of this type");
    }

    // The same with one stride for each axis, in bytes, which may be negative or zero. `data` is
    // the element whose indices are all 0.
    template <class T>
    ArrayView(T* data, std::vector<std::uint64_t> shape, std::vector<std::int64_t> strides)
        : ArrayView(elements_at(data), std::move(shape), std::move(strides)) {
        static_assert(ArrayType<T>::dtype != 0u, "an array cannot hold elements of this type");
    }

    // A view of the C interface, whose shape and strides are copied. It does not say whether the
    // elements are constant: they are taken as the module's to change.
    explicit ArrayView(const praenora_array_view& view)
        : ArrayView(Elements{view.data, view.dtype, false},
                    view.rank == 0 ? std::vector<std::uint64_t>()
                                   : std::vector<std::uint64_t>(view.shape,
                                                                view.shape + view.rank)) {
        if (view.strides != nullptr) {
            strides_.assign(view.strides, view.strides + view.rank);
        }
    }

    ArrayView(const ArrayView&) = default;
    ArrayView& operator=(const ArrayView&) = default;
    ArrayView(ArrayView&& other) noexcept
        : elements_(std::exchange(other.elements_, Elements{})),
          shape_(std::exchange(other.shape_, {})), strides_(std::exchange(other.strides_, {})) {}
    ArrayView& operator=(ArrayView&& other) noexcept {
        elements_ = std::exchange(other.elements_, Elements{});
        shape_ = std::exchange(other.shape_, {});
        strides_ = std::exchange(other.strides_, {});
        return *this;
    }

    std::uint32_t dtype() const noexcept { return elements_.dtype; }
    std::uint32_t rank() const noexcept { return static_cast<std::uint32_t>(shape_.size()); }
    const std::vector<std::uint64_t>& shape() const& noexcept { return shape_; }
    std::vector<std::uint64_t> shape() && { return std::move(shape_); }
    const std::vector<std::int64_t>& strides() const& noexcept { return strides_; }
    std::vector<std::int64_t> strides() && { return std::move(strides_); }

    // The number of elements on an axis.
    std::uint64_t extent(std::size_t axis) const {
        if (axis >= shape_.size()) {
            throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                        "the array has no axis " + std::to_string(axis));
        }
        return shape_[axis];
    }

    // The number of elements: 1 for an array of rank 0.
    std::uint64_t size() const noexcept {
        std::uint64_t count = 1;
        for (const std::uint64_t extent : shape_) {
            count *= extent;
        }
        return count;
    }

    // The element whose indices are all 0.
    const void* data() const noexcept { return elements_.data; }

    // The same as a T, which must be the type of the elements, or that type with const: only the
    // latter for constant elements.
    template <class T> T* data() const {
        static_assert(ArrayType<T>::dtype != 0u, "an array cannot hold elements of this type");
        if (dtype() != ArrayType<T>::dtype) {
            throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                        std::string("the array holds ") + name_of(dtype()) + ", not " +
                            name_of(ArrayType<T>::dtype));
        }
        if constexpr (!std::is_const_v<T>) {
            if (elements_.constant) {
                throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                            std::string("the array's elements are constant: ask for const ") +
                                name_of(dtype()));
            }
        }
        return static_cast<T*>(elements_.data);
    }

    // The view as the C interface has it. It points into this object.
    praenora_array_view c_view() const& noexcept {
        return praenora_array_view{static_cast<std::uint32_t>(sizeof(praenora_array_view)),
                                   dtype(),
                                   rank(),
                                   0u,
                                   elements_.data,
                                   shape_.data(),
                                   strides_.data()};
    }
    praenora_array_view c_view() const&& = delete;

private:
    friend ArrayView slice(const ArrayView& view, std::size_t axis, std::uint64_t index);

    // A type of its own, so that no call with a T* means a private constructor.
    struct Elements {
        void* data = nullptr;
        std::uint32_t dtype = 0;
        bool constant = false;
    };
    template <class T> static Elements elements_at(T* data) noexcept {
        return {const_cast<std::remove_const_t<T>*>(data), ArrayType<T>::dtype,
                std::is_const_v<T>};
    }
    ArrayView(Elements elements, std::vector<std::uint64_t> shape)
        : elements_(elements), shape_(std::move(shape)), strides_(shape_.size()) {
        check_rank();
        // Unsigned, so that a shape no memory holds, which the service refuses, overflows safely.
        std::uint64_t stride = praenora_dtype_size(dtype());
        for (std::size_t axis = shape_.size(); axis-- > 0;) {
            strides_[axis] = static_cast<std::int64_t>(stride);
            stride *= shape_[axis] == 0 ? 1 : shape_[axis];
        }
    }
    ArrayView(Elements elements, std::vector<std::uint64_t> shape,
              std::vector<std::int64_t> strides)
        : elements_(elements), shape_(std::move(shape)), strides_(std::move(strides)) {
        check_rank();
        if (strides_.size() != shape_.size()) {
            throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                        "an array view needs one stride for each axis");
        }
    }

    void check_rank() const {
        if (shape_.size() > PRAENORA_ARRAY_MAX_RANK) {
            throw Error(PRAENORA_STATUS_INVALID_ARGUMENT, "an array has at most 32 axes");
        }
    }

    static const char* name_of(std::uint32_t dtype) noexcept {
        const char* const name = praenora_dtype_name(dtype);
        return name != nullptr ? name : "no known data type";
    }

    Elements elements_;
    std::vector<std::uint64_t> shape_;
    std::vector<std::int64_t> strides_;
};

// The elements of `view` whose index on `axis` is `index`: a view of the same memory with one axis
// less. slice(view, 0, 3) is the row 3 of a matrix, slice(view, 1, 3) its column 3.
inline ArrayView slice(const ArrayView& view, std::size_t axis, std::uint64_t index) {
    if (index >= view.extent(axis)) {
        throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                    "the index " + std::to_string(index) + " is outside the axis " +
                        std::to_string(axis) + ", which has " +
                        std::to_string(view.extent(axis)) + " elements");
    }
    std::vector<std::uint64_t> shape = view.shape();
    std::vector<std::int64_t> strides = view.strides();
    ArrayView::Elements elements = view.elements_;
    if (elements.data != nullptr) { // which it may be without elements
        elements.data = static_cast<unsigned char*>(elements.data) +
                        static_cast<std::ptrdiff_t>(index) *
                            static_cast<std::ptrdiff_t>(strides[axis]);
    }
    shape.erase(shape.begin() + static_cast<std::ptrdiff_t>(axis));
    strides.erase(strides.begin() + static_cast<std::ptrdiff_t>(axis));
    return ArrayView(elements, std::move(shape), std::move(strides));
}

namespace detail {

// A sink that keeps what the service writes.
class TextSink {
public:
    TextSink() = default;
    TextSink(const TextSink&) = delete;
    TextSink& operator=(const TextSink&) = delete;

    praenora_sink* get() noexcept { return &sink_; }
    std::string& text() noexcept { return text_; }

private:
    static praenora_status PRAENORA_CALL write(void* context, const char* data,
                                               std::size_t size) noexcept {
        try {
            if (size != 0) {
                static_cast<TextSink*>(context)->text_.append(data, size);
            }
            return PRAENORA_STATUS_OK;
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
    }

    std::string text_;
    praenora_sink sink_{this, &TextSink::write};
};

// Passes over the values of a JSON text by their brackets and strings, without recursion. What is
// between them is not checked.
class JsonScanner {
public:
    explicit JsonScanner(std::string_view text) noexcept : text_(text) {}

    // The next character that is no space, when it is `wanted`.
    bool take(char wanted) noexcept {
        at_ = (std::min)(text_.find_first_not_of(" \t\r\n", at_), text_.size());
        if (at_ == text_.size() || text_[at_] != wanted) {
            return false;
        }
        ++at_;
        return true;
    }

    // A string, with its quotes.
    bool take_string(std::string_view& out) noexcept {
        if (!take('"')) {
            return false;
        }
        const std::size_t start = at_ - 1;
        for (; at_ < text_.size(); ++at_) {
            if (text_[at_] == '\\') {
                ++at_;
            } else if (text_[at_] == '"') {
                ++at_;
                out = text_.substr(start, at_ - start);
                return true;
            }
        }
        at_ = text_.size(); // which a backslash at the end leads past
        return false;
    }

    bool take_value(std::string_view& out) noexcept {
        if (take_string(out)) {
            return true;
        }
        // take_string() left at_ at the value's first character.
        const std::size_t start = at_;
        std::size_t depth = 0;
        while (at_ < text_.size()) {
            const char next = text_[at_];
            std::string_view passed;
            if (next == '"') {
                if (!take_string(passed)) {
                    return false;
                }
                continue;
            }
            if (next == '{' || next == '[') {
                ++depth;
            } else if (next == '}' || next == ']' || next == ',') {
                if (depth == 0) {
                    break;
                }
                depth -= next == ',' ? 0 : 1;
                if (depth == 0) {
                    ++at_;
                    break;
                }
            }
            ++at_;
        }
        out = text_.substr(start, at_ - start);
        return depth == 0 && !out.empty();
    }

    // Whether nothing but space follows.
    bool at_end() const noexcept {
        return text_.find_first_not_of(" \t\r\n", at_) == std::string_view::npos;
    }

private:
    std::string_view text_;
    std::size_t at_ = 0;
};

// Whether `text` ends where its first value does: put in the place of a value, it adds nothing to
// the document around it.
inline bool is_one_json_value(std::string_view text) noexcept {
    JsonScanner scanner(text);
    std::string_view value;
    return scanner.take_value(value) && scanner.at_end();
}

// Takes the message and the details out of an error document of a service: the members of the
// document's object.
class ErrorDocument {
public:
    explicit ErrorDocument(std::string_view text) noexcept : scanner_(text) {}

    // Whether the text is an object with a `message` that is a string and not empty, which is then
    // in message(), and its `details`, when they are an object, in details_json().
    bool read() {
        if (!scanner_.take('{')) {
            return false;
        }
        for (;;) {
            std::string_view name, value;
            if (!scanner_.take_string(name) || !scanner_.take(':') ||
                !scanner_.take_value(value)) {
                return false;
            }
            if (name == "\"message\"") {
                if (value.front() != '"' || !unescape(value.substr(1, value.size() - 2))) {
                    return false;
                }
            } else if (name == "\"details\"" && value.front() == '{') {
                details_.assign(value.data(), value.size());
            }
            if (scanner_.take(',')) {
                continue;
            }
            return scanner_.take('}') && !message_.empty();
        }
    }
    const std::string& message() const noexcept { return message_; }
    const std::string& details_json() const noexcept { return details_; }

private:
    // Four hexadecimal digits at raw[i].
    static bool hex(std::string_view raw, std::size_t i, std::uint32_t& out) noexcept {
        if (raw.size() < 4 || i > raw.size() - 4) {
            return false;
        }
        out = 0;
        for (const char digit : raw.substr(i, 4)) {
            const int value = digit >= '0' && digit <= '9'   ? digit - '0'
                              : digit >= 'a' && digit <= 'f' ? digit - 'a' + 10
                              : digit >= 'A' && digit <= 'F' ? digit - 'A' + 10
                                                             : -1;
            if (value < 0) {
                return false;
            }
            out = out * 16 + static_cast<std::uint32_t>(value);
        }
        return true;
    }

    void append_utf8(std::uint32_t code) {
        if (code < 0x80) {
            message_ += static_cast<char>(code);
            return;
        }
        const int more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
        static constexpr std::uint32_t kLead[] = {0, 0xC0, 0xE0, 0xF0};
        message_ += static_cast<char>(kLead[more] | (code >> (6 * more)));
        for (int left = more; left-- > 0;) {
            message_ += static_cast<char>(0x80 | ((code >> (6 * left)) & 0x3F));
        }
    }

    // Puts the contents of a string into message_.
    bool unescape(std::string_view raw) {
        message_.clear();
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] != '\\') {
                message_ += raw[i];
                continue;
            }
            ++i; // the scanner saw to it that a character follows
            static constexpr std::string_view kEscapes = "\"\\/bfnrt";
            static constexpr std::string_view kMeanings = "\"\\/\b\f\n\r\t";
            const std::size_t escape = kEscapes.find(raw[i]);
            if (escape != std::string_view::npos) {
                message_ += kMeanings[escape];
                continue;
            }
            std::uint32_t code = 0, low = 0;
            if (raw[i] != 'u' || !hex(raw, i + 1, code)) {
                return false;
            }
            i += 4;
            if (code >= 0xD800 && code < 0xE000) { // the first half of a pair, or alone
                if (code >= 0xDC00 || raw.substr(i + 1, 2) != "\\u" || !hex(raw, i + 3, low) ||
                    low < 0xDC00 || low > 0xDFFF) {
                    return false;
                }
                i += 6;
                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
            }
            append_utf8(code);
        }
        return true;
    }

    JsonScanner scanner_;
    std::string message_;
    std::string details_ = "{}";
};

// Throws what a function of the service reported, unless it is OK.
inline void check_array_store(praenora_status status, const char* function, TextSink& error) {
    if (status == PRAENORA_STATUS_OK) {
        return;
    }
    ErrorDocument document(error.text());
    if (document.read()) {
        throw Error(status, document.message(), document.details_json());
    }
    throw Error(status, std::string(PRAENORA_ARRAY_STORE_SERVICE ".") + function +
                            " failed with status " + std::to_string(status) + " (" +
                            praenora_status_name(status) + ")");
}

inline praenora_bytes bytes_of(std::string_view text) noexcept {
    return praenora_bytes{text.data(), text.size()};
}

inline bool is_utf8(std::string_view text) noexcept {
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t length =
            static_cast<unsigned char>(text[i]) < 0x80 ? 1 : utf8_sequence_length(text, i);
        if (length == 0) {
            return false;
        }
        i += length;
    }
    return true;
}

// Writes the object of a request: members of a JSON object, in the order they are added.
class RequestObject {
public:
    RequestObject& text(std::string_view name, std::string_view value) {
        return add(name, quoted(name, value));
    }
    RequestObject& texts(std::string_view name, const std::vector<std::string>& values) {
        std::string list = "[";
        for (const std::string& value : values) {
            list += (list.size() == 1 ? "" : ",") + quoted(name, value);
        }
        return add(name, list + ']');
    }
    // The text of a JSON value, as the module gave it.
    RequestObject& json(std::string_view name, std::string_view value) {
        if (!is_one_json_value(value)) {
            refuse(name, "is not the text of one JSON value");
        }
        return add(name, value);
    }
    RequestObject& number(std::string_view name, std::uint64_t value) {
        return add(name, std::to_string(value));
    }
    RequestObject& extents(std::string_view name, const std::vector<std::uint64_t>& values) {
        std::string list = "[";
        for (const std::uint64_t value : values) {
            list += (list.size() == 1 ? "" : ",") + std::to_string(value);
        }
        return add(name, list + ']');
    }
    std::string done() { return std::move(text_) + '}'; }

private:
    [[noreturn]] static void refuse(std::string_view name, const char* why) {
        throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                    PRAENORA_ARRAY_STORE_SERVICE ": \"" + std::string(name) + "\" " + why);
    }
    static std::string quoted(std::string_view name, std::string_view value) {
        if (!is_utf8(value)) { // json_escape() would replace what is not
            refuse(name, "is not UTF-8 text");
        }
        return '"' + json_escape(value) + '"';
    }
    RequestObject& add(std::string_view name, std::string_view value) {
        text_ += text_.size() == 1 ? "\"" : ",\"";
        text_ += name;
        text_ += "\":";
        text_ += value;
        return *this;
    }

    std::string text_ = "{";
};

// Closes a handle with a function of the service's table.
template <class Handle, void(PRAENORA_CALL* praenora_array_store_v0::*Close)(Handle*)>
struct CloseArrayHandle {
    const praenora_array_store_v0* table = nullptr;
    void operator()(Handle* handle) const noexcept { (table->*Close)(handle); }
};
template <class Handle, void(PRAENORA_CALL* praenora_array_store_v0::*Close)(Handle*)>
using ArrayHandle = std::unique_ptr<Handle, CloseArrayHandle<Handle, Close>>;

using ArraySession =
    ArrayHandle<praenora_array_store_session, &praenora_array_store_v0::close_session>;
using ArrayReader =
    ArrayHandle<praenora_array_store_reader, &praenora_array_store_v0::close_reader>;
using ArrayWriter =
    ArrayHandle<praenora_array_store_writer, &praenora_array_store_v0::close_writer>;
using ArrayMemory = ArrayHandle<praenora_array_store_buffer, &praenora_array_store_v0::release>;

} // namespace detail

// An array, or a region of one, read from a store: the module's own copy of its elements,
// C-contiguous, at an address that is a multiple of 64. The module may change them. They are freed
// with this object, on any thread.
class ArrayBuffer {
public:
    // The elements. The view, and whatever is made from it, must not outlive this object.
    const ArrayView& view() const& noexcept { return view_; }
    const ArrayView& view() const&& = delete;

private:
    friend class StoreReader;
    ArrayBuffer(detail::ArrayMemory memory, const praenora_array_view& view)
        : memory_(std::move(memory)), view_(view) {}

    detail::ArrayMemory memory_;
    ArrayView view_;
};

// An open store, to read from.
class StoreReader {
public:
    // What the store holds, the text of a JSON object: {"arrays": {name: {"dtype", "shape",
    // "dimensions", "chunks", "shards", "attributes"}}, "attributes": {...}}.
    const std::string& info() const& noexcept { return info_; }
    std::string info() && { return std::move(info_); }

    // Reads the array `array`: all of it, or the region of `shape` elements that starts at
    // `origin`. An empty `origin` is the array's first element; an empty `shape` is all from the
    // origin on.
    ArrayBuffer read(std::string_view array, const std::vector<std::uint64_t>& origin = {},
                     const std::vector<std::uint64_t>& shape = {}) const {
        detail::RequestObject request;
        request.text("array", array);
        if (!origin.empty()) {
            request.extents("origin", origin);
        }
        if (!shape.empty()) {
            request.extents("shape", shape);
        }
        const std::string request_json = request.done();
        const praenora_array_store_v0* const table = handle_.get_deleter().table;
        praenora_array_store_buffer* buffer = nullptr;
        praenora_array_view view{};
        view.struct_size = static_cast<std::uint32_t>(sizeof view);
        detail::TextSink error;
        detail::check_array_store(table->read(handle_.get(), host_, detail::bytes_of(request_json),
                                              &buffer, &view, error.get()),
                                  "read", error);
        return ArrayBuffer(detail::ArrayMemory(buffer, {table}), view);
    }

private:
    friend class ArrayStores;
    StoreReader(detail::ArrayReader handle, const praenora_host_api* host, std::string info)
        : handle_(std::move(handle)), host_(host), info_(std::move(info)) {}

    detail::ArrayReader handle_;
    const praenora_host_api* host_;
    std::string info_;
};

// How StoreWriter::create_array() stores an array. An empty member leaves the choice to the
// service, whose specification gives the defaults and the limits.
struct ArrayOptions {
    std::string attributes_json{};         // an object, such as {"units": "mM"}
    std::vector<std::uint64_t> chunks{};   // the shape of a chunk
    std::vector<std::uint64_t> shards{};   // the shape of a shard, a multiple of `chunks`
    std::string compression_json{};        // such as {"name": "zstd", "level": 3}
    std::string fill_value_json{};         // what an element reads as that was never written
};

// A new store, in the step's work directory. commit() publishes it; a store that is not committed
// is removed with this object. After a call that failed, only that is left to do.
class StoreWriter {
public:
    // Adds the array `name` with the data type and the shape of `values`, and writes them all.
    // `dimensions` names its axes, or is empty; xarray opens a store only when every axis has a
    // name.
    void write(std::string_view name, const ArrayView& values,
               const std::vector<std::string>& dimensions, std::string_view attributes_json = {}) {
        ArrayOptions options;
        options.attributes_json = attributes_json;
        create_array(name, values.dtype(), values.shape(), dimensions, options);
        write_region(name, values);
    }

    // Adds an array, for write_region() to fill, whose elements read as its fill value until then.
    void create_array(std::string_view name, std::uint32_t dtype,
                      const std::vector<std::uint64_t>& shape,
                      const std::vector<std::string>& dimensions,
                      const ArrayOptions& options = {}) {
        const char* const dtype_name = praenora_dtype_name(dtype);
        if (dtype_name == nullptr) {
            throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                        std::to_string(dtype) + " is no data type (PRAENORA_DTYPE_*)");
        }
        detail::RequestObject array;
        array.text("name", name).text("dtype", dtype_name).extents("shape", shape);
        if (!dimensions.empty()) {
            array.texts("dimensions", dimensions);
        }
        if (!options.attributes_json.empty()) {
            array.json("attributes", options.attributes_json);
        }
        if (!options.chunks.empty()) {
            array.extents("chunks", options.chunks);
        }
        if (!options.shards.empty()) {
            array.extents("shards", options.shards);
        }
        if (!options.compression_json.empty()) {
            array.json("compression", options.compression_json);
        }
        if (!options.fill_value_json.empty()) {
            array.json("fill_value", options.fill_value_json);
        }
        const std::string array_json = array.done();
        detail::TextSink error;
        detail::check_array_store(table().create_array(handle_.get(), host_,
                                                       detail::bytes_of(array_json), error.get()),
                                  "create_array", error);
    }

    // Writes `values` to the region of the array `array` that starts at `origin`, by default at
    // its first element. Their data type is the array's. The memory is read no more when the call
    // returns.
    void write_region(std::string_view array, const ArrayView& values,
                      const std::vector<std::uint64_t>& origin = {}) {
        detail::RequestObject request;
        request.text("array", array);
        if (!origin.empty()) {
            request.extents("origin", origin);
        }
        const std::string request_json = request.done();
        const praenora_array_view view = values.c_view();
        detail::TextSink error;
        detail::check_array_store(table().write(handle_.get(), host_,
                                                detail::bytes_of(request_json), &view,
                                                error.get()),
                                  "write", error);
    }

    // Publishes the store and returns its reference, the text of the JSON object {"href",
    // "directory_sha256"}: what the module sends to the steps that read the store.
    std::string commit() {
        detail::TextSink reference, error;
        detail::check_array_store(
            table().commit(handle_.get(), host_, reference.get(), error.get()), "commit", error);
        return std::move(reference.text());
    }

private:
    friend class ArrayStores;
    StoreWriter(detail::ArrayWriter handle, const praenora_host_api* host)
        : handle_(std::move(handle)), host_(host) {}
    const praenora_array_store_v0& table() const noexcept { return *handle_.get_deleter().table; }

    detail::ArrayWriter handle_;
    const praenora_host_api* host_;
};

// What a module may ask of its session. 0 leaves the choice to the service.
struct SessionOptions {
    std::uint32_t concurrency = 0;      // the threads that the session's calls share
    std::uint64_t max_buffer_bytes = 0; // the largest buffer that one read() makes
};

struct StoreOptions {
    std::string attributes_json{}; // the store's attributes, an object
    // Whether commit() reads the store's files again and puts their digest in the reference, which
    // a step that opens the store checks (docs/specs/array-store-service.md#the-digest).
    bool digest = true;
};

// The session of one module instance with the service, made in the module's constructor and kept
// as a member.
class ArrayStores {
public:
    explicit ArrayStores(const CreateContext& context, const SessionOptions& options = {})
        : host_(context.host.api()), table_(usable_table(context.host)) {
        detail::RequestObject request;
        if (options.concurrency != 0) {
            request.number("concurrency", options.concurrency);
        }
        if (options.max_buffer_bytes != 0) {
            request.number("max_buffer_bytes", options.max_buffer_bytes);
        }
        const std::string options_json = request.done();
        praenora_array_store_session* session = nullptr;
        detail::TextSink error;
        detail::check_array_store(table_->open_session(table_->context, host_,
                                                       detail::bytes_of(context.create_json),
                                                       detail::bytes_of(options_json), &session,
                                                       error.get()),
                                  "open_session", error);
        handle_ = detail::ArraySession(session, {table_});
    }

    // What the provider offers, the text of a JSON object: {"service", "version", "engine",
    // "dtypes", "codecs", "compressions", "sharding"}.
    std::string describe() const {
        detail::TextSink out, none;
        detail::check_array_store(table_->describe(table_->context, out.get()), "describe", none);
        return std::move(out.text());
    }

    // Opens the store that a store reference {"href", "directory_sha256"} names, as it came in a
    // message, and checks its digest when the reference has one.
    StoreReader open(std::string_view reference_json) const {
        return open_with(table_->open_store, "open_store", reference_json);
    }

    // Opens a store that the module's parameters name, by its path, absolute or relative to the
    // create document's "base". Never for a path that came in a message.
    StoreReader open_path(std::string_view path, std::string_view directory_sha256 = {}) const {
        detail::RequestObject request;
        request.text("path", path);
        if (!directory_sha256.empty()) {
            request.text("directory_sha256", directory_sha256);
        }
        return open_with(table_->open_path, "open_path", request.done());
    }

    // Starts the store `name`, one path segment that nothing in the step's work directory has yet.
    // A module that publishes a store in each tick puts the tick in the name.
    StoreWriter create(std::string_view name, const StoreOptions& options = {}) const {
        detail::RequestObject store;
        store.text("name", name);
        if (!options.attributes_json.empty()) {
            store.json("attributes", options.attributes_json);
        }
        if (!options.digest) {
            store.json("digest", "false");
        }
        const std::string store_json = store.done();
        praenora_array_store_writer* writer = nullptr;
        detail::TextSink error;
        detail::check_array_store(table_->create_store(handle_.get(), host_,
                                                       detail::bytes_of(store_json), &writer,
                                                       error.get()),
                                  "create_store", error);
        return StoreWriter(detail::ArrayWriter(writer, {table_}), host_);
    }

private:
    static const praenora_array_store_v0* usable_table(const Host& host) {
        const auto* const table = static_cast<const praenora_array_store_v0*>(
            host.service(PRAENORA_ARRAY_STORE_SERVICE, PRAENORA_ARRAY_STORE_SERVICE_MAJOR));
        if (table == nullptr || table->header.abi_major != PRAENORA_ARRAY_STORE_SERVICE_MAJOR ||
            table->header.reserved != 0u ||
            table->header.struct_size < PRAENORA_ARRAY_STORE_V0_BASE_SIZE) {
            throw Error(PRAENORA_STATUS_UNSUPPORTED,
                        "the host serves no usable table of praenora.array-store@0: a module "
                        "declares the service in its manifest (REQUIRES_SERVICES)");
        }
        return table;
    }

    template <class Function>
    StoreReader open_with(Function opens, const char* function, std::string_view document) const {
        praenora_array_store_reader* reader = nullptr;
        detail::TextSink info, error;
        detail::check_array_store(opens(handle_.get(), host_, detail::bytes_of(document), &reader,
                                        info.get(), error.get()),
                                  function, error);
        return StoreReader(detail::ArrayReader(reader, {table_}), host_, std::move(info.text()));
    }

    const praenora_host_api* host_;
    const praenora_array_store_v0* table_;
    detail::ArraySession handle_;
};

} // namespace praenora::sdk

#endif // PRAENORA_SDK_ARRAY_STORE_HPP
