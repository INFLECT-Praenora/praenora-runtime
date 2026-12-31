// The SDK's C++ classes for the array store service (praenora/sdk/array_store.hpp): the data types
// of C++ types, views and slices, the documents that the classes write, the handles they own, and
// the exceptions that a failed call becomes. The service is a table that records what it is given;
// contract/sdk_array_store_test.cpp runs the classes against a real provider.
#include <praenora/sdk/array_store.hpp>
#include <praenora/sdk/testing.hpp>

#include <gtest/gtest.h>

#include <array>
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace sdk = praenora::sdk;

namespace {

using Extents = std::vector<std::uint64_t>;
using Strides = std::vector<std::int64_t>;

// A table that keeps what it is given and counts its open handles. `fail`: the function of that
// name returns `fail_status` and writes `fail_error`. It writes each document in two pieces, as a
// provider may, and notes a call that came without the module's host.
struct FakeStores {
    FakeStores() {
        table.header = {PRAENORA_ARRAY_STORE_SERVICE_MAJOR, PRAENORA_ARRAY_STORE_SERVICE_MINOR,
                        static_cast<std::uint32_t>(sizeof(praenora_array_store_v0)), 0u};
        table.context = this;
        table.describe = [](void* context, praenora_sink* out) noexcept {
            return self(context)->ends("describe", {}, out, R"({"service":"fake"})", nullptr);
        };
        table.open_session = [](void* context, const praenora_host_api* host, praenora_bytes create,
                                praenora_bytes options, praenora_array_store_session** out,
                                praenora_sink* error) noexcept {
            FakeStores* fake = self(context);
            fake->last_host = host;
            fake->last_create = text(create);
            return fake->makes("open_session", text(options), out, fake->sessions, error);
        };
        table.open_store = [](praenora_array_store_session* session, const praenora_host_api* host,
                              praenora_bytes reference, praenora_array_store_reader** out,
                              praenora_sink* info, praenora_sink* error) noexcept {
            FakeStores* fake = of(session);
            fake->last_host = host;
            write_to(info, R"({"arrays":{}})");
            return fake->makes("open_store", text(reference), out, fake->readers, error);
        };
        table.open_path = [](praenora_array_store_session* session, const praenora_host_api* host,
                             praenora_bytes path, praenora_array_store_reader** out,
                             praenora_sink* info, praenora_sink* error) noexcept {
            FakeStores* fake = of(session);
            fake->last_host = host;
            write_to(info, R"({"arrays":{}})");
            return fake->makes("open_path", text(path), out, fake->readers, error);
        };
        table.read = [](praenora_array_store_reader* reader, const praenora_host_api* host,
                        praenora_bytes request, praenora_array_store_buffer** out,
                        praenora_array_view* view, praenora_sink* error) noexcept {
            FakeStores* fake = of(reader);
            fake->last_host = host;
            fake->view_size = view->struct_size;
            const praenora_status status =
                fake->makes("read", text(request), out, fake->buffers, error);
            if (status == PRAENORA_STATUS_OK) {
                *view = {sizeof(praenora_array_view), PRAENORA_DTYPE_FLOAT64, 2, 0,
                         fake->values.data(), fake->shape.data(), fake->strides.data()};
            }
            return status;
        };
        table.release = [](praenora_array_store_buffer* buffer) noexcept { --of(buffer)->buffers; };
        table.close_reader = [](praenora_array_store_reader* reader) noexcept {
            --of(reader)->readers;
        };
        table.create_store = [](praenora_array_store_session* session,
                                const praenora_host_api* host, praenora_bytes store,
                                praenora_array_store_writer** out, praenora_sink* error) noexcept {
            FakeStores* fake = of(session);
            fake->last_host = host;
            return fake->makes("create_store", text(store), out, fake->writers, error);
        };
        table.create_array = [](praenora_array_store_writer* writer, const praenora_host_api* host,
                                praenora_bytes array, praenora_sink* error) noexcept {
            FakeStores* fake = of(writer);
            fake->last_host = host;
            return fake->ends("create_array", text(array), nullptr, {}, error);
        };
        table.write = [](praenora_array_store_writer* writer, const praenora_host_api* host,
                         praenora_bytes request, const praenora_array_view* view,
                         praenora_sink* error) noexcept {
            FakeStores* fake = of(writer);
            fake->last_host = host;
            fake->written = *view;
            fake->written_shape.assign(view->shape, view->shape + view->rank);
            fake->written_strides.assign(view->strides, view->strides + view->rank);
            return fake->ends("write", text(request), nullptr, {}, error);
        };
        table.commit = [](praenora_array_store_writer* writer, const praenora_host_api* host,
                          praenora_sink* reference, praenora_sink* error) noexcept {
            FakeStores* fake = of(writer);
            fake->last_host = host;
            return fake->ends("commit", {}, reference, R"({"href":"a/x.zarr"})", error);
        };
        table.close_writer = [](praenora_array_store_writer* writer) noexcept {
            --of(writer)->writers;
        };
        table.close_session = [](praenora_array_store_session* session) noexcept {
            --of(session)->sessions;
        };
        services.register_service(PRAENORA_ARRAY_STORE_SERVICE, 0, &table);
    }
    FakeStores(const FakeStores&) = delete;
    FakeStores& operator=(const FakeStores&) = delete;

