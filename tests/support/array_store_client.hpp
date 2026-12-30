// A client of the C table of praenora.array-store@0 (include/praenora/sdk/array_store.h) for
// tests: sinks and a host whose behavior a test sets, handles that close themselves, calls that
// return what was written, and arrays in memory. It checks nothing and hides nothing: a test sees
// each status and each document as the provider gave it. Header-only; uses the standard library,
// nlohmann/json and the SDK's C headers.
#ifndef PRAENORA_TESTS_SUPPORT_ARRAY_STORE_CLIENT_HPP
#define PRAENORA_TESTS_SUPPORT_ARRAY_STORE_CLIENT_HPP

#include "temp_dir.hpp"

#include <praenora/sdk/array_store.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace praenora::test::array_store {

using json = nlohmann::json;
using Extents = std::vector<std::uint64_t>;
using Strides = std::vector<std::int64_t>;

// A sink that collects what is written to it, and refuses each write for which `on_write` returns
// another status than OK.
class Sink {
public:
    explicit Sink(std::function<praenora_status()> on_write = {})
        : on_write_(std::move(on_write)) {}
    explicit Sink(praenora_status refusal) : on_write_([refusal] { return refusal; }) {}
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;

    praenora_sink* get() noexcept { return &sink_; }
    const std::string& text() const noexcept { return text_; }

private:
    static praenora_status PRAENORA_CALL write(void* context, const char* data,
                                               std::size_t size) noexcept {
        auto* self = static_cast<Sink*>(context);
        try {
            const praenora_status status = self->on_write_ ? self->on_write_() : 0;
            if (status == PRAENORA_STATUS_OK) {
                self->text_.append(data == nullptr ? "" : data, size);
            }
            return status;
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
    }

    std::function<praenora_status()> on_write_;
    std::string text_;
    praenora_sink sink_{this, &Sink::write};
};

// A host that records what is logged, counts the calls of cancel_requested(), reports nonzero when
// a test says so, and gives a module the service tables that a test gives it. Thread-safe.
class Host {
public:
    Host() {
        api_.struct_size = static_cast<std::uint32_t>(sizeof api_);
        api_.abi_major = PRAENORA_ABI_MAJOR;
        api_.abi_minor = PRAENORA_ABI_MINOR;
        api_.context = this;
        api_.log = &Host::log;
        api_.log_enabled = &Host::log_enabled;
        api_.cancel_requested = &Host::cancel_requested;
        api_.get_service = &Host::get_service;
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    const praenora_host_api* api() const noexcept { return &api_; }

    // cancel_requested() reports nonzero after `polls` more calls that report 0.
    void cancel_after(int polls) {
        const std::lock_guard<std::mutex> lock(mutex_);
        cancel_at_ = polls_ + polls;
    }
    // Called at the beginning of every cancel_requested(), on the thread that calls it. Set before
    // the host is used.
    void on_poll(std::function<void()> function) { on_poll_ = std::move(function); }
    int polls() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return polls_;
    }
    std::vector<std::string> logged() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return logged_;
    }

    // get_service() gives `table` for this name and any major. Set before the host is used.
    void serve(const std::string& name, const void* table) { services_[name] = table; }

    // Reports a smaller struct_size, as a host of an older minor version does.
    void set_struct_size(std::size_t size) { api_.struct_size = static_cast<std::uint32_t>(size); }

private:
    static constexpr int kNever = std::numeric_limits<int>::max();

    static void PRAENORA_CALL log(void* context, std::int32_t level, const char* message,
                                  std::size_t size) noexcept {
        auto* self = static_cast<Host*>(context);
        try {
            const std::lock_guard<std::mutex> lock(self->mutex_);
            self->logged_.push_back(std::to_string(level) + " " + std::string(message, size));
        } catch (...) {
        }
    }
    static std::int32_t PRAENORA_CALL log_enabled(void*, std::int32_t) noexcept { return 1; }
    static std::int32_t PRAENORA_CALL cancel_requested(void* context) noexcept {
        auto* self = static_cast<Host*>(context);
        if (self->on_poll_) {
            self->on_poll_();
        }
        const std::lock_guard<std::mutex> lock(self->mutex_);
        return self->polls_++ >= self->cancel_at_ ? 1 : 0;
    }
    static const void* PRAENORA_CALL get_service(void* context, const char* name, std::size_t size,
                                                 std::uint32_t) noexcept {
        const auto& services = static_cast<Host*>(context)->services_;
        const auto found = services.find(std::string_view(name, size));
        return found == services.end() ? nullptr : found->second;
    }

    praenora_host_api api_{};
    std::function<void()> on_poll_;
    std::map<std::string, const void*, std::less<>> services_;
    mutable std::mutex mutex_;
    std::vector<std::string> logged_;
    int polls_ = 0;
    int cancel_at_ = kNever;
};

// What a call returned and wrote: to its result sink (`out`), when it has one, and to error_json.
struct Call {
    praenora_status status = -1;
    std::string out, error;

