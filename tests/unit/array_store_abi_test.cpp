// The array view header (praenora/sdk/array.h) and the array store service header
// (praenora/sdk/array_store.h): names, versions, limits and data types, the layout of the view and
// the table, and agreement between the C and C++ views of them (array_store_c99_check.c is compiled
// as C99 into this executable).
//
// array_store.h comes first, and the C file includes array.h first: each header stands alone.
#include <praenora/sdk/array_store.h>

#include <praenora/sdk/array.h>

#include <gtest/gtest.h>

#include <complex>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>

extern "C" {
// Defined in array_store_c99_check.c. Returns 0 when every check passes, otherwise the number of
// the first failing check.
int praenora_array_store_c99_check(void);
// Fills out[0..kLayoutCount) with sizes and offsets as the C compiler sees them, in the order of
// cpp_layout() below.
void praenora_array_store_c99_layout(std::size_t* out);
}

namespace {

constexpr std::size_t kLayoutCount = 15;
constexpr std::size_t kFn = sizeof(void (*)(void));

void cpp_layout(std::size_t* out) {
    out[0] = sizeof(praenora_array_view);
    out[1] = offsetof(praenora_array_view, dtype);
    out[2] = offsetof(praenora_array_view, rank);
    out[3] = offsetof(praenora_array_view, reserved);
    out[4] = offsetof(praenora_array_view, data);
    out[5] = offsetof(praenora_array_view, shape);
    out[6] = offsetof(praenora_array_view, strides);
    out[7] = PRAENORA_ARRAY_VIEW_V0_SIZE;
    out[8] = sizeof(praenora_array_store_v0);
    out[9] = offsetof(praenora_array_store_v0, context);
    out[10] = offsetof(praenora_array_store_v0, describe);
    out[11] = offsetof(praenora_array_store_v0, read);
    out[12] = offsetof(praenora_array_store_v0, write);
    out[13] = offsetof(praenora_array_store_v0, close_session);
    out[14] = PRAENORA_ARRAY_STORE_V0_BASE_SIZE;
}

} // namespace

TEST(ArrayView, DataTypesHaveTheirNumbersNamesAndSizes) {
    struct Case {
        std::uint32_t dtype;
        std::uint32_t number;
        const char* name;
        std::size_t size;
    };
    const Case cases[] = {
        {PRAENORA_DTYPE_BOOL, 1, "bool", 1},
        {PRAENORA_DTYPE_INT8, 2, "int8", sizeof(std::int8_t)},
        {PRAENORA_DTYPE_INT16, 3, "int16", sizeof(std::int16_t)},
        {PRAENORA_DTYPE_INT32, 4, "int32", sizeof(std::int32_t)},
        {PRAENORA_DTYPE_INT64, 5, "int64", sizeof(std::int64_t)},
        {PRAENORA_DTYPE_UINT8, 6, "uint8", sizeof(std::uint8_t)},
        {PRAENORA_DTYPE_UINT16, 7, "uint16", sizeof(std::uint16_t)},
        {PRAENORA_DTYPE_UINT32, 8, "uint32", sizeof(std::uint32_t)},
        {PRAENORA_DTYPE_UINT64, 9, "uint64", sizeof(std::uint64_t)},
        {PRAENORA_DTYPE_FLOAT16, 10, "float16", 2},
        {PRAENORA_DTYPE_FLOAT32, 11, "float32", sizeof(float)},
        {PRAENORA_DTYPE_FLOAT64, 12, "float64", sizeof(double)},
        {PRAENORA_DTYPE_COMPLEX64, 13, "complex64", sizeof(std::complex<float>)},
        {PRAENORA_DTYPE_COMPLEX128, 14, "complex128", sizeof(std::complex<double>)},
    };
    std::set<std::string> names;
    for (const Case& item : cases) {
        SCOPED_TRACE(item.name);
        EXPECT_EQ(item.dtype, item.number);
        ASSERT_NE(praenora_dtype_name(item.dtype), nullptr);
        EXPECT_STREQ(praenora_dtype_name(item.dtype), item.name);
        EXPECT_EQ(praenora_dtype_size(item.dtype), item.size);
        names.insert(praenora_dtype_name(item.dtype));
    }
    EXPECT_EQ(names.size(), 14u);
}