    static FakeStores* self(void* context) { return static_cast<FakeStores*>(context); }
    // Every handle is the fake itself.
    template <class Handle> static FakeStores* of(Handle* handle) {
        return reinterpret_cast<FakeStores*>(handle);
    }
    static std::string text(praenora_bytes bytes) {
        return bytes.size == 0 ? std::string() : std::string(bytes.data, bytes.size);
    }
    static praenora_status write_to(praenora_sink* sink, std::string_view text) {
        const std::size_t half = text.size() / 2;
        const praenora_status status = sink->write(sink->context, text.data(), half);
        return status != PRAENORA_STATUS_OK
                   ? status
                   : sink->write(sink->context, text.data() + half, text.size() - half);
    }
    praenora_status ends(const std::string& function, const std::string& document,
                         praenora_sink* out, std::string_view result, praenora_sink* error) {
        const bool no_host = function != "describe" && last_host != services.api();
        last_host = nullptr;
        calls.push_back(function + " " + document + (no_host ? " without the host" : ""));
        if (function == fail) {
            if (error != nullptr) {
                write_to(error, fail_error);
            }
            return fail_status;
        }
        return out == nullptr ? PRAENORA_STATUS_OK : write_to(out, result);
    }
    template <class Handle>
    praenora_status makes(const std::string& function, const std::string& document, Handle** out,
                          int& open, praenora_sink* error) {
        const praenora_status ended = ends(function, document, nullptr, {}, error);
        if (ended == PRAENORA_STATUS_OK) {
            ++open;
            *out = reinterpret_cast<Handle*>(this);
        }
        return ended;
    }

    // The session of a module with the create document `document`.
    std::unique_ptr<sdk::ArrayStores> open(const sdk::SessionOptions& options = {}) {
        return std::make_unique<sdk::ArrayStores>(sdk::CreateContext{module_host, "{\"c\":1}"},
                                                  options);
    }

    praenora_array_store_v0 table{};
    sdk::testing::FakeHost services;
    sdk::Host module_host{services.api()};
    std::array<double, 6> values{1, 2, 3, 4, 5, 6};
    std::array<std::uint64_t, 2> shape{2, 3};
    std::array<std::int64_t, 2> strides{24, 8};

    std::string fail;
    praenora_status fail_status = PRAENORA_STATUS_DATA_INVALID;
    std::string fail_error;

    std::vector<std::string> calls;
    const praenora_host_api* last_host = nullptr;
    std::string last_create;
    std::uint32_t view_size = 0;
    praenora_array_view written{};
    Extents written_shape;
    Strides written_strides;
    int sessions = 0, readers = 0, writers = 0, buffers = 0;
};

// What `call` throws; the test fails when it throws nothing.
template <class Call> sdk::Error thrown_by(Call&& call) {
    try {
        call();
    } catch (const sdk::Error& error) {
        return error;
    }
    ADD_FAILURE() << "nothing was thrown";
    return sdk::Error(PRAENORA_STATUS_OK, "");
}

template <class T> constexpr std::uint32_t dtype = sdk::ArrayType<T>::dtype;

// A type of a module's own, with the layout of a data type.
struct Half {
    std::uint16_t bits;
};

// What a function returns by reference into its object, by value when that is a temporary one.
template <class Object, class Call>
constexpr bool returns_value =
    !std::is_reference_v<decltype(std::declval<Call>()(std::declval<Object>()))>;

// Whether `view()` can be called on a `Buffer`, `c_view()` on a `View`.
template <class Buffer, class = void> constexpr bool has_view = false;
template <class Buffer>
constexpr bool has_view<Buffer, std::void_t<decltype(std::declval<Buffer>().view())>> = true;
template <class View, class = void> constexpr bool has_c_view = false;
template <class View>
constexpr bool has_c_view<View, std::void_t<decltype(std::declval<View>().c_view())>> = true;

} // namespace

template <> struct praenora::sdk::ArrayType<Half> {
    static constexpr std::uint32_t dtype = PRAENORA_DTYPE_FLOAT16;
};