    bool ok() const noexcept { return status == PRAENORA_STATUS_OK; }
    json document() const { return json::parse(out, nullptr, false); }
    json failure() const { return json::parse(error, nullptr, false); }
    // The details of the error document, or an empty object.
    json details() const {
        const json document = failure();
        return document.is_object() ? document.value("details", json::object()) : json::object();
    }
    // The text at `pointer` in the details, or "" when there is none.
    std::string detail(const char* name) const {
        const json all = details();
        const auto it = all.find(name);
        return it != all.end() && it->is_string() ? it->get<std::string>() : std::string();
    }
};

inline std::ostream& operator<<(std::ostream& out, const Call& call) {
    return out << praenora_status_name(call.status) << " (" << call.status << "), error '"
               << call.error << "', result '" << call.out.substr(0, 400) << "'";
}

struct Closer {
    const praenora_array_store_v0* table = nullptr;
    void operator()(praenora_array_store_session* session) const { table->close_session(session); }
    void operator()(praenora_array_store_reader* reader) const { table->close_reader(reader); }
    void operator()(praenora_array_store_writer* writer) const { table->close_writer(writer); }
    void operator()(praenora_array_store_buffer* buffer) const { table->release(buffer); }
};
using Session = std::unique_ptr<praenora_array_store_session, Closer>;
using Reader = std::unique_ptr<praenora_array_store_reader, Closer>;
using Writer = std::unique_ptr<praenora_array_store_writer, Closer>;
using Buffer = std::unique_ptr<praenora_array_store_buffer, Closer>;

// The value PRAENORA_DTYPE_* of a C++ type.
template <class T> constexpr std::uint32_t dtype_of() {
    if constexpr (std::is_same_v<T, bool>) {
        return PRAENORA_DTYPE_BOOL;
    } else if constexpr (std::is_same_v<T, std::complex<float>>) {
        return PRAENORA_DTYPE_COMPLEX64;
    } else if constexpr (std::is_same_v<T, std::complex<double>>) {
        return PRAENORA_DTYPE_COMPLEX128;
    } else if constexpr (std::is_same_v<T, float>) {
        return PRAENORA_DTYPE_FLOAT32;
    } else if constexpr (std::is_same_v<T, double>) {
        return PRAENORA_DTYPE_FLOAT64;
    } else {
        static_assert(std::is_integral_v<T>);
        constexpr std::uint32_t first =
            std::is_signed_v<T> ? PRAENORA_DTYPE_INT8 : PRAENORA_DTYPE_UINT8;
        return first + (sizeof(T) == 1 ? 0 : sizeof(T) == 2 ? 1 : sizeof(T) == 4 ? 2 : 3);
    }
}

// A view with the shape and the strides it points to; no strides stand for NULL.
class View {
public:
    View(std::uint32_t dtype, const void* data, Extents shape, Strides strides = {})
        : shape_(std::move(shape)), strides_(std::move(strides)) {
        view_.struct_size = static_cast<std::uint32_t>(sizeof view_);
        view_.dtype = dtype;
        view_.rank = static_cast<std::uint32_t>(shape_.size());
        view_.data = const_cast<void*>(data); // a write only reads it
        view_.shape = shape_.data();
        view_.strides = strides_.empty() ? nullptr : strides_.data();
    }
    View(const View&) = delete;
    View& operator=(const View&) = delete;

    const praenora_array_view* get() const noexcept { return &view_; }
    praenora_array_view& raw() noexcept { return view_; }

private:
    Extents shape_;
    Strides strides_;
    praenora_array_view view_{};
};

// An array that read() returned; without elements when it failed, so that a test that goes on
// fails.
struct Array {
    Buffer buffer;
    praenora_array_view view{};

    Extents shape() const { return Extents(view.shape, view.shape + view.rank); }
    Strides strides() const { return Strides(view.strides, view.strides + view.rank); }
    std::uint64_t count() const {
        std::uint64_t product = view.data == nullptr ? 0 : 1;
        for (std::uint32_t k = 0; k < view.rank; ++k) {
            product *= view.shape[k];
        }
        return product;
    }
    template <class T> std::vector<T> values() const {
        const auto* first = static_cast<const T*>(view.data);
        return std::vector<T>(first, first + count());
    }
    std::string bytes() const {
        const auto* first = static_cast<const char*>(view.data);
        return std::string(first, first + count() * praenora_dtype_size(view.dtype));
    }
};

inline praenora_bytes bytes_of(std::string_view text) { return {text.data(), text.size()}; }

// A document that a call takes: its text as it is, or JSON.
class Document {
public:
    Document(const char* text) : text_(text) {}
    Document(std::string_view text) : text_(text) {}
    Document(std::string text) : text_(std::move(text)) {}
    Document(const json& document) : text_(document.dump()) {}

    praenora_bytes bytes() const noexcept { return bytes_of(text_); }

private:
    std::string text_;
};

// The calls of the table; `host` is the one that every call passes, or NULL.
class Client {
public:
    explicit Client(const praenora_array_store_v0* table, const praenora_host_api* host = nullptr)
        : table_(table), host_(host) {}