TEST(ArrayView, OtherNumbersAreNoDataType) {
    for (const std::uint32_t dtype : {0u, 15u, 4294967295u}) {
        EXPECT_EQ(praenora_dtype_name(dtype), nullptr) << dtype;
        EXPECT_EQ(praenora_dtype_size(dtype), 0u) << dtype;
    }
}

TEST(ArrayView, FieldsFollowTheDeclaredOrder) {
    EXPECT_EQ(PRAENORA_ARRAY_MAX_RANK, 32u);
    EXPECT_EQ(offsetof(praenora_array_view, struct_size), 0u);
    EXPECT_EQ(offsetof(praenora_array_view, dtype), 4u);
    EXPECT_EQ(offsetof(praenora_array_view, rank), 8u);
    EXPECT_EQ(offsetof(praenora_array_view, reserved), 12u);
    EXPECT_EQ(offsetof(praenora_array_view, data), 16u);
    EXPECT_EQ(offsetof(praenora_array_view, shape), 16u + sizeof(void*));
    EXPECT_EQ(offsetof(praenora_array_view, strides), 16u + 2 * sizeof(void*));
    EXPECT_EQ(sizeof(praenora_array_view), 16u + 3 * sizeof(void*));
    EXPECT_EQ(PRAENORA_ARRAY_VIEW_V0_SIZE, sizeof(praenora_array_view));
}

TEST(ArrayStoreAbi, NameAndVersion) {
    EXPECT_STREQ(PRAENORA_ARRAY_STORE_SERVICE, "praenora.array-store");
    EXPECT_EQ(PRAENORA_ARRAY_STORE_SERVICE_MAJOR, 0u);
    EXPECT_EQ(PRAENORA_ARRAY_STORE_SERVICE_MINOR, 0u);
}

TEST(ArrayStoreAbi, LimitsMatchTheSpecification) {
    EXPECT_EQ(PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE, std::size_t{16777216});
    EXPECT_EQ(PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE, std::size_t{16777216});
    EXPECT_EQ(PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE, std::uint64_t{536870912});
    EXPECT_EQ(PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE, std::uint64_t{134217728});
    EXPECT_EQ(PRAENORA_ARRAY_STORE_MAX_CHUNKS, std::uint64_t{1048576});
    EXPECT_EQ(PRAENORA_ARRAY_STORE_DEFAULT_CONCURRENCY, 8u);
    EXPECT_EQ(PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE, std::uint64_t{8589934592});
}

TEST(ArrayStoreAbi, FieldsFollowTheDeclaredOrder) {
    EXPECT_EQ(offsetof(praenora_array_store_v0, header), 0u);
    EXPECT_EQ(offsetof(praenora_array_store_v0, context), sizeof(praenora_api_header));
    const std::size_t first = sizeof(praenora_api_header) + sizeof(void*);
    EXPECT_EQ(offsetof(praenora_array_store_v0, describe), first);
    EXPECT_EQ(offsetof(praenora_array_store_v0, open_session), first + kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, open_store), first + 2 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, open_path), first + 3 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, read), first + 4 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, release), first + 5 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, close_reader), first + 6 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, create_store), first + 7 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, create_array), first + 8 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, write), first + 9 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, commit), first + 10 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, close_writer), first + 11 * kFn);
    EXPECT_EQ(offsetof(praenora_array_store_v0, close_session), first + 12 * kFn);
    EXPECT_EQ(sizeof(praenora_array_store_v0), first + 13 * kFn);
    EXPECT_EQ(PRAENORA_ARRAY_STORE_V0_BASE_SIZE, sizeof(praenora_array_store_v0));
}

TEST(ArrayStoreAbi, HeadersCompileAsC99) {
    EXPECT_EQ(praenora_array_store_c99_check(), 0);
    EXPECT_EQ(praenora_array_store_c99_check(), 0) << "the check can run again in one process";
}

TEST(ArrayStoreAbi, CAndCppAgreeOnLayout) {
    std::size_t c[kLayoutCount] = {};
    std::size_t cpp[kLayoutCount] = {};
    praenora_array_store_c99_layout(c);
    cpp_layout(cpp);
    for (std::size_t i = 0; i < kLayoutCount; ++i) {
        EXPECT_EQ(c[i], cpp[i]) << "layout entry " << i;
    }
}