TEST(SdkArrayType, NamesTheDataTypeOfACppType) {
    static_assert(dtype<bool> == PRAENORA_DTYPE_BOOL);
    static_assert(dtype<std::int8_t> == PRAENORA_DTYPE_INT8);
    static_assert(dtype<std::int16_t> == PRAENORA_DTYPE_INT16);
    static_assert(dtype<std::int32_t> == PRAENORA_DTYPE_INT32);
    static_assert(dtype<std::int64_t> == PRAENORA_DTYPE_INT64);
    static_assert(dtype<std::uint8_t> == PRAENORA_DTYPE_UINT8);
    static_assert(dtype<std::uint16_t> == PRAENORA_DTYPE_UINT16);
    static_assert(dtype<std::uint32_t> == PRAENORA_DTYPE_UINT32);
    static_assert(dtype<std::uint64_t> == PRAENORA_DTYPE_UINT64);
    static_assert(dtype<float> == PRAENORA_DTYPE_FLOAT32);
    static_assert(dtype<double> == PRAENORA_DTYPE_FLOAT64);
    static_assert(dtype<std::complex<float>> == PRAENORA_DTYPE_COMPLEX64);
    static_assert(dtype<std::complex<double>> == PRAENORA_DTYPE_COMPLEX128);
    // Whichever of these is std::int64_t or std::int32_t, all have a data type.
    static_assert(dtype<long long> == PRAENORA_DTYPE_INT64);
    static_assert(dtype<unsigned long long> == PRAENORA_DTYPE_UINT64);
    static_assert(dtype<long> == (sizeof(long) == 8 ? PRAENORA_DTYPE_INT64 : PRAENORA_DTYPE_INT32));
    // Constness does not matter.
    static_assert(dtype<const double> == PRAENORA_DTYPE_FLOAT64);
    // Characters, and types that no array holds, have none.
    static_assert(dtype<char> == 0u);
    static_assert(dtype<wchar_t> == 0u);
    static_assert(dtype<char16_t> == 0u);
    static_assert(dtype<char32_t> == 0u);
    static_assert(dtype<std::string> == 0u);
    static_assert(dtype<double*> == 0u);
    static_assert(dtype<std::complex<long double>> == 0u);
    // A type that a module added, with and without const.
    static_assert(dtype<Half> == PRAENORA_DTYPE_FLOAT16);
    static_assert(dtype<const Half> == PRAENORA_DTYPE_FLOAT16);
    const Half one{0x3C00};
    EXPECT_EQ(sdk::ArrayView(&one, Extents{}).data<const Half>(), &one);
}

TEST(SdkArrayView, DescribesTheModulesOwnElements) {
    std::vector<float> values(24);
    const sdk::ArrayView view(values.data(), {2, 3, 4});
    EXPECT_EQ(view.dtype(), PRAENORA_DTYPE_FLOAT32);
    EXPECT_EQ(view.rank(), 3u);
    EXPECT_EQ(view.shape(), (Extents{2, 3, 4}));
    EXPECT_EQ(view.strides(), (Strides{48, 16, 4})); // C-contiguous, in bytes
    EXPECT_EQ(view.extent(1), 3u);
    EXPECT_EQ(view.size(), 24u);
    EXPECT_EQ(view.data(), values.data());
    EXPECT_EQ(view.data<float>(), values.data());
    EXPECT_EQ(view.data<const float>(), values.data());

    const praenora_array_view c_view = view.c_view();
    EXPECT_EQ(c_view.struct_size, sizeof(praenora_array_view));
    EXPECT_EQ(c_view.dtype, PRAENORA_DTYPE_FLOAT32);
    EXPECT_EQ(c_view.rank, 3u);
    EXPECT_EQ(c_view.reserved, 0u);
    EXPECT_EQ(c_view.data, values.data());
    EXPECT_EQ(c_view.shape, view.shape().data());
    EXPECT_EQ(c_view.strides, view.strides().data());

    // Elements that are constant, and strides of the module's own.
    const std::array<std::int32_t, 6> columns{1, 2, 3, 4, 5, 6};
    const sdk::ArrayView transposed(columns.data(), {3, 2}, {4, 12});
    EXPECT_EQ(transposed.dtype(), PRAENORA_DTYPE_INT32);
    EXPECT_EQ(transposed.strides(), (Strides{4, 12}));
    EXPECT_EQ(transposed.c_view().data, columns.data());

    // An array of rank 0 has one element, one with an extent of 0 none.
    double one = 1;
    const sdk::ArrayView scalar(&one, Extents{});
    EXPECT_EQ(scalar.rank(), 0u);
    EXPECT_EQ(scalar.size(), 1u);
    EXPECT_EQ(sdk::ArrayView(&one, {0, 5}).size(), 0u);
    // An extent of 0 counts as one of 1 in the strides, as NumPy has it.
    EXPECT_EQ(sdk::ArrayView(&one, {3, 0, 2}).strides(), (Strides{16, 16, 8}));
    EXPECT_EQ(sdk::ArrayView(&one, Extents(32, 1)).rank(), 32u);
}