    const praenora_array_store_v0* table() const noexcept { return table_; }
    Client with(const Host& host) const { return Client(table_, host.api()); }

    Call describe() const {
        Sink out;
        const praenora_status status = table_->describe(table_->context, out.get());
        return {status, out.text(), ""};
    }

    Call open_session(Session& session, const Document& create,
                      const Document& options = "") const {
        return open(session, [&](praenora_array_store_session** handle, Sink&, Sink& error) {
            return table_->open_session(table_->context, host_, create.bytes(),
                                        options.bytes(), handle, error.get());
        });
    }

    Call open_store(const Session& session, Reader& reader, const Document& reference) const {
        return open(reader, [&](praenora_array_store_reader** handle, Sink& info, Sink& error) {
            return table_->open_store(session.get(), host_, reference.bytes(), handle,
                                      info.get(), error.get());
        });
    }

    Call open_path(const Session& session, Reader& reader, const Document& path) const {
        return open(reader, [&](praenora_array_store_reader** handle, Sink& info, Sink& error) {
            return table_->open_path(session.get(), host_, path.bytes(), handle, info.get(),
                                     error.get());
        });
    }

    Call read(const Reader& reader, Array& array, const Document& request) const {
        array.view = praenora_array_view{};
        array.view.struct_size = static_cast<std::uint32_t>(sizeof array.view);
        return open(array.buffer,
                    [&](praenora_array_store_buffer** handle, Sink&, Sink& error) {
                        return table_->read(reader.get(), host_, request.bytes(), handle,
                                            &array.view, error.get());
                    });
    }

    Call create_store(const Session& session, Writer& writer, const Document& store) const {
        return open(writer, [&](praenora_array_store_writer** handle, Sink&, Sink& error) {
            return table_->create_store(session.get(), host_, store.bytes(), handle,
                                        error.get());
        });
    }

    Call create_array(const Writer& writer, const Document& array) const {
        Sink error;
        const praenora_status status =
            table_->create_array(writer.get(), host_, array.bytes(), error.get());
        return {status, "", error.text()};
    }

    Call write(const Writer& writer, const Document& request,
               const praenora_array_view* view) const {
        Sink error;
        const praenora_status status =
            table_->write(writer.get(), host_, request.bytes(), view, error.get());
        return {status, "", error.text()};
    }

    Call commit(const Writer& writer) const {
        Sink reference;
        return commit(writer, reference);
    }
    Call commit(const Writer& writer, Sink& reference) const {
        Sink error;
        const praenora_status status =
            table_->commit(writer.get(), host_, reference.get(), error.get());
        return {status, reference.text(), error.text()};
    }

private:
    // A call that makes an object: the handle it leaves, NULL or not, goes to `owner`.
    template <class Handle, class Function>
    Call open(std::unique_ptr<Handle, Closer>& owner, Function&& function) const {
        Sink out, error;
        Handle* handle = nullptr;
        const praenora_status status = function(&handle, out, error);
        owner = std::unique_ptr<Handle, Closer>(handle, Closer{table_});
        return {status, out.text(), error.text()};
    }

    const praenora_array_store_v0* table_;
    const praenora_host_api* host_;
};

// The directories of a step in a scratch directory: the work root, the step's own work directory
// `work/<step>` in it, and the base of the module's parameters.
class Step {
public:
    // The end of the name of the directory that holds the others, which stays as it is however an
    // engine quotes a path. What is before it does not: a letter beyond ASCII with hexadecimal
    // digits behind it, all of which some engines escape.
    static constexpr const char* kMark = "-of-the-run";

    explicit Step(const std::string& name = "analysis")
        : work_root_(scratch_.path() / utf8_path(std::string("fa\xC3\xA7") + "ade" + kMark) /
                     "work"),
          work_(work_root_ / name), base_(work_root_.parent_path() / "base") {
        std::filesystem::create_directories(work_);
        std::filesystem::create_directories(base_);
    }

    const std::filesystem::path& scratch() const noexcept { return scratch_.path(); }
    const std::filesystem::path& work_root() const noexcept { return work_root_; }
    const std::filesystem::path& work() const noexcept { return work_; }
    const std::filesystem::path& base() const noexcept { return base_; }

    // The create document that the step's module receives, with members that the service ignores.
    json create() const {
        return {{"instance", {{"step", "analysis"}}},
                {"parameters", {{"path", 1}}},
                {"directories",
                 {{"base", base_.u8string()},
                  {"work", work_.u8string()},
                  {"work_root", work_root_.u8string()}}}};
    }

    // The names of what is in the work directory, sorted.
    std::vector<std::string> listing() const {
        std::vector<std::string> names;
        for (const auto& entry : std::filesystem::directory_iterator(work_)) {
            names.push_back(entry.path().filename().u8string());
        }
        std::sort(names.begin(), names.end());
        return names;
    }

private:
    ScratchDir scratch_;
    std::filesystem::path work_root_, work_, base_;
};

} // namespace praenora::test::array_store

#endif // PRAENORA_TESTS_SUPPORT_ARRAY_STORE_CLIENT_HPP