TEST(SdkArrayView, KeepsConstantElementsConstant) {
    const std::array<double, 6> values{1, 2, 3, 4, 5, 6};
    const sdk::ArrayView view(values.data(), {2, 3});
    static_assert(std::is_same_v<decltype(view.data()), const void*>);
    EXPECT_EQ(view.data<const double>(), values.data());
    const auto refused = [](const sdk::ArrayView& constant) {
        const sdk::Error error = thrown_by([&] { static_cast<void>(constant.data<double>()); });
        EXPECT_EQ(error.code(), PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_STREQ(error.what(), "the array's elements are constant: ask for const float64");
    };
    refused(view);
    refused(sdk::ArrayView(values.data(), {3, 2}, {8, 24}));
    refused(sdk::slice(view, 0, 1));
    refused(sdk::ArrayView(view));
}

TEST(SdkArrayView, IsEmptyWhenItWasMovedFrom) {
    double value = 0;
    sdk::ArrayView view(&value, {1, 1});
    const sdk::ArrayView moved = std::move(view);
    EXPECT_EQ(moved.data<double>(), &value);
    EXPECT_EQ(moved.shape(), (Extents{1, 1}));
    EXPECT_EQ(view.data(), nullptr); // NOLINT(bugprone-use-after-move)
    EXPECT_EQ(thrown_by([&] { static_cast<void>(view.data<double>()); }).code(),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    sdk::ArrayView other(&value, {1});
    view = std::move(other);
    EXPECT_EQ(view.data<double>(), &value);
    EXPECT_EQ(view.shape(), (Extents{1}));
    EXPECT_EQ(other.data(), nullptr); // NOLINT(bugprone-use-after-move)
    view = moved;
    EXPECT_EQ(view.shape(), (Extents{1, 1}));
}

TEST(SdkArrayView, HandsNoReferenceOutOfATemporary) {
    const auto shape = [](auto&& view) -> decltype(auto) {
        return std::forward<decltype(view)>(view).shape();
    };
    const auto strides = [](auto&& view) -> decltype(auto) {
        return std::forward<decltype(view)>(view).strides();
    };
    static_assert(returns_value<sdk::ArrayView, decltype(shape)>);
    static_assert(returns_value<sdk::ArrayView, decltype(strides)>);
    static_assert(!returns_value<const sdk::ArrayView&, decltype(shape)>);
    double value = 0;
    EXPECT_EQ(shape(sdk::ArrayView(&value, {1, 1})), (Extents{1, 1}));
    EXPECT_EQ(strides(sdk::ArrayView(&value, {1, 1})), (Strides{8, 8}));
}

TEST(SdkArrayView, CopiesAViewOfTheService) {
    std::array<double, 6> values{};
    std::array<std::uint64_t, 2> shape{2, 3};
    std::array<std::int64_t, 2> strides{-24, 8};
    praenora_array_view given{sizeof(praenora_array_view), PRAENORA_DTYPE_FLOAT64, 2, 0,
                              values.data() + 3, shape.data(), strides.data()};
    const sdk::ArrayView view(given);
    shape = {9, 9};
    strides = {9, 9};
    EXPECT_EQ(view.shape(), (Extents{2, 3}));
    EXPECT_EQ(view.strides(), (Strides{-24, 8}));
    EXPECT_EQ(view.data<double>(), values.data() + 3);
    // No strides mean C-contiguous.
    shape = {2, 3};
    given.strides = nullptr;
    EXPECT_EQ(sdk::ArrayView(given).strides(), (Strides{24, 8}));
}

TEST(SdkArrayView, RefusesWhatIsNoView) {
    double value = 0;
    EXPECT_EQ(thrown_by([&] { sdk::ArrayView(&value, {2, 3}, {8}); }).code(),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(thrown_by([&] { sdk::ArrayView(&value, {2}, {8, 8}); }).code(),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(thrown_by([&] { sdk::ArrayView(&value, Extents(33, 1)); }).code(),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    const sdk::ArrayView view(&value, {1, 1});
    const sdk::Error other = thrown_by([&] { static_cast<void>(view.data<float>()); });
    EXPECT_EQ(other.code(), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_STREQ(other.what(), "the array holds float64, not float32");
    EXPECT_EQ(thrown_by([&] { static_cast<void>(view.extent(2)); }).code(),
              PRAENORA_STATUS_INVALID_ARGUMENT);
}

TEST(SdkArrayView, SlicesOneAxisAway) {
    std::vector<double> values(24);
    const sdk::ArrayView view(values.data(), {2, 3, 4});
    const sdk::ArrayView middle = sdk::slice(view, 1, 2);
    EXPECT_EQ(middle.data<double>(), values.data() + 8);
    EXPECT_EQ(middle.shape(), (Extents{2, 4}));
    EXPECT_EQ(middle.strides(), (Strides{96, 8}));
    // A slice of a slice, down to one element.
    const sdk::ArrayView element = sdk::slice(sdk::slice(middle, 1, 3), 0, 1);
    EXPECT_EQ(element.rank(), 0u);
    EXPECT_EQ(element.data<double>(), values.data() + 12 + 8 + 3);
    // Against a negative stride.
    const sdk::ArrayView backwards(values.data() + 3, {4}, {-8});
    EXPECT_EQ(sdk::slice(backwards, 0, 3).data<double>(), values.data());
    // Without elements there may be no memory either.
    double* const none = nullptr;
    EXPECT_EQ(sdk::slice(sdk::ArrayView(none, {3, 0}), 0, 2).data(), nullptr);

    EXPECT_EQ(thrown_by([&] { sdk::slice(view, 3, 0); }).code(), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(thrown_by([&] { sdk::slice(view, 1, 3); }).code(), PRAENORA_STATUS_INVALID_ARGUMENT);
}

TEST(SdkArrayStores, OpensOneSessionWithTheCreateDocument) {
    FakeStores fake;
    {
        const auto stores = fake.open();
        EXPECT_EQ(fake.sessions, 1);
        EXPECT_EQ(fake.last_create, "{\"c\":1}");
        EXPECT_EQ(fake.calls.back(), "open_session {}");
        EXPECT_EQ(stores->describe(), R"({"service":"fake"})");
    }
    EXPECT_EQ(fake.sessions, 0);
    sdk::SessionOptions options;
    options.concurrency = 2;
    options.max_buffer_bytes = 1024;
    const auto stores = fake.open(options);
    EXPECT_EQ(fake.calls.back(), R"(open_session {"concurrency":2,"max_buffer_bytes":1024})");
}

TEST(SdkArrayStores, NeedsAUsableTable) {
    FakeStores fake;
    const auto refused = [&](const char* what) {
        const sdk::Error error = thrown_by([&] { fake.open(); });
        EXPECT_EQ(error.code(), PRAENORA_STATUS_UNSUPPORTED) << what;
        EXPECT_NE(std::string(error.what()).find("praenora.array-store@0"), std::string::npos);
    };
    fake.table.header.abi_major = 1;
    refused("another major");
    fake.table.header.abi_major = 0;
    fake.table.header.reserved = 1;
    refused("reserved");
    fake.table.header.reserved = 0;
    fake.table.header.struct_size =
        static_cast<std::uint32_t>(PRAENORA_ARRAY_STORE_V0_BASE_SIZE) - 1;
    refused("too short");
    fake.services.register_service(PRAENORA_ARRAY_STORE_SERVICE, 0, nullptr);
    refused("none");
    EXPECT_TRUE(fake.calls.empty());
}

TEST(SdkArrayStores, ReadsArraysIntoBuffersOfItsOwn) {
    FakeStores fake;
    auto stores = fake.open();
    sdk::StoreReader reader = stores->open(R"({"href":"a/x.zarr"})");
    EXPECT_EQ(fake.calls.back(), R"(open_store {"href":"a/x.zarr"})");
    EXPECT_EQ(reader.info(), R"({"arrays":{}})");
    {
        const sdk::ArrayBuffer whole = reader.read("concen\"tration");
        // Built outside EXPECT_EQ, as each expected text here that has a backslash before a quote:
        // MSVC's traditional preprocessor stringizes a raw string as if the quotes inside it
        // delimited string literals, and such a quote then ends the stringized text early.
        const std::string read_quoted = R"(read {"array":"concen\"tration"})";
        EXPECT_EQ(fake.calls.back(), read_quoted);
        EXPECT_EQ(fake.view_size, sizeof(praenora_array_view));
        EXPECT_EQ(whole.view().shape(), (Extents{2, 3}));
        EXPECT_EQ(whole.view().data<double>(), fake.values.data());
        static_cast<void>(reader.read("x", {1, 0}));
        EXPECT_EQ(fake.calls.back(), R"(read {"array":"x","origin":[1,0]})");
        static_cast<void>(reader.read("x", {}, {1, 3}));
        EXPECT_EQ(fake.calls.back(), R"(read {"array":"x","shape":[1,3]})");
        static_cast<void>(reader.read("x", {1, 0}, {1, 3}));
        EXPECT_EQ(fake.calls.back(), R"(read {"array":"x","origin":[1,0],"shape":[1,3]})");
        EXPECT_EQ(fake.buffers, 1);
    }
    EXPECT_EQ(fake.buffers, 0);

    // A buffer outlives its reader and its session, wherever it is moved.
    sdk::ArrayBuffer kept = reader.read("x");
    {
        const sdk::StoreReader moved = std::move(reader);
        EXPECT_EQ(fake.readers, 1);
        stores.reset();
        EXPECT_EQ(fake.sessions, 0);
        kept = moved.read("y"); // the first one is released
        EXPECT_EQ(fake.buffers, 1);
    }
    EXPECT_EQ(fake.readers, 0);
    const sdk::ArrayBuffer last = std::move(kept);
    EXPECT_EQ(last.view().data<double>(), fake.values.data());
    EXPECT_EQ(fake.buffers, 1);
    EXPECT_EQ(kept.view().data(), nullptr); // NOLINT(bugprone-use-after-move)
}

TEST(SdkArrayStores, OpensAPathOfTheParameters) {
    FakeStores fake;
    const auto stores = fake.open();
    static_cast<void>(stores->open_path("data/C:\\x.zarr"));
    EXPECT_EQ(fake.calls.back(), R"(open_path {"path":"data/C:\\x.zarr"})");
    static_cast<void>(stores->open_path("x.zarr", "00ff"));
    EXPECT_EQ(fake.calls.back(), R"(open_path {"path":"x.zarr","directory_sha256":"00ff"})");
}

TEST(SdkArrayStores, WritesArraysAndPublishesTheStore) {
    FakeStores fake;
    const auto stores = fake.open();
    {
        sdk::StoreWriter writer = stores->create("x-1.zarr");
        EXPECT_EQ(fake.calls.back(), R"(create_store {"name":"x-1.zarr"})");
        const std::vector<double> values(6);
        writer.write("mean", sdk::ArrayView(values.data(), {2, 3}), {"time", "ce\"ll"},
                     R"({"units":"mM"})");
        ASSERT_GE(fake.calls.size(), 2u);
        const std::string create_mean =
            R"(create_array {"name":"mean","dtype":"float64","shape":[2,3],)"
            R"("dimensions":["time","ce\"ll"],"attributes":{"units":"mM"}})";
        EXPECT_EQ(fake.calls[fake.calls.size() - 2], create_mean);
        EXPECT_EQ(fake.calls.back(), R"(write {"array":"mean"})");
        EXPECT_EQ(fake.written.data, values.data());
        EXPECT_EQ(fake.written.dtype, PRAENORA_DTYPE_FLOAT64);
        EXPECT_EQ(fake.written_shape, (Extents{2, 3}));
        EXPECT_EQ(fake.written_strides, (Strides{24, 8}));
        EXPECT_EQ(writer.commit(), R"({"href":"a/x.zarr"})");
        EXPECT_EQ(fake.calls.back(), "commit ");
        EXPECT_EQ(fake.writers, 1);
    }
    EXPECT_EQ(fake.writers, 0);
}

TEST(SdkArrayStores, CreatesArraysWithOptionsAndWritesRegions) {
    FakeStores fake;
    const auto stores = fake.open();
    sdk::StoreOptions store;
    store.attributes_json = R"({"title":"x"})";
    store.digest = false;
    sdk::StoreWriter writer = stores->create("x.zarr", store);
    EXPECT_EQ(fake.calls.back(),
              R"(create_store {"name":"x.zarr","attributes":{"title":"x"},"digest":false})");

    writer.create_array("plain", PRAENORA_DTYPE_UINT8, {}, {});
    EXPECT_EQ(fake.calls.back(), R"(create_array {"name":"plain","dtype":"uint8","shape":[]})");
    sdk::ArrayOptions options;
    options.attributes_json = R"({"units":"mM"})";
    options.chunks = {10, 20};
    options.shards = {100, 200};
    options.compression_json = R"({"name":"zstd","level":3})";
    options.fill_value_json = "\"NaN\"";
    writer.create_array("tuned", PRAENORA_DTYPE_FLOAT32, {1000, 2000}, {"y", "x"}, options);
    EXPECT_EQ(fake.calls.back(),
              R"(create_array {"name":"tuned","dtype":"float32","shape":[1000,2000],)"
              R"("dimensions":["y","x"],"attributes":{"units":"mM"},"chunks":[10,20],)"
              R"("shards":[100,200],"compression":{"name":"zstd","level":3},)"
              R"("fill_value":"NaN"})");
    const std::vector<float> values(200);
    writer.write_region("tuned", sdk::ArrayView(values.data(), {10, 20}), {30, 0});
    EXPECT_EQ(fake.calls.back(), R"(write {"array":"tuned","origin":[30,0]})");
    writer.write_region("tuned", sdk::ArrayView(values.data(), {10, 20}));
    EXPECT_EQ(fake.calls.back(), R"(write {"array":"tuned"})");

    // Names are text, whatever they hold: the service judges them.
    writer.create_array("a\"b", PRAENORA_DTYPE_BOOL, {}, {});
    const std::string create_quoted = R"(create_array {"name":"a\"b","dtype":"bool","shape":[]})";
    EXPECT_EQ(fake.calls.back(), create_quoted);
    writer.write_region("a\"b", sdk::ArrayView(values.data(), {1}));
    const std::string write_quoted = R"(write {"array":"a\"b"})";
    EXPECT_EQ(fake.calls.back(), write_quoted);
    static_cast<void>(stores->create("a\"b"));
    const std::string store_quoted = R"(create_store {"name":"a\"b"})";
    EXPECT_EQ(fake.calls.back(), store_quoted);

    const std::size_t before = fake.calls.size();
    EXPECT_EQ(thrown_by([&] { writer.create_array("none", 99, {}, {}); }).code(),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(fake.calls.size(), before);
}

TEST(SdkArrayStores, RefusesTextThatIsNotUtf8) {
    // As a literal of an editor or a compiler with another encoding has it: replaced by U+FFFD, two
    // names would become one, and a path another.
    const std::string latin1 = "\xB5m";
    FakeStores fake;
    const auto stores = fake.open();
    const sdk::StoreReader reader = stores->open("{}");
    sdk::StoreWriter writer = stores->create("x");
    const double value = 1;
    const sdk::ArrayView view(&value, {1});
    const std::size_t before = fake.calls.size();
    const auto refused = [&](const std::string& member, auto&& call) {
        const sdk::Error error = thrown_by(call);
        EXPECT_EQ(error.code(), PRAENORA_STATUS_INVALID_ARGUMENT) << member;
        EXPECT_EQ(error.what(), "praenora.array-store: \"" + member + "\" is not UTF-8 text");
    };
    refused("path", [&] { static_cast<void>(stores->open_path(latin1)); });
    refused("directory_sha256", [&] { static_cast<void>(stores->open_path("x", latin1)); });
    refused("name", [&] { static_cast<void>(stores->create(latin1)); });
    refused("array", [&] { static_cast<void>(reader.read(latin1)); });
    refused("name", [&] { writer.write(latin1, view, {}); });
    refused("dimensions", [&] { writer.write("a", view, {latin1}); });
    refused("array", [&] { writer.write_region("x\xC3", view); });
    EXPECT_EQ(fake.calls.size(), before);
    writer.write("a", view, {"\xC2\xB5m"});
    EXPECT_EQ(fake.calls[before],
              "create_array {\"name\":\"a\",\"dtype\":\"float64\",\"shape\":[1],"
              "\"dimensions\":[\"\xC2\xB5m\"]}");
}

TEST(SdkArrayStores, TakesOneJsonValueForEachPart) {
    FakeStores fake;
    const auto stores = fake.open();
    sdk::StoreWriter writer = stores->create("x");
    const std::size_t before = fake.calls.size();
    const auto refused = [&](const std::string& member, auto&& call) {
        const sdk::Error error = thrown_by(call);
        EXPECT_EQ(error.code(), PRAENORA_STATUS_INVALID_ARGUMENT) << member;
        EXPECT_EQ(error.what(),
                  "praenora.array-store: \"" + member + "\" is not the text of one JSON value");
    };
    // Text that would add a member to the request, or end it early.
    for (const char* text : {R"({"title":"x"},"digest":false)", R"({}, "digest":false)", "{}}",
                             "{", "\"x", "[1,2", "{\"a\":\"}", "]", ",", " ", "\"a\" \"b\"",
                             "1,2"}) {
        sdk::StoreOptions options;
        options.attributes_json = text;
        refused("attributes", [&] { static_cast<void>(stores->create("y", options)); });
    }
    const auto create = [&](const sdk::ArrayOptions& options) {
        writer.create_array("a", PRAENORA_DTYPE_FLOAT64, {}, {}, options);
    };
    sdk::ArrayOptions options;
    options.attributes_json = R"({"units":"mM"},"fill_value":7)";
    refused("attributes", [&] { create(options); });
    options = {};
    options.compression_json = R"({"name":"none"},"shards":[1])";
    refused("compression", [&] { create(options); });
    options = {};
    options.fill_value_json = R"(0,"shards":[1])";
    refused("fill_value", [&] { create(options); });
    EXPECT_EQ(fake.calls.size(), before);
    // Values of every kind, with space around them.
    options.attributes_json = " {\"a\": [{}, \"},\", null]} ";
    options.fill_value_json = " -1.5e3\n";
    create(options);
    EXPECT_EQ(fake.calls.back(),
              "create_array {\"name\":\"a\",\"dtype\":\"float64\",\"shape\":[],"
              "\"attributes\": {\"a\": [{}, \"},\", null]} ,\"fill_value\": -1.5e3\n}");
    for (const char* text : {"\"NaN\"", "[0, 1]", "true"}) {
        options.fill_value_json = text;
        create(options);
    }
}

TEST(SdkArrayStores, ThrowsTheServicesErrors) {
    FakeStores fake;
    const auto stores = fake.open();
    const auto error_of = [&](praenora_status status, std::string document) {
        fake.fail = "open_store";
        fake.fail_status = status;
        fake.fail_error = std::move(document);
        return thrown_by([&] { static_cast<void>(stores->open("{}")); });
    };
    // The service's own code, message and details.
    const sdk::Error usual = error_of(
        PRAENORA_STATUS_DATA_INVALID,
        R"({"code":12,"details":{"reason":"digest","store":"a\"}b"},"message":"the store's files )"
        R"(\"a\\b\" d\u0069ffer\n\u00e9 \ud83d\ude00 é \uFB01"})");
    EXPECT_EQ(usual.code(), PRAENORA_STATUS_DATA_INVALID);
    EXPECT_STREQ(usual.what(), "the store's files \"a\\b\" differ\n\xC3\xA9 \xF0\x9F\x98\x80 é "
                               "\xEF\xAC\x81");
    const std::string usual_details = R"({"reason":"digest","store":"a\"}b"})";
    EXPECT_EQ(usual.details_json(), usual_details);
    // In any order, with space, with other members and without details.
    const sdk::Error spaced = error_of(
        PRAENORA_STATUS_CANCELLED,
        " { \"message\" : \"stopped\" , \"more\" : [ { \"message\" : \"no\" } , -1.5e3 , null ] , "
        "\"code\" : 7 } \n");
    EXPECT_EQ(spaced.code(), PRAENORA_STATUS_CANCELLED);
    EXPECT_STREQ(spaced.what(), "stopped");
    EXPECT_EQ(spaced.details_json(), "{}");

    // Anything else names the function and the status.
    for (const std::string& document :
         {std::string(), std::string("no JSON"), std::string("{"), std::string("[]"),
          std::string(R"({"message")"), std::string(R"({"message":)"),
          std::string(R"({"message":"x)"), std::string(R"({"message":"x"})").substr(0, 13),
          std::string(R"({"message":7})"), std::string(R"({"message":""})"),
          std::string(R"({"message":"\q"})"), std::string(R"({"message":"\u12"})"),
          std::string(R"({"message":"\ud800"})"), std::string(R"({"message":"\udc00 x"})"),
          std::string(R"({"message":"\ud800\u0041"})"), std::string(R"({"message":"x\)"),
          std::string(R"({"details":{"a":1)"), std::string(R"({"message" "x"})"),
          std::string(R"({"message":"x" "details":{}})"), std::string(R"({,"message":"x"})")}) {
        const sdk::Error error = error_of(PRAENORA_STATUS_IO_ERROR, document);
        EXPECT_EQ(error.code(), PRAENORA_STATUS_IO_ERROR) << document;
        EXPECT_STREQ(error.what(),
                     "praenora.array-store.open_store failed with status 9 (IO_ERROR)")
            << document;
        EXPECT_EQ(error.details_json(), "{}") << document;
    }
    // Details that are no object are left out, the message kept.
    const sdk::Error listed =
        error_of(PRAENORA_STATUS_IO_ERROR, R"({"details":[1],"message":"m"})");
    EXPECT_STREQ(listed.what(), "m");
    EXPECT_EQ(listed.details_json(), "{}");
}

TEST(SdkArrayStores, EveryFunctionReportsItsFailure) {
    FakeStores fake;
    fake.fail_error = R"({"code":12,"details":{},"message":"broken"})";
    const auto stores = fake.open();
    const sdk::StoreReader reader = stores->open("{}");
    sdk::StoreWriter writer = stores->create("x");
    const double value = 1;
    const sdk::ArrayView view(&value, Extents{});
    const auto broken = [&](const std::string& function, auto&& call) {
        fake.fail = function;
        const sdk::Error error = thrown_by(call);
        EXPECT_EQ(error.code(), PRAENORA_STATUS_DATA_INVALID) << function;
        EXPECT_STREQ(error.what(), function == "describe" ? "praenora.array-store.describe failed "
                                                            "with status 12 (DATA_INVALID)"
                                                          : "broken");
    };
    broken("open_session", [&] { fake.open(); });
    broken("describe", [&] { static_cast<void>(stores->describe()); });
    broken("open_store", [&] { static_cast<void>(stores->open("{}")); });
    broken("open_path", [&] { static_cast<void>(stores->open_path("x")); });
    broken("read", [&] { static_cast<void>(reader.read("x")); });
    broken("create_store", [&] { static_cast<void>(stores->create("y")); });
    broken("create_array", [&] { writer.create_array("x", PRAENORA_DTYPE_BOOL, {}, {}); });
    broken("create_array", [&] { writer.write("x", view, {}); });
    broken("write", [&] { writer.write("x", view, {}); });
    broken("write", [&] { writer.write_region("x", view); });
    broken("commit", [&] { static_cast<void>(writer.commit()); });
    EXPECT_EQ(fake.sessions, 1);
    EXPECT_EQ(fake.readers, 1);
    EXPECT_EQ(fake.writers, 1);
    EXPECT_EQ(fake.buffers, 0);
}

TEST(SdkArrayStores, ReportsTextThatItCannotKeep) {
    sdk::detail::TextSink sink;
    praenora_sink* const c_sink = sink.get();
    EXPECT_EQ(c_sink->write(c_sink->context, "ab", 2), PRAENORA_STATUS_OK);
    EXPECT_EQ(c_sink->write(c_sink->context, "c", sink.text().max_size()),
              PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(sink.text(), "ab");
}

TEST(SdkArrayStores, OwnsEachHandleOnce) {
    static_assert(!std::is_copy_constructible_v<sdk::ArrayStores>);
    static_assert(!std::is_copy_constructible_v<sdk::StoreReader>);
    static_assert(!std::is_copy_constructible_v<sdk::StoreWriter>);
    static_assert(!std::is_copy_constructible_v<sdk::ArrayBuffer>);
    static_assert(std::is_nothrow_move_constructible_v<sdk::StoreReader>);
    static_assert(std::is_nothrow_move_constructible_v<sdk::StoreWriter>);
    static_assert(std::is_nothrow_move_constructible_v<sdk::ArrayBuffer>);
    static_assert(std::is_nothrow_move_assignable_v<sdk::ArrayBuffer>);
    // Neither a buffer nor a view hands out what would end with it, when it ends at once.
    static_assert(has_view<const sdk::ArrayBuffer&> && !has_view<sdk::ArrayBuffer> &&
                  !has_view<const sdk::ArrayBuffer>);
    static_assert(has_c_view<const sdk::ArrayView&> && !has_c_view<sdk::ArrayView> &&
                  !has_c_view<const sdk::ArrayView>);
    const auto info = [](auto&& reader) -> decltype(auto) {
        return std::forward<decltype(reader)>(reader).info();
    };
    static_assert(returns_value<sdk::StoreReader, decltype(info)>);
    static_assert(!returns_value<const sdk::StoreReader&, decltype(info)>);
    FakeStores fake;
    EXPECT_EQ(info(fake.open()->open("{}")), R"({"arrays":{}})");
    {
        sdk::ArrayStores stores = std::move(*fake.open());
        EXPECT_EQ(fake.sessions, 1);
        sdk::StoreWriter first = stores.create("a");
        sdk::StoreWriter second = stores.create("b");
        EXPECT_EQ(fake.writers, 2);
        first = std::move(second);
        EXPECT_EQ(fake.writers, 1);
    }
    EXPECT_EQ(fake.sessions, 0);
    EXPECT_EQ(fake.writers, 0);
}
