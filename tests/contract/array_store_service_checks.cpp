// The service checks of praenora.array-store@0 (array_store_service_checks.hpp). Every check uses
// only the table, the provider's manifest and describe() document and the rules of
// docs/specs/array-store-service.md, so that any provider of the service can be checked. The
// stores of other software are written here file by file.
#include "array_store_service_checks.hpp"

#include "directory_checks.hpp"

#include "core/sha256.hpp"
#include "provider/provider_loader.hpp"
#include "provider/provider_manifest.hpp"

#include <praenora/runtime/error.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace praenora::test {

namespace {

namespace fs = std::filesystem;
using array_store::Array;
using array_store::Call;
using array_store::Client;
using array_store::Extents;
using array_store::Host;
using array_store::json;
using array_store::Reader;
using array_store::Session;
using array_store::Sink;
using array_store::Step;
using array_store::Strides;
using array_store::View;
using array_store::Writer;

constexpr const char* kService = PRAENORA_ARRAY_STORE_SERVICE;

// An array named "a", with the members of `more`.
json array_of(const char* dtype, const Extents& shape, const json& more = json::object()) {
    json array = {{"name", "a"}, {"dtype", dtype}, {"shape", shape}};
    array.update(more);
    return array;
}

const json kWhole = {{"array", "a"}};

json region(const Extents& origin, const Extents& shape) {
    return {{"array", "a"}, {"origin", origin}, {"shape", shape}};
}

// The bytes of a C-contiguous array of `count` elements of the type `dtype`, whatever they are:
// numbers that are not finite and negative zeros among them; of a bool, 0 or 1.
std::string some_bytes(std::uint32_t dtype, std::size_t count) {
    std::mt19937 random(dtype);
    std::string bytes(count * praenora_dtype_size(dtype), '\0');
    for (char& byte : bytes) {
        byte = static_cast<char>(random() % (dtype == PRAENORA_DTYPE_BOOL ? 2 : 256));
    }
    return bytes;
}

template <class T> std::vector<T> counting(std::size_t count, T first = T(1)) {
    std::vector<T> values(count);
    for (std::size_t i = 0; i < count; ++i) {
        values[i] = first + static_cast<T>(i);
    }
    return values;
}

void write_file(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << bytes;
    out.close();
    ASSERT_TRUE(out.good()) << path;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The regular files below `directory`, by their paths with '/', sorted by the bytes of the path.
std::vector<std::string> files_below(const fs::path& directory) {
    std::vector<std::string> files;
    for (const auto& entry : fs::recursive_directory_iterator(directory)) {
        if (entry.is_regular_file()) {
            files.push_back(entry.path().lexically_relative(directory).generic_u8string());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

// The directory digest of docs/specs/python-service.md, written out here so that a provider's is
// compared with another implementation of the text.
std::string expected_digest(const fs::path& directory) {
    std::string lines;
    for (const std::string& file : files_below(directory)) {
        lines += detail::sha256_hex(read_file(directory / fs::u8path(file))) + "  " + file + "\n";
    }
    return detail::sha256_hex(lines);
}

// The zarr.json of an array as other software may write it, with raw chunks.
json foreign_array(const char* dtype, const Extents& shape, const Extents& chunks,
                   const json& fill, const json& more = json::object()) {
    json document = {
        {"zarr_format", 3},
        {"node_type", "array"},
        {"shape", shape},
        {"data_type", dtype},
        {"chunk_grid", {{"name", "regular"}, {"configuration", {{"chunk_shape", chunks}}}}},
        {"chunk_key_encoding", {{"name", "default"}}},
        {"fill_value", fill},
        {"codecs", json::array({{{"name", "bytes"}, {"configuration", {{"endian", "little"}}}}})}};
    document.update(more);
    return document;
}

const char* kGroup = R"({"zarr_format":3,"node_type":"group"})";

// Numbers as they lie in a chunk, in the byte order given.
template <class T> std::string stored_bytes(const std::vector<T>& values, bool little = true) {
    std::string bytes;
    for (const T value : values) {
        char element[sizeof(T)];
        std::memcpy(element, &value, sizeof value);
        const std::uint16_t one = 1;
        char first = 0;
        std::memcpy(&first, &one, 1);
        if ((first == 1) != little) {
            std::reverse(element, element + sizeof element);
        }
        bytes.append(element, sizeof element);
    }
    return bytes;
}

} // namespace

const praenora_array_store_v0* load_array_store_table(const fs::path& manifest_path) {
    const detail::ProviderManifest manifest = detail::load_provider_manifest(manifest_path);
    const detail::LoadedProvider& provider = detail::load_provider(
        manifest,
        {detail::ServiceVersion{kService, PRAENORA_ARRAY_STORE_SERVICE_MAJOR,
                                PRAENORA_ARRAY_STORE_SERVICE_MINOR}},
        std::nullopt, nullptr);
    return static_cast<const praenora_array_store_v0*>(
        provider.service(kService, PRAENORA_ARRAY_STORE_SERVICE_MAJOR));
}

void PrintTo(const ArrayStoreCase& array_store_case, std::ostream* out) {
    *out << array_store_case.name;
}

std::string array_store_case_name(const ::testing::TestParamInfo<ArrayStoreCase>& info) {
    return info.param.name;
}

// ---------------------------------------------------------------------------------------------
// The suite's own functions.

void ArrayStoreService::SetUp() {
    try {
        calls_ = Client(load_array_store_table(GetParam().manifest));
    } catch (const Error& error) {
        FAIL() << "the provider of " << GetParam().manifest.u8string()
               << " does not load: " << error.what() << " " << error.details_json();
    }
    ASSERT_NE(calls_.table(), nullptr) << "the provider offers no praenora.array-store@0 table";
    const Call described = calls_.describe();
    ASSERT_TRUE(described.ok()) << described;
    description_ = described.document();
    ASSERT_TRUE(description_.is_object()) << described;
    const Call opened = calls_.open_session(session_, step_.create());
    ASSERT_TRUE(opened.ok()) << opened;
    ASSERT_NE(session_, nullptr);
}

bool ArrayStoreService::offers(const char* list, const std::string& name) const {
    const json names = description_.value(list, json::array());
    return std::find(names.begin(), names.end(), name) != names.end();
}

Writer ArrayStoreService::create_store(const json& store) const {
    Writer writer;
    const Call call = calls_.create_store(session_, writer, store);
    EXPECT_TRUE(call.ok()) << call;
    return writer;
}

void ArrayStoreService::create_array(const Writer& writer, const json& array) const {
    const Call call = calls_.create_array(writer, array);
    EXPECT_TRUE(call.ok()) << array.dump() << ": " << call;
}

void ArrayStoreService::write(const Writer& writer, const json& request, const View& view) const {
    const Call call = calls_.write(writer, request, view.get());
    EXPECT_TRUE(call.ok()) << request.dump() << ": " << call;
}

json ArrayStoreService::commit(const Writer& writer) const {
    const Call call = calls_.commit(writer);
    EXPECT_TRUE(call.ok()) << call;
    return call.document();
}

Reader ArrayStoreService::open(const json& reference) const {
    Reader reader;
    const Call call = calls_.open_store(session_, reader, reference);
    EXPECT_TRUE(call.ok()) << call;
    return reader;
}

json ArrayStoreService::info(const json& reference) const {
    Reader reader;
    const Call call = calls_.open_store(session_, reader, reference);
    EXPECT_TRUE(call.ok()) << call;
    return call.document();
}

Array ArrayStoreService::read(const Reader& reader, const json& request) const {
    Array array;
    const Call call = calls_.read(reader, array, request);
    EXPECT_TRUE(call.ok()) << request.dump() << ": " << call;
    return array;
}

void ArrayStoreService::expect_failure(const Call& call, praenora_status status,
                                       const json& details) const {
    EXPECT_EQ(call.status, status) << call;
    EXPECT_EQ(call.out, "") << "a failed call wrote a result";
    const json document = call.failure();
    ASSERT_TRUE(document.is_object()) << call;
    EXPECT_EQ(document.dump(), call.error) << "the error document is not canonical JSON";
    EXPECT_EQ(document.value("code", -1), status) << call;
    EXPECT_NE(document.value("message", ""), "") << call;
    EXPECT_EQ(call.detail("service"), kService) << call;
    for (const auto& [name, value] : details.items()) {
        EXPECT_EQ(call.details().value(name, json("<none>")), value) << name << ": " << call;
    }
    expect_no_directory(document);
}

void ArrayStoreService::expect_no_directory(const json& document) const {
    std::vector<std::string> forms = directory_forms({step_.scratch()});
    forms.emplace_back(Step::kMark);
    expect_names_none(document, forms);
}

fs::path ArrayStoreService::staging() const {
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(step_.work())) {
        if (entry.path().filename().u8string().front() == '.') {
            found.push_back(entry.path());
        }
    }
    EXPECT_EQ(found.size(), 1u) << "not one writer";
    return found.empty() ? step_.work() / "none" : found.front();
}

void ArrayStoreService::expect_spoiled(const Writer& writer) const {
    expect_failure(calls_.commit(writer), PRAENORA_STATUS_INVALID_STATE, {{"reason", "spoiled"}});
}

// ---------------------------------------------------------------------------------------------
// The table and describe().

TEST_P(ArrayStoreService, TheTableFollowsItsHeader) {
    const praenora_array_store_v0& table = *calls_.table();
    EXPECT_EQ(table.header.abi_major, PRAENORA_ARRAY_STORE_SERVICE_MAJOR);
    EXPECT_EQ(table.header.reserved, 0u);
    ASSERT_GE(table.header.struct_size, PRAENORA_ARRAY_STORE_V0_BASE_SIZE);
    EXPECT_TRUE(table.describe && table.open_session && table.open_store && table.open_path &&
                table.read && table.release && table.close_reader && table.create_store &&
                table.create_array && table.write && table.commit && table.close_writer &&
                table.close_session);
}

TEST_P(ArrayStoreService, DescribeSaysWhatTheManifestSays) {
    const Call call = calls_.describe();
    EXPECT_EQ(call.out, description_.dump()) << "not canonical, or not the same every time";
    EXPECT_EQ(description_.value("service", ""), kService);
    EXPECT_EQ(description_.value("version", json()),
              (json{{"major", 0}, {"minor", calls_.table()->header.abi_minor}}));
    const json manifest = json::parse(read_file(GetParam().manifest));
    EXPECT_EQ(description_.value("engine", json()), manifest.at("engine"));
    EXPECT_EQ(description_.value("dtypes", json()),
              (json{"bool", "complex128", "complex64", "float16", "float32", "float64", "int16",
                    "int32", "int64", "int8", "uint16", "uint32", "uint64", "uint8"}));
    for (const char* list : {"codecs", "compressions"}) {
        const auto names = description_.value(list, std::vector<std::string>());
        EXPECT_TRUE(std::is_sorted(names.begin(), names.end())) << list;
        EXPECT_EQ(std::adjacent_find(names.begin(), names.end()), names.end()) << list;
    }
    EXPECT_TRUE(offers("codecs", "bytes"));
    EXPECT_TRUE(offers("compressions", "none"));
    EXPECT_TRUE(description_.value("sharding", json()).is_boolean());
    // What it writes, it reads.
    for (const char* codec : {"gzip", "zstd"}) {
        EXPECT_TRUE(!offers("compressions", codec) || offers("codecs", codec)) << codec;
    }
    EXPECT_TRUE(!description_.value("sharding", false) ||
                (offers("codecs", "sharding_indexed") && offers("codecs", "crc32c")));
}

// ---------------------------------------------------------------------------------------------
// Arrays there and back.

TEST_P(ArrayStoreService, EveryDataTypeReadsBackBitForBit) {
    const Writer writer = create_store({{"name", "s"}});
    const Extents shape = {3, 4, 5};
    for (std::uint32_t dtype = 1; dtype <= 14; ++dtype) {
        const std::string bytes = some_bytes(dtype, 60);
        // Aligned for every type.
        std::vector<std::complex<double>> memory(60);
        std::memcpy(memory.data(), bytes.data(), bytes.size());
        create_array(writer, {{"name", praenora_dtype_name(dtype)},
                              {"dtype", praenora_dtype_name(dtype)},
                              {"shape", shape},
                              {"chunks", {2, 4, 3}}});
        write(writer, {{"array", praenora_dtype_name(dtype)}}, View(dtype, memory.data(), shape));
    }
    const Reader reader = open(commit(writer));
    for (std::uint32_t dtype = 1; dtype <= 14; ++dtype) {
        const Array array = read(reader, {{"array", praenora_dtype_name(dtype)}});
        ASSERT_NE(array.buffer, nullptr);
        EXPECT_EQ(array.view.dtype, dtype);
        EXPECT_EQ(array.shape(), shape);
        const auto item = static_cast<std::int64_t>(praenora_dtype_size(dtype));
        EXPECT_EQ(array.strides(), (Strides{20 * item, 5 * item, item}));
        EXPECT_TRUE(array.bytes() == some_bytes(dtype, 60)) << praenora_dtype_name(dtype);
    }
}

TEST_P(ArrayStoreService, ArraysOfEveryRankAndWithoutElements) {
    Extents deep(PRAENORA_ARRAY_MAX_RANK, 1);
    deep[3] = 2;
    deep[31] = 3;
    const Extents shapes[] = {{}, {1}, {7}, {0}, {3, 0, 2}, deep};
    const std::vector<std::int32_t> values = counting<std::int32_t>(7);
    int number = 0;
    for (const Extents& shape : shapes) {
        const Writer writer = create_store({{"name", "s" + std::to_string(number++)}});
        create_array(writer, array_of("int32", shape));
        write(writer, kWhole, View(PRAENORA_DTYPE_INT32, values.data(), shape));
        const Reader reader = open(commit(writer));
        const Array array = read(reader, kWhole);
        ASSERT_NE(array.buffer, nullptr);
        ASSERT_EQ(array.view.rank, shape.size());
        if (!shape.empty()) {
            EXPECT_EQ(array.shape(), shape);
        }
        EXPECT_EQ(array.values<std::int32_t>(),
                  counting<std::int32_t>(static_cast<std::size_t>(array.count())));
    }
}

TEST_P(ArrayStoreService, TheStridesOfTheModulesMemoryDoNotMatter) {
    // The array [[1, 2, 3], [4, 5, 6]] in five layouts: they read back equal, and their stores hold
    // the same bytes.
    const std::vector<double> rows = {1, 2, 3, 4, 5, 6};
    const std::vector<double> columns = {1, 4, 2, 5, 3, 6};
    const std::vector<double> backwards = {6, 5, 4, 3, 2, 1};
    const std::vector<double> gaps = {1, 0, 2, 0, 3, 0, 0, 4, 0, 5, 0, 6};
    const Extents shape = {2, 3};
    const View layouts[] = {
        View(PRAENORA_DTYPE_FLOAT64, rows.data(), shape),
        View(PRAENORA_DTYPE_FLOAT64, rows.data(), shape, {24, 8}),
        View(PRAENORA_DTYPE_FLOAT64, columns.data(), shape, {8, 16}),
        View(PRAENORA_DTYPE_FLOAT64, backwards.data() + 5, shape, {-24, -8}),
        View(PRAENORA_DTYPE_FLOAT64, gaps.data(), shape, {56, 16}),
    };
    std::vector<std::string> digests;
    for (const View& view : layouts) {
        const Writer writer = create_store({{"name", "s" + std::to_string(digests.size())}});
        create_array(writer, array_of("float64", shape, {{"chunks", {1, 2}}}));
        write(writer, kWhole, view);
        const json reference = commit(writer);
        digests.push_back(reference.value("directory_sha256", ""));
        EXPECT_EQ(read(open(reference), kWhole).values<double>(), rows);
        EXPECT_EQ(digests.back(), digests.front());
    }
}

TEST_P(ArrayStoreService, AStrideOfZeroRepeatsAnElement) {
    const std::vector<float> row = {1, 2, 3};
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("float32", {4, 3}));
    write(writer, kWhole, View(PRAENORA_DTYPE_FLOAT32, row.data(), {4, 3}, {0, 4}));
    EXPECT_EQ(read(open(commit(writer)), kWhole).values<float>(),
              (std::vector<float>{1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3}));
}

TEST_P(ArrayStoreService, HowAWriteIsCutAndTheConcurrencyDoNotMatter) {
    // 40 x 30 numbers in chunks of 16 x 7, some of them all zero, which is the fill value.
    std::vector<std::int32_t> values = counting<std::int32_t>(1200);
    std::fill(values.begin() + 480, values.end() - 240, 0);
    const json array = array_of("int32", {40, 30}, {{"chunks", {16, 7}}});
    std::vector<std::string> digests;
    const auto publish = [&](unsigned concurrency, std::uint64_t rows, std::uint64_t columns,
                             bool backwards) {
        Session session;
        ASSERT_TRUE(
            calls_.open_session(session, step_.create(), json{{"concurrency", concurrency}}).ok());
        Writer writer;
        const json store = {{"name", "s" + std::to_string(digests.size())}};
        ASSERT_TRUE(calls_.create_store(session, writer, store).ok());
        create_array(writer, array);
        std::vector<Extents> origins;
        for (std::uint64_t i = 0; i < 40; i += rows) {
            for (std::uint64_t j = 0; j < 30; j += columns) {
                origins.push_back({i, j});
            }
        }
        if (backwards) {
            std::reverse(origins.begin(), origins.end());
        }
        for (const Extents& at : origins) {
            write(writer, {{"array", "a"}, {"origin", at}},
                  View(PRAENORA_DTYPE_INT32, values.data() + at[0] * 30 + at[1],
                       {std::min(rows, 40 - at[0]), std::min(columns, 30 - at[1])}, {120, 4}));
        }
        const json reference = commit(writer);
        digests.push_back(reference.value("directory_sha256", ""));
        EXPECT_EQ(read(open(reference), kWhole).values<std::int32_t>(), values);
    };
    publish(8, 40, 30, false);
    publish(1, 40, 30, false);
    publish(256, 16, 7, false);
    publish(8, 9, 11, true);
    publish(2, 1, 30, false);
    for (const std::string& digest : digests) {
        EXPECT_EQ(digest, digests.front());
    }
}

TEST_P(ArrayStoreService, AnArrayOfManyFilesIsWrittenAndRead) {
    // More files than the providers of this repository take at once, side by side in each row.
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int32", {3, 300}, {{"chunks", {3, 1}}}));
    const std::vector<std::int32_t> values = counting<std::int32_t>(900);
    write(writer, kWhole, View(PRAENORA_DTYPE_INT32, values.data(), {3, 300}));
    EXPECT_EQ(read(open(commit(writer)), kWhole).values<std::int32_t>(), values);
}

TEST_P(ArrayStoreService, ALaterWriteReplacesAnEarlierOne) {
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int64", {6}, {{"chunks", {4}}}));
    const std::vector<std::int64_t> first = counting<std::int64_t>(6), second = {-1, 0, -3};
    write(writer, kWhole, View(PRAENORA_DTYPE_INT64, first.data(), {6}));
    write(writer, {{"array", "a"}, {"origin", {2}}},
          View(PRAENORA_DTYPE_INT64, second.data(), {3}));
    EXPECT_EQ(read(open(commit(writer)), kWhole).values<std::int64_t>(),
              (std::vector<std::int64_t>{1, 2, -1, 0, -3, 6}));
}

TEST_P(ArrayStoreService, TheFillValueReplacesWhatWasWritten) {
    // Also where a chunk then holds nothing else, for which a provider may keep no file.
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int64", {9}, {{"chunks", {3}}, {"fill_value", 7}}));
    const std::vector<std::int64_t> values = counting<std::int64_t>(9);
    const std::int64_t seven = 7;
    write(writer, kWhole, View(PRAENORA_DTYPE_INT64, values.data(), {9}));
    // The first chunk at once, and the last one an element at a time.
    write(writer, kWhole, View(PRAENORA_DTYPE_INT64, &seven, {3}, {0}));
    for (std::uint64_t i = 6; i < 9; ++i) {
        write(writer, {{"array", "a"}, {"origin", {i}}}, View(PRAENORA_DTYPE_INT64, &seven, {1}));
    }
    EXPECT_EQ(read(open(commit(writer)), kWhole).values<std::int64_t>(),
              (std::vector<std::int64_t>{7, 7, 7, 4, 5, 6, 7, 7, 7}));
}

TEST_P(ArrayStoreService, AWriteThatFailsIsAnErrorAndOver) {
    // A file is in the place of the directory of the chunks. As after a write that succeeds, the
    // memory may be freed at once.
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("float64", {64, 1024}, {{"chunks", {1, 1024}}}));
    write_file(staging() / "a" / "c", "no directory");
    auto values = std::make_unique<std::vector<double>>(counting<double>(64 * 1024));
    const View view(PRAENORA_DTYPE_FLOAT64, values->data(), {64, 1024});
    const Call call = calls_.write(writer, kWhole, view.get());
    values.reset();
    expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", "s"}, {"array", "a"}});
    EXPECT_NE(call.detail("engine_error"), "") << call;
    expect_spoiled(writer);
}

TEST_P(ArrayStoreService, TheMemoryOfAWriteIsBorrowedForTheCall) {
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("uint32", {8, 65536}, {{"chunks", {1, 8192}}}));
    for (std::uint32_t row = 0; row < 8; ++row) {
        // Freed, with its shape and strides, as soon as the call returns; a sanitizer sees a later
        // read, and other content shows one without it.
        std::vector<std::uint32_t> values(65536, row + 1);
        write(writer, {{"array", "a"}, {"origin", {row, 0}}},
              View(PRAENORA_DTYPE_UINT32, values.data(), {1, 65536}));
        std::fill(values.begin(), values.end(), 99u);
    }
    const std::vector<std::uint32_t> values =
        read(open(commit(writer)), kWhole).values<std::uint32_t>();
    ASSERT_EQ(values.size(), 8u * 65536u);
    for (std::size_t i = 0; i < values.size(); ++i) {
        ASSERT_EQ(values[i], i / 65536 + 1) << i;
    }
}

// ---------------------------------------------------------------------------------------------
// Regions and fill values.

TEST_P(ArrayStoreService, ARegionHoldsItsElements) {
    const std::vector<std::uint16_t> values = counting<std::uint16_t>(7 * 9);
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("uint16", {7, 9}, {{"chunks", {3, 4}}}));
    write(writer, kWhole, View(PRAENORA_DTYPE_UINT16, values.data(), {7, 9}));
    const Reader reader = open(commit(writer));
    for (std::uint64_t i = 0; i <= 7; ++i) {
        for (std::uint64_t j = 0; j <= 9; ++j) {
            for (const Extents& shape :
                 {Extents{1, 1}, Extents{4, 5}, Extents{7 - i, 9 - j}, Extents{0, 2}}) {
                if (i + shape[0] > 7 || j + shape[1] > 9) {
                    continue;
                }
                std::vector<std::uint16_t> expected;
                for (std::uint64_t k = 0; k < shape[0]; ++k) {
                    for (std::uint64_t l = 0; l < shape[1]; ++l) {
                        expected.push_back(values[(i + k) * 9 + j + l]);
                    }
                }
                const Array array = read(reader, region({i, j}, shape));
                ASSERT_EQ(array.shape(), shape);
                ASSERT_EQ(array.values<std::uint16_t>(), expected) << i << ", " << j;
            }
        }
    }
    EXPECT_EQ(read(reader, {{"array", "a"}, {"origin", {6, 7}}}).values<std::uint16_t>(),
              (std::vector<std::uint16_t>{62, 63}));
    EXPECT_EQ(read(reader, {{"array", "a"}, {"shape", {1, 2}}}).values<std::uint16_t>(),
              (std::vector<std::uint16_t>{1, 2}));

    Array array;
    const auto fails = [&](const json& request, const char* pointer) {
        expect_failure(calls_.read(reader, array, request), PRAENORA_STATUS_INVALID_ARGUMENT,
                       {{"pointer", pointer}, {"store", "analysis/s"}, {"array", "a"}});
    };
    fails(region({0}, {1, 1}), "/origin");
    fails(region({0, 0}, {1}), "/shape");
    fails(region({0, 10}, {1, 0}), "/origin/1");
    fails(region({3, 0}, {5, 1}), "/shape/0");
    expect_failure(calls_.read(reader, array, json{{"array", "b"}}), PRAENORA_STATUS_NOT_FOUND,
                   {{"store", "analysis/s"}, {"array", "b"}});
}

TEST_P(ArrayStoreService, WhatWasNotWrittenReadsAsTheFillValue) {
    const Writer writer = create_store({{"name", "s"}});
    const auto create = [&](const char* name, const char* dtype, const json& more) {
        json array = {{"name", name}, {"dtype", dtype}, {"shape", {5}}, {"chunks", {2}}};
        array.update(more);
        create_array(writer, array);
    };
    create("default-float", "float32", json::object());
    create("default-complex", "complex64", json::object());
    create("default-int", "int8", json::object());
    create("default-bool", "bool", json::object());
    create("number", "float64", {{"fill_value", -1.5}});
    create("infinity", "float32", {{"fill_value", "-Infinity"}});
    create("largest", "uint64", {{"fill_value", UINT64_MAX}});
    create("complex", "complex128", {{"fill_value", {"NaN", 2}}});
    create("true", "bool", {{"fill_value", true}});
    // Rounded to float32 first, these would become infinity and 0.
    create("half-largest", "float16", {{"fill_value", 65519.99999999999}});
    create("half-smallest", "float16", {{"fill_value", 2.980232238769532e-08}});
    // One element of the middle chunk.
    const double seven = 7;
    write(writer, {{"array", "number"}, {"origin", {3}}},
          View(PRAENORA_DTYPE_FLOAT64, &seven, {1}));
    const Reader reader = open(commit(writer));
    const auto values = [&](const char* name) { return read(reader, {{"array", name}}); };
    for (const float value : values("default-float").values<float>()) {
        EXPECT_TRUE(std::isnan(value));
    }
    for (const auto value : values("default-complex").values<std::complex<float>>()) {
        EXPECT_TRUE(std::isnan(value.real()) && std::isnan(value.imag()));
    }
    EXPECT_EQ(values("default-int").values<std::int8_t>(), std::vector<std::int8_t>(5, 0));
    EXPECT_EQ(values("default-bool").bytes(), std::string(5, '\0'));
    EXPECT_EQ(values("number").values<double>(), (std::vector<double>{-1.5, -1.5, -1.5, 7, -1.5}));
    EXPECT_EQ(values("infinity").values<float>(),
              std::vector<float>(5, -std::numeric_limits<float>::infinity()));
    EXPECT_EQ(values("largest").values<std::uint64_t>(),
              std::vector<std::uint64_t>(5, UINT64_MAX));
    for (const auto value : values("complex").values<std::complex<double>>()) {
        EXPECT_TRUE(std::isnan(value.real()) && value.imag() == 2);
    }
    EXPECT_EQ(values("true").bytes(), std::string(5, '\1'));
    EXPECT_EQ(values("half-largest").values<std::uint16_t>(),
              std::vector<std::uint16_t>(5, 0x7BFF));
    EXPECT_EQ(values("half-smallest").values<std::uint16_t>(), std::vector<std::uint16_t>(5, 1));
}

TEST_P(ArrayStoreService, ANumberThatOnlyEqualsTheFillValueIsKept) {
    // -0 equals 0, and one number that is none is as good as another, but their bits differ.
    std::uint64_t odd = 0x7FF8000000000123;
    double nan = 0;
    std::memcpy(&nan, &odd, sizeof nan);
    const double zero = -0.0;
    const float single_zero = -0.0F;
    const std::uint16_t half_zero = 0x8000;
    const std::complex<float> complex_zero(0.0F, -0.0F);
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("float64", {4}, {{"fill_value", 0}}));
    const auto write_zero = [&](const char* dtype, std::uint32_t code, const void* data,
                                const json& fill) {
        create_array(writer,
                     {{"name", dtype}, {"dtype", dtype}, {"shape", {1}}, {"fill_value", fill}});
        write(writer, {{"array", dtype}}, View(code, data, {1}));
    };
    write_zero("float16", PRAENORA_DTYPE_FLOAT16, &half_zero, 0);
    write_zero("float32", PRAENORA_DTYPE_FLOAT32, &single_zero, 0);
    write_zero("complex64", PRAENORA_DTYPE_COMPLEX64, &complex_zero, {0, 0});
    create_array(writer, {{"name", "b"}, {"dtype", "float64"}, {"shape", {4}}});
    write(writer, kWhole, View(PRAENORA_DTYPE_FLOAT64, &zero, {4}, {0}));
    write(writer, {{"array", "b"}}, View(PRAENORA_DTYPE_FLOAT64, &nan, {4}, {0}));
    const Reader reader = open(commit(writer));
    for (const double value : read(reader, kWhole).values<double>()) {
        EXPECT_TRUE(value == 0 && std::signbit(value));
    }
    EXPECT_EQ(read(reader, {{"array", "b"}}).values<std::uint64_t>(),
              std::vector<std::uint64_t>(4, odd));
    EXPECT_EQ(read(reader, {{"array", "float16"}}).values<std::uint16_t>().at(0), half_zero);
    EXPECT_TRUE(std::signbit(read(reader, {{"array", "float32"}}).values<float>().at(0)));
    const auto complex = read(reader, {{"array", "complex64"}}).values<std::complex<float>>();
    EXPECT_TRUE(std::signbit(complex.at(0).imag()));
}

// ---------------------------------------------------------------------------------------------
// What a provider may leave out.

TEST_P(ArrayStoreService, ACompressionIsOfferedOrRefused) {
    const std::vector<double> values(4096, 1.25);
    int number = 0;
    for (const json& compression :
         {json{{"name", "none"}}, json{{"name", "gzip"}}, json{{"name", "gzip"}, {"level", 9}},
          json{{"name", "zstd"}}, json{{"name", "zstd"}, {"level", 22}}}) {
        const Writer writer = create_store({{"name", "s" + std::to_string(number++)}});
        const json array = array_of("float64", {4096}, {{"compression", compression}});
        if (!offers("compressions", compression.at("name"))) {
            expect_failure(calls_.create_array(writer, array), PRAENORA_STATUS_UNSUPPORTED,
                           {{"reason", "compression"}});
            expect_spoiled(writer);
            continue;
        }
        create_array(writer, array);
        write(writer, kWhole, View(PRAENORA_DTYPE_FLOAT64, values.data(), {4096}));
        const json reference = commit(writer);
        EXPECT_EQ(read(open(reference), kWhole).values<double>(), values);
        // The one chunk is a file, much smaller where it is compressed.
        const fs::path chunk =
            step_.work_root() / fs::u8path(reference.at("href").get<std::string>()) / "a/c/0";
        if (compression.at("name") == "none") {
            EXPECT_EQ(fs::file_size(chunk), 32768u);
        } else {
            EXPECT_LT(fs::file_size(chunk), 1000u);
        }
    }
}

TEST_P(ArrayStoreService, ShardsAreOfferedOrRefused) {
    const Writer writer = create_store({{"name", "s"}});
    const json array =
        array_of("int32", {10, 12}, {{"chunks", {2, 3}}, {"shards", {4, 12}}});
    if (!description_.value("sharding", false)) {
        expect_failure(calls_.create_array(writer, array), PRAENORA_STATUS_UNSUPPORTED,
                       {{"reason", "shards"}});
        expect_spoiled(writer);
        return;
    }
    create_array(writer, array);
    const std::vector<std::int32_t> values = counting<std::int32_t>(120);
    // In two calls that cut a shard, and one chunk that stays empty.
    write(writer, kWhole, View(PRAENORA_DTYPE_INT32, values.data(), {5, 12}));
    write(writer, {{"array", "a"}, {"origin", {5, 0}}},
          View(PRAENORA_DTYPE_INT32, values.data() + 60, {5, 9}, {48, 4}));
    const json reference = commit(writer);
    const fs::path store =
        step_.work_root() / fs::u8path(reference.at("href").get<std::string>());
    EXPECT_EQ(files_below(store / "a"),
              (std::vector<std::string>{"c/0/0", "c/1/0", "c/2/0", "zarr.json"}));
    const std::vector<std::int32_t> stored = read(open(reference), kWhole).values<std::int32_t>();
    ASSERT_EQ(stored.size(), values.size());
    for (std::size_t i = 0; i < stored.size(); ++i) {
        EXPECT_EQ(stored[i], i >= 60 && i % 12 >= 9 ? 0 : values[i]) << i;
    }
    // The limits of a shard: its elements, and the chunks in it.
    const auto refused = [&](const char* name, const json& too_large, const json& details) {
        const Writer other = create_store({{"name", name}});
        expect_failure(calls_.create_array(other, too_large), PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                       details);
        expect_spoiled(other);
    };
    const std::uint64_t bytes = PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE;
    refused("bytes",
            array_of("float64", {1}, {{"chunks", {1024}}, {"shards", {bytes / 8 + 1024}}}),
            {{"limit", "chunk"}, {"size", bytes + 8192}, {"maximum", bytes}});
    const std::uint64_t chunks = PRAENORA_ARRAY_STORE_MAX_CHUNKS;
    refused("chunks", array_of("int8", {1}, {{"chunks", {1}}, {"shards", {chunks + 1}}}),
            {{"limit", "chunks"}, {"size", chunks + 1}, {"maximum", chunks}});
}

// ---------------------------------------------------------------------------------------------
// References, info and digests.

TEST_P(ArrayStoreService, TheInfoIsWhatTheStoreWasGiven) {
    const Writer writer =
        create_store({{"name", "s.zarr"}, {"attributes", {{"title", "d\xC3\xA9j\xC3\xA0"}}}});
    create_array(writer, {{"name", "mean"},
                          {"dtype", "float64"},
                          {"shape", {4096}},
                          {"dimensions", {"cell"}},
                          {"attributes", {{"units", "mM"}, {"nested", {{"list", {1, 2.5}}}}}}});
    create_array(writer, {{"name", "covariance"},
                          {"dtype", "float32"},
                          {"shape", {6, 6, 2}},
                          {"chunks", {3, 6, 2}},
                          {"dimensions", {"x", "x", nullptr}}});
    create_array(writer, {{"name", "scalar"}, {"dtype", "bool"}, {"shape", json::array()}});
    const json reference = commit(writer);
    EXPECT_EQ(info(commit(create_store(
                  {{"name", "plain"}, {"digest", false}, {"attributes", {{"n", 1}}}}))),
              (json{{"arrays", json::object()}, {"attributes", {{"n", 1}}}}));
    EXPECT_EQ(reference.value("href", ""), "analysis/s.zarr");
    EXPECT_TRUE(fs::is_directory(step_.work() / "s.zarr"));

    Reader reader;
    const Call call = calls_.open_store(session_, reader, reference);
    ASSERT_TRUE(call.ok()) << call;
    EXPECT_EQ(call.out,
              (json{{"attributes", {{"title", "d\xC3\xA9j\xC3\xA0"}}},
                    {"arrays",
                     {{"mean",
                       {{"attributes", {{"units", "mM"}, {"nested", {{"list", {1, 2.5}}}}}},
                        {"chunks", {4096}},
                        {"dimensions", {"cell"}},
                        {"dtype", "float64"},
                        {"shape", {4096}},
                        {"shards", nullptr}}},
                      {"covariance",
                       {{"attributes", json::object()},
                        {"chunks", {3, 6, 2}},
                        {"dimensions", {"x", "x", nullptr}},
                        {"dtype", "float32"},
                        {"shape", {6, 6, 2}},
                        {"shards", nullptr}}},
                      {"scalar",
                       {{"attributes", json::object()},
                        {"chunks", json::array()},
                        {"dimensions", nullptr},
                        {"dtype", "bool"},
                        {"shape", json::array()},
                        {"shards", nullptr}}}}}})
                  .dump());
}

TEST_P(ArrayStoreService, TheDigestIsThatOfTheStoresFiles) {
    const std::vector<std::int32_t> values = counting<std::int32_t>(100);
    const auto publish = [&](const json& store) {
        const Writer writer = create_store(store);
        create_array(writer, array_of("int32", {100}, {{"chunks", {9}}}));
        write(writer, kWhole, View(PRAENORA_DTYPE_INT32, values.data(), {100}));
        return commit(writer);
    };
    const json with = publish({{"name", "with"}}), without = publish({{"name", "without"},
                                                                      {"digest", false}});
    EXPECT_EQ(without, (json{{"href", "analysis/without"}}));
    const std::string digest = with.value("directory_sha256", "");
    EXPECT_EQ(with, (json{{"href", "analysis/with"}, {"directory_sha256", digest}}));
    const fs::path store = step_.work() / "with";
    EXPECT_EQ(digest, expected_digest(store));
    EXPECT_EQ(digest, expected_digest(step_.work() / "without"));

    // A file that was changed, lost or added since shows; dropping the digest drops the check.
    const auto differs = [&](const char* what) {
        Reader reader;
        const Call call = calls_.open_store(session_, reader, with);
        expect_failure(call, PRAENORA_STATUS_DATA_INVALID,
                       {{"reason", "digest"},
                        {"store", "analysis/with"},
                        {"expected_sha256", digest},
                        {"actual_sha256", expected_digest(store)}});
        EXPECT_EQ(reader, nullptr) << what;
        EXPECT_NE(open({{"href", "analysis/with"}}), nullptr) << what;
    };
    EXPECT_NE(open(with), nullptr);
    const std::string chunk = read_file(store / "a/c/3");
    ASSERT_FALSE(chunk.empty());
    std::string changed = chunk;
    changed.back() = static_cast<char>(changed.back() ^ 1);
    write_file(store / "a/c/3", changed);
    differs("changed");
    fs::remove(store / "a/c/3");
    differs("lost");
    write_file(store / "a/c/3", chunk);
    EXPECT_NE(open(with), nullptr);
    write_file(store / ".DS_Store", "");
    differs("added");
    fs::remove(store / ".DS_Store");
    EXPECT_NE(open(with), nullptr);
}

TEST_P(ArrayStoreService, ALinkInsideAStoreIsRefusedWithItsDigestOnly) {
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int32", {2}));
    const json reference = commit(writer);
    std::error_code ec;
    fs::create_symlink("zarr.json", step_.work() / "s" / "link", ec);
    if (ec) {
        GTEST_SKIP() << "no symbolic link can be created here: " << ec.message();
    }
    Reader reader;
    expect_failure(calls_.open_store(session_, reader, reference), PRAENORA_STATUS_DATA_INVALID,
                   {{"reason", "link"}, {"store", "analysis/s"}});
    EXPECT_NE(open({{"href", "analysis/s"}}), nullptr);
    // A link that leads to a store is followed.
    fs::create_directory_symlink(step_.work() / "s", step_.work() / "alias");
    fs::remove(step_.work() / "s" / "link");
    json alias = reference;
    alias["href"] = "analysis/alias";
    EXPECT_NE(open(alias), nullptr);
}

TEST_P(ArrayStoreService, APathOfTheParametersIsRelativeToTheBase) {
    const std::vector<float> values = {0.5F, 1.5F, 2.5F, 3.5F};
    write_file(step_.base() / "data/in.zarr/zarr.json", kGroup);
    write_file(step_.base() / "data/in.zarr/a/zarr.json",
               foreign_array("float32", {4}, {4}, 0).dump());
    write_file(step_.base() / "data/in.zarr/a/c/0", stored_bytes(values));
    const std::string digest = expected_digest(step_.base() / "data/in.zarr");
    for (const json& path :
         {json{{"path", "data/in.zarr"}},
          json{{"path", (step_.base() / "data/in.zarr").u8string()}},
          json{{"path", "../base/data/in.zarr"}, {"directory_sha256", digest}}}) {
        Reader reader;
        const Call call = calls_.open_path(session_, reader, path);
        ASSERT_TRUE(call.ok()) << call;
        EXPECT_EQ(read(reader, kWhole).values<float>(), values);
    }
    Reader reader;
    expect_failure(calls_.open_path(session_, reader,
                                    json{{"path", "data/in.zarr"},
                                         {"directory_sha256", std::string(64, '0')}}),
                   PRAENORA_STATUS_DATA_INVALID,
                   {{"reason", "digest"}, {"store", "data/in.zarr"}, {"actual_sha256", digest}});
    // Each function takes its own document, and a message cannot name a path outside.
    expect_failure(calls_.open_path(session_, reader, json{{"href", "data/in.zarr"}}),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/href"}});
    expect_failure(calls_.open_store(session_, reader, json{{"path", "data/in.zarr"}}),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/path"}});
    for (const char* href : {"../base/data/in.zarr", "/data", "analysis/.s.staging-0", ""}) {
        expect_failure(calls_.open_store(session_, reader, json{{"href", href}}),
                       PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/href"}});
    }
}

// ---------------------------------------------------------------------------------------------
// The stores of other software.

TEST_P(ArrayStoreService, ArraysOfOtherSoftwareAreRead) {
    const std::vector<std::int16_t> values = {1, -2, 300, 4, 5, 6};
    const char* const kForeignName = "Ann\xC3\xA9" "e 1 (mean)"; // which no module could give
    const fs::path store = step_.work() / "s";
    const auto write_array = [&](const char* name, bool little, const json& keys,
                                 const std::vector<const char*>& chunks) {
        json document = foreign_array(
            "int16", {2, 3}, {1, 2}, 9,
            {{"chunk_key_encoding", keys},
             {"codecs",
              json::array({{{"name", "bytes"},
                            {"configuration", {{"endian", little ? "little" : "big"}}}}})}});
        write_file(store / fs::u8path(name) / "zarr.json", document.dump());
        const std::vector<std::vector<std::int16_t>> parts = {{1, -2}, {300, 0}, {4, 5}, {6, 0}};
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            write_file(store / fs::u8path(name) / chunks[i], stored_bytes(parts[i], little));
        }
    };
    write_file(store / "zarr.json",
               R"({"zarr_format":3,"node_type":"group","attributes":{"n":1},)"
               R"("consolidated_metadata":{"must_understand":false,"kind":"inline"}})");
    write_array("default", true, {{"name", "default"}}, {"c/0/0", "c/0/1", "c/1/0", "c/1/1"});
    write_array("dots", true, {{"name", "default"}, {"configuration", {{"separator", "."}}}},
                {"c.0.0", "c.0.1", "c.1.0", "c.1.1"});
    write_array("v2", false, {{"name", "v2"}}, {"0.0", "0.1", "1.0", "1.1"});
    write_array("v2-slashes", false, {{"name", "v2"}, {"configuration", {{"separator", "/"}}}},
                {"0/0", "0/1", "1/0", "1/1"});
    write_array("gap", false, "default", {"c/0/0", "c/0/1", "c/1/0"});
    write_array(kForeignName, true, "default", {"c/0/0", "c/0/1", "c/1/0", "c/1/1"});
    write_file(store / "nested/zarr.json", kGroup);
    write_file(store / "notes/readme.txt", "none");

    Reader reader;
    const Call call = calls_.open_store(session_, reader, json{{"href", "analysis/s"}});
    ASSERT_TRUE(call.ok()) << call;
    const json info = call.document();
    EXPECT_EQ(info.at("attributes"), (json{{"n", 1}}));
    std::vector<std::string> names;
    for (const auto& item : info.at("arrays").items()) {
        names.push_back(item.key());
    }
    EXPECT_EQ(names, (std::vector<std::string>{kForeignName, "default", "dots", "gap", "v2",
                                               "v2-slashes"}));
    for (const char* name : {kForeignName, "default", "dots", "v2", "v2-slashes"}) {
        EXPECT_EQ(read(reader, {{"array", name}}).values<std::int16_t>(), values) << name;
    }
    EXPECT_EQ(read(reader, {{"array", "gap"}}).values<std::int16_t>(),
              (std::vector<std::int16_t>{1, -2, 300, 4, 5, 9}));
}

TEST_P(ArrayStoreService, ComplexNumbersOfOtherSoftwareInBothByteOrders) {
    // It is the two numbers of an element whose bytes are turned around, not the element.
    const std::vector<double> parts = {1.5, -2.5, 3.5, 4.5};
    const std::vector<std::complex<double>> values = {{1.5, -2.5}, {3.5, 4.5}};
    write_file(step_.work() / "s/zarr.json", kGroup);
    for (const bool little : {true, false}) {
        const fs::path array = step_.work() / "s" / (little ? "little" : "big");
        const json codec = {{"name", "bytes"},
                            {"configuration", {{"endian", little ? "little" : "big"}}}};
        write_file(array / "zarr.json", foreign_array("complex128", {2}, {2}, {0, 0},
                                                      {{"codecs", json::array({codec})}})
                                            .dump());
        write_file(array / "c/0", stored_bytes(parts, little));
    }
    const Reader reader = open({{"href", "analysis/s"}});
    for (const char* name : {"little", "big"}) {
        EXPECT_EQ(read(reader, {{"array", name}}).values<std::complex<double>>(), values) << name;
    }
}

TEST_P(ArrayStoreService, ArraysWithoutAxesOfOtherSoftware) {
    write_file(step_.work() / "s/zarr.json", kGroup);
    for (const auto& [name, chunk] :
         {std::make_pair("default", "c"), std::make_pair("v2", "0")}) {
        const fs::path array = step_.work() / "s" / name;
        const json keys = {{"chunk_key_encoding", {{"name", name}}}};
        write_file(array / "zarr.json",
                   foreign_array("float64", Extents{}, Extents{}, 0, keys).dump());
        write_file(array / chunk, stored_bytes(std::vector<double>{2.5}));
    }
    const Reader reader = open({{"href", "analysis/s"}});
    for (const char* name : {"default", "v2"}) {
        EXPECT_EQ(read(reader, {{"array", name}}).values<double>(), std::vector<double>{2.5})
            << name;
    }
}

TEST_P(ArrayStoreService, AnArrayWithoutElementsWhoseStridesNoViewCanHoldIsNotRead) {
    // No module can make one, since create_array() counts an extent of 0 as 1.
    constexpr std::uint64_t kHuge = std::uint64_t{1} << 60;
    write_file(step_.work() / "s/zarr.json", kGroup);
    const auto add = [&](const char* name, const Extents& shape) {
        write_file(step_.work() / "s" / name / "zarr.json",
                   foreign_array("float64", shape, Extents(shape.size(), 1), 0).dump());
    };
    add("largest", {0, kHuge / 2, 1});
    add("larger", {0, kHuge, 1});
    add("largest-of-all", {0, kHuge, kHuge, kHuge / 2});
    const Reader reader = open({{"href", "analysis/s"}});
    const Array largest = read(reader, {{"array", "largest"}});
    EXPECT_EQ(largest.shape(), (Extents{0, kHuge / 2, 1}));
    EXPECT_EQ(largest.strides(), (std::vector<std::int64_t>{std::int64_t{1} << 62, 8, 8}));
    for (const char* name : {"larger", "largest-of-all"}) {
        Array array;
        const Call call = calls_.read(reader, array, json{{"array", name}});
        expect_failure(call, PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                       {{"limit", "buffer"}, {"maximum", INT64_MAX}});
        EXPECT_FALSE(call.details().contains("size")) << call;
        EXPECT_EQ(array.buffer, nullptr);
    }
    // A region of it that a view can hold.
    EXPECT_EQ(read(reader, {{"array", "larger"}, {"shape", {0, 5, 1}}}).shape(),
              (Extents{0, 5, 1}));
}

TEST_P(ArrayStoreService, WhatCannotBeReadDoesNotKeepTheRestFromIt) {
    const fs::path store = step_.work() / "s";
    write_file(store / "zarr.json", kGroup);
    write_file(store / "a/zarr.json", foreign_array("int32", {1}, {1}, 5).dump());
    const struct {
        const char* name;
        std::string metadata;
        praenora_status status;
        json details;
    } cases[] = {
        {"strings", foreign_array("string", {1}, {1}, "").dump(), PRAENORA_STATUS_UNSUPPORTED,
         {{"reason", "dtype"}}},
        {"odd-codec",
         foreign_array("int8", {1}, {1}, 0, {{"codecs", {"bytes", "example.codec"}}}).dump(),
         PRAENORA_STATUS_UNSUPPORTED, {{"reason", "codec"}}},
        {"no-shape", R"({"zarr_format":3,"node_type":"array"})", PRAENORA_STATUS_DATA_INVALID,
         {{"reason", "metadata"}}},
        {"no-json", "{", PRAENORA_STATUS_DATA_INVALID, {{"reason", "metadata"}}},
        {"huge-chunk",
         foreign_array("float64", {std::uint64_t{1} << 40}, {std::uint64_t{1} << 40}, 0).dump(),
         PRAENORA_STATUS_RESOURCE_EXHAUSTED,
         {{"limit", "chunk"}, {"maximum", PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE}}},
    };
    for (const auto& c : cases) {
        write_file(store / c.name / "zarr.json", c.metadata);
    }
    Reader reader;
    const Call call = calls_.open_store(session_, reader, json{{"href", "analysis/s"}});
    ASSERT_TRUE(call.ok()) << call;
    const json arrays = call.document().at("arrays");
    ASSERT_EQ(arrays.size(), std::size(cases) + 1);
    EXPECT_EQ(read(reader, kWhole).values<std::int32_t>(), std::vector<std::int32_t>{5});
    for (const auto& c : cases) {
        Array array;
        const Call failed = calls_.read(reader, array, json{{"array", c.name}});
        json details = c.details;
        details["store"] = "analysis/s";
        details["array"] = c.name;
        expect_failure(failed, c.status, details);
        EXPECT_EQ(arrays.at(c.name), (json{{"unreadable", failed.failure().at("message")}}));
    }
}

TEST_P(ArrayStoreService, AStoreThatCannotBeOpened) {
    const auto fails = [&](const char* name, praenora_status status, const json& details) {
        Reader reader;
        const Call call =
            calls_.open_store(session_, reader, json{{"href", std::string("analysis/") + name}});
        expect_failure(call, status, details);
        EXPECT_EQ(call.detail("store"), std::string("analysis/") + name);
        EXPECT_EQ(reader, nullptr);
    };
    fails("absent", PRAENORA_STATUS_NOT_FOUND, json::object());
    write_file(step_.work() / "file", "text");
    fails("file", PRAENORA_STATUS_DATA_INVALID, {{"reason", "metadata"}});
    fs::create_directory(step_.work() / "empty");
    fails("empty", PRAENORA_STATUS_DATA_INVALID, {{"reason", "metadata"}});
    write_file(step_.work() / "array/zarr.json", foreign_array("int8", {1}, {1}, 0).dump());
    fails("array", PRAENORA_STATUS_DATA_INVALID, {{"reason", "metadata"}});
    write_file(step_.work() / "v2/.zgroup", R"({"zarr_format":2})");
    fails("v2", PRAENORA_STATUS_UNSUPPORTED, {{"reason", "zarr-format"}});
    write_file(step_.work() / "large/zarr.json",
               kGroup + std::string(PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE, ' '));
    fails("large", PRAENORA_STATUS_RESOURCE_EXHAUSTED,
          {{"limit", "metadata"}, {"maximum", PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE}});
}

TEST_P(ArrayStoreService, ADamagedChunkIsAnErrorWithTheEnginesText) {
    const fs::path store = step_.work() / "s";
    write_file(store / "zarr.json", kGroup);
    write_file(store / "a/zarr.json", foreign_array("float64", {4}, {2}, 0).dump());
    write_file(store / "a/c/0", stored_bytes(std::vector<double>{1, 2}));
    const Reader reader = open({{"href", "analysis/s"}});
    Array array;
    for (const std::string& damaged :
         {std::string("short"), std::string(17, '\1'), std::string()}) {
        write_file(store / "a/c/1", damaged);
        const Call call = calls_.read(reader, array, kWhole);
        expect_failure(call, PRAENORA_STATUS_DATA_INVALID,
                       {{"store", "analysis/s"}, {"array", "a"}});
        EXPECT_NE(call.detail("engine_error"), "") << call;
        EXPECT_EQ(array.buffer, nullptr);
        EXPECT_EQ(array.view.data, nullptr);
    }
    // The errors of a store that the module opened by its absolute path name it by that path.
    const std::string path = store.generic_u8string();
    Reader by_path;
    ASSERT_TRUE(calls_.open_path(session_, by_path, json{{"path", path}}).ok());
    const Call call = calls_.read(by_path, array, kWhole);
    EXPECT_EQ(call.status, PRAENORA_STATUS_DATA_INVALID) << call;
    EXPECT_EQ(call.detail("store"), path) << call;
    EXPECT_NE(call.detail("engine_error").find(path), std::string::npos) << call;
    EXPECT_EQ(call.detail("engine_error").find(".."), std::string::npos) << call;
    // The chunk beside it can be read, and so can the damaged one when it was mended.
    EXPECT_EQ(read(reader, region({0}, {2})).values<double>(), (std::vector<double>{1, 2}));
    write_file(store / "a/c/1", stored_bytes(std::vector<double>{3, 4}));
    EXPECT_EQ(read(reader, kWhole).values<double>(), (std::vector<double>{1, 2, 3, 4}));
}

TEST_P(ArrayStoreService, AChunkThatMayNotBeReadIsAnInputOutputError) {
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int32", {1}));
    const std::int32_t one = 1;
    write(writer, kWhole, View(PRAENORA_DTYPE_INT32, &one, {1}));
    const Reader reader = open(commit(writer));
    const fs::path chunk = step_.work() / "s/a/c/0";
    const RestorePermissions restore(chunk, fs::perms::owner_all);
    std::error_code ec;
    fs::permissions(chunk, fs::perms::none, ec);
    if (std::ifstream(chunk).good()) {
        GTEST_SKIP() << "the permissions of a file do not keep this process from reading it";
    }
    Array array;
    const Call call = calls_.read(reader, array, kWhole);
    expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", "analysis/s"}, {"array", "a"}});
    EXPECT_NE(call.detail("engine_error"), "") << call;
}

// ---------------------------------------------------------------------------------------------
// Buffers.

TEST_P(ArrayStoreService, ABufferIsTheModulesOwn) {
    const std::vector<double> values = counting<double>(1000);
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("float64", {1000}));
    write(writer, kWhole, View(PRAENORA_DTYPE_FLOAT64, values.data(), {1000}));
    Reader reader = open(commit(writer));
    Array first = read(reader, kWhole);
    ASSERT_NE(first.buffer, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(first.view.data) % 64, 0u);
    static_cast<double*>(first.view.data)[0] = -1; // nothing else sees it
    Array second = read(reader, kWhole);
    EXPECT_NE(second.view.data, first.view.data);
    EXPECT_EQ(second.values<double>(), values);
    // Both outlive the reader and the session, and are released on any thread.
    reader.reset();
    session_.reset();
    EXPECT_EQ(first.values<double>().at(0), -1);
    std::thread([&] {
        EXPECT_EQ(second.values<double>(), values);
        second.buffer.reset();
        first.buffer.reset();
    }).join();
}

// ---------------------------------------------------------------------------------------------
// A writer's states, and publishing.

TEST_P(ArrayStoreService, NothingIsThereBeforeCommitNorAfterAWriterWasClosed) {
    Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int8", {3}));
    EXPECT_FALSE(fs::exists(step_.work() / "s"));
    Reader reader;
    expect_failure(calls_.open_store(session_, reader, json{{"href", "analysis/s"}}),
                   PRAENORA_STATUS_NOT_FOUND);
    writer.reset();
    EXPECT_EQ(step_.listing(), std::vector<std::string>{});
    // The name is free, also while another writer uses it: the first commit takes it.
    const Writer first = create_store({{"name", "s"}}), second = create_store({{"name", "s"}});
    create_array(first, array_of("int8", {3}));
    commit(first);
    EXPECT_NE(open({{"href", "analysis/s"}}), nullptr);
    // The reference is written before the store gets its name, so a commit that fails there has
    // written one, which the module must not use.
    Call late = calls_.commit(second);
    EXPECT_EQ(late.document().value("href", ""), "analysis/s");
    late.out.clear();
    expect_failure(late, PRAENORA_STATUS_INVALID_STATE, {{"reason", "exists"}, {"store", "s"}});
}

TEST_P(ArrayStoreService, AStoreWithoutArraysIsPublished) {
    EXPECT_EQ(info(commit(create_store({{"name", "s"}}))),
              (json{{"arrays", json::object()}, {"attributes", json::object()}}));
}

TEST_P(ArrayStoreService, ANameThatIsTakenIsRefused) {
    fs::create_directory(step_.work() / "taken");
    write_file(step_.work() / "file", "");
    Writer writer;
    for (const char* name : {"taken", "file"}) {
        expect_failure(calls_.create_store(session_, writer, json{{"name", name}}),
                       PRAENORA_STATUS_INVALID_STATE, {{"reason", "exists"}, {"store", name}});
        EXPECT_EQ(writer, nullptr);
    }
    // One that is taken only when the store is published leaves the reference unused.
    writer = create_store({{"name", "s"}});
    fs::create_directory(step_.work() / "s");
    const Call call = calls_.commit(writer);
    EXPECT_EQ(call.status, PRAENORA_STATUS_INVALID_STATE);
    EXPECT_EQ(call.detail("reason"), "exists");
    EXPECT_EQ(calls_.commit(writer).detail("reason"), "spoiled");
    writer.reset();
    EXPECT_EQ(step_.listing(), (std::vector<std::string>{"file", "s", "taken"}));
    EXPECT_TRUE(fs::is_empty(step_.work() / "s"));
}

TEST_P(ArrayStoreService, AFailedCallSpoilsItsWriter) {
    const std::int32_t one = 1;
    const View view(PRAENORA_DTYPE_INT32, &one, {1});
    const View other(PRAENORA_DTYPE_FLOAT32, &one, {1});
    const std::uint64_t chunks = PRAENORA_ARRAY_STORE_MAX_CHUNKS + 1;
    const View many(PRAENORA_DTYPE_INT32, &one, {chunks}, {0});
    const std::function<Call(const Writer&)> spoiling[] = {
        [&](const Writer& writer) { return calls_.create_array(writer, "{"); },
        [&](const Writer& writer) {
            return calls_.create_array(writer, array_of("int32", {4})); // "a" is there
        },
        [&](const Writer& writer) {
            return calls_.create_array(writer, json{{"name", "b"},
                                                    {"dtype", "int8"},
                                                    {"shape", {1u << 28}},
                                                    {"chunks", {1u << 28}}});
        },
        [&](const Writer& writer) { return calls_.write(writer, "{", view.get()); },
        [&](const Writer& writer) {
            return calls_.write(writer, json{{"array", "b"}}, view.get());
        },
        [&](const Writer& writer) {
            return calls_.write(writer, json{{"array", "a"}, {"origin", {1}}}, view.get());
        },
        [&](const Writer& writer) { // too many chunks
            return calls_.write(writer, json{{"array", "many"}}, many.get());
        },
        [&](const Writer& writer) { return calls_.write(writer, kWhole, other.get()); },
        [&](const Writer& writer) { return calls_.write(writer, kWhole, nullptr); },
        [&](const Writer& writer) {
            Sink refusing(PRAENORA_STATUS_IO_ERROR);
            return calls_.commit(writer, refusing);
        },
    };
    int number = 0;
    for (const auto& spoil : spoiling) {
        const std::string name = "s" + std::to_string(number++);
        Writer writer = create_store({{"name", name}});
        create_array(writer, array_of("int32", {1}));
        create_array(writer,
                     {{"name", "many"}, {"dtype", "int32"}, {"shape", {chunks}}, {"chunks", {1}}});
        const Call failed = spoil(writer);
        EXPECT_FALSE(failed.ok()) << name;
        // The state is looked at before the documents.
        const json spoiled = {{"reason", "spoiled"}, {"store", name}};
        expect_failure(calls_.create_array(writer, "not JSON"), PRAENORA_STATUS_INVALID_STATE,
                       spoiled);
        expect_failure(calls_.write(writer, "not JSON", view.get()), PRAENORA_STATUS_INVALID_STATE,
                       spoiled);
        expect_failure(calls_.commit(writer), PRAENORA_STATUS_INVALID_STATE, spoiled);
        writer.reset();
        EXPECT_EQ(step_.listing(), std::vector<std::string>{});
    }
}

TEST_P(ArrayStoreService, AStoreThatDisappearsWhileItIsWrittenIsAnInputOutputError) {
    // Someone cleared the work directory, for example. No text names where the store was.
    const std::function<Call(const Writer&)> late[] = {
        [&](const Writer& writer) { return calls_.create_array(writer, array_of("int8", {1})); },
        [&](const Writer& writer) { return calls_.commit(writer); },
    };
    for (const auto& call : late) {
        const Writer writer = create_store({{"name", "s"}});
        fs::remove_all(staging());
        expect_failure(call(writer), PRAENORA_STATUS_IO_ERROR, {{"store", "s"}});
        expect_spoiled(writer);
    }
    EXPECT_EQ(step_.listing(), std::vector<std::string>{});
}

TEST_P(ArrayStoreService, ACallThatDidNotBeginLeavesItsWriterOpen) {
    const praenora_array_store_v0& table = *calls_.table();
    const std::int32_t one = 1;
    const View view(PRAENORA_DTYPE_INT32, &one, {1});
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int32", {1}));
    const praenora_bytes request = array_store::bytes_of(R"({"array":"a"})");
    Host cancelled;
    cancelled.cancel_after(0);
    const Client late = calls_.with(cancelled);
    expect_failure(late.create_array(writer, "{"), PRAENORA_STATUS_CANCELLED);
    expect_failure(late.write(writer, kWhole, nullptr), PRAENORA_STATUS_CANCELLED);
    expect_failure(late.commit(writer), PRAENORA_STATUS_CANCELLED);
    EXPECT_EQ(table.create_array(writer.get(), nullptr, request, nullptr),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(table.write(writer.get(), nullptr, request, view.get(), nullptr),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    Sink error;
    EXPECT_EQ(table.commit(writer.get(), nullptr, nullptr, error.get()),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    write(writer, kWhole, view);
    EXPECT_EQ(read(open(commit(writer)), kWhole).values<std::int32_t>(),
              std::vector<std::int32_t>{1});
}

TEST_P(ArrayStoreService, ACommittedWriterStaysCommitted) {
    const std::int32_t one = 1;
    const View view(PRAENORA_DTYPE_INT32, &one, {1});
    Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int32", {1}));
    const json reference = commit(writer);
    const json committed = {{"reason", "committed"}, {"service", kService}, {"store", "s"}};
    for (int round = 0; round < 2; ++round) {
        EXPECT_EQ(calls_.commit(writer).details(), committed) << "and nothing else";
        expect_failure(calls_.write(writer, kWhole, view.get()), PRAENORA_STATUS_INVALID_STATE,
                       committed);
        expect_failure(calls_.create_array(writer, "{"), PRAENORA_STATUS_INVALID_STATE, committed);
        expect_failure(calls_.commit(writer), PRAENORA_STATUS_INVALID_STATE, committed);
    }
    writer.reset();
    EXPECT_NE(open(reference), nullptr) << "closing the writer removed the store";
}

TEST_P(ArrayStoreService, AViewIsCheckedAgainstItsArray) {
    const std::vector<std::int32_t> values = counting<std::int32_t>(8);
    int number = 0;
    const auto fails = [&](const json& request, const View& view, const json& details) {
        const Writer writer = create_store({{"name", "s" + std::to_string(number++)}});
        create_array(writer, array_of("int32", {4, 2}));
        expect_failure(calls_.write(writer, request, view.get()), PRAENORA_STATUS_INVALID_ARGUMENT,
                       details);
    };
    const json view = {{"reason", "view"}, {"array", "a"}};
    const auto wrong = [&](const char* member) {
        json details = view;
        details["member"] = member;
        return details;
    };
    fails(kWhole, View(PRAENORA_DTYPE_UINT32, values.data(), {4, 2}), wrong("dtype"));
    fails(kWhole, View(PRAENORA_DTYPE_INT32, values.data(), {8}), wrong("rank"));
    fails(kWhole, View(PRAENORA_DTYPE_INT32, nullptr, {4, 2}), wrong("data"));
    fails(kWhole, View(PRAENORA_DTYPE_INT32, values.data(), {4, 2}, {8, 3}), wrong("strides"));
    // The view is wrong by itself before it is compared, and compared before the region.
    fails({{"array", "a"}, {"origin", {9, 9}}}, View(99, values.data(), {8}), wrong("dtype"));
    fails({{"array", "a"}, {"origin", {9, 9}}}, View(PRAENORA_DTYPE_INT32, values.data(), {8}),
          wrong("rank"));
    fails({{"array", "a"}, {"origin", {1, 0}}},
          View(PRAENORA_DTYPE_INT32, values.data(), {4, 2}), {{"pointer", "/origin"}});
}

TEST_P(ArrayStoreService, TheCallsOfOneWriterTakeTurns) {
    // commit() waits in the module's sink while other threads call the same writer.
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int32", {1}));
    std::mutex mutex;
    std::condition_variable changed;
    bool in_sink = false, let_go = false;
    Sink reference([&] {
        std::unique_lock<std::mutex> lock(mutex);
        in_sink = true;
        changed.notify_all();
        changed.wait(lock, [&] { return let_go; });
        return PRAENORA_STATUS_OK;
    });
    Call committed;
    std::thread committing([&] { committed = calls_.commit(writer, reference); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return in_sink; });
    }
    // One call waits for its turn, and another gives up its place when it is cancelled, which
    // changes nothing for the others. All of them are on threads of their own, so that this test
    // ends whatever they do.
    std::atomic<bool> returned{false}, gave_up{false};
    Call waited, impatient;
    std::thread waiting([&] {
        waited = calls_.create_array(writer, array_of("int8", {1}));
        returned = true;
    });
    Host host;
    host.cancel_after(3);
    std::thread giving_up([&] {
        impatient = calls_.with(host).create_array(writer, array_of("int8", {1}));
        gave_up = true;
    });
    for (int i = 0; i < 1000 && !gave_up; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(gave_up) << "a call that waits for its turn cannot be cancelled";
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_FALSE(returned) << "a call did not wait for its turn";
    {
        const std::lock_guard<std::mutex> lock(mutex);
        let_go = true;
    }
    changed.notify_all();
    committing.join();
    waiting.join();
    giving_up.join();
    EXPECT_TRUE(committed.ok()) << committed;
    expect_failure(impatient, PRAENORA_STATUS_CANCELLED);
    expect_failure(waited, PRAENORA_STATUS_INVALID_STATE, {{"reason", "committed"}});
}

// ---------------------------------------------------------------------------------------------
// The C boundary: NULL, sinks, hosts, documents.

TEST_P(ArrayStoreService, NullIsRefusedOrDoesNothing) {
    const praenora_array_store_v0& t = *calls_.table();
    t.close_session(nullptr);
    t.close_reader(nullptr);
    t.close_writer(nullptr);
    t.release(nullptr);

    // Whatever a document can be is right in the calls whose NULL it is that is refused.
    commit(create_store({{"name", "p"}}));
    write_file(step_.base() / "p/zarr.json", kGroup);
    const std::string create = step_.create().dump();
    const praenora_bytes document = array_store::bytes_of(create);
    const praenora_bytes href = array_store::bytes_of(R"({"href":"analysis/p"})");
    const praenora_bytes path = array_store::bytes_of(R"({"path":"p"})");
    const praenora_bytes store = array_store::bytes_of(R"({"name":"new"})");
    const praenora_bytes nothing = {nullptr, 0}, broken = {nullptr, 5};
    praenora_sink without_write = {nullptr, nullptr};
    auto* const some_session = reinterpret_cast<praenora_array_store_session*>(&without_write);
    auto* const some_reader = reinterpret_cast<praenora_array_store_reader*>(&without_write);
    auto* const some_writer = reinterpret_cast<praenora_array_store_writer*>(&without_write);
    auto* const some_buffer = reinterpret_cast<praenora_array_store_buffer*>(&without_write);
    praenora_array_view view{};
    view.struct_size = sizeof view;
    Sink out;
    praenora_array_store_session* session = nullptr;
    praenora_array_store_reader* reader = nullptr;
    praenora_array_store_writer* writer = nullptr;
    praenora_array_store_buffer* buffer = nullptr;

    // Each call with one argument that is wrong at a time. The out handles hold something before,
    // and NULL after.
    using Attempt = std::function<praenora_status(praenora_sink*)>;
    praenora_array_store_session* const live = session_.get();
    const struct {
        const char* name;
        Attempt call;
    } attempts[] = {
        {"open_session context",
         [&](praenora_sink* e) {
             session = some_session;
             return t.open_session(nullptr, nullptr, document, nothing, &session, e);
         }},
        {"open_session out",
         [&](praenora_sink* e) {
             return t.open_session(t.context, nullptr, document, nothing, nullptr, e);
         }},
        {"open_session create",
         [&](praenora_sink* e) {
             session = some_session;
             return t.open_session(t.context, nullptr, broken, nothing, &session, e);
         }},
        {"open_session options",
         [&](praenora_sink* e) {
             session = some_session;
             return t.open_session(t.context, nullptr, document, broken, &session, e);
         }},
        {"open_store session",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_store(nullptr, nullptr, href, &reader, out.get(), e);
         }},
        {"open_store reference",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_store(live, nullptr, broken, &reader, out.get(), e);
         }},
        {"open_store out",
         [&](praenora_sink* e) {
             return t.open_store(live, nullptr, href, nullptr, out.get(), e);
         }},
        {"open_store info",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_store(live, nullptr, href, &reader, nullptr, e);
         }},
        {"open_store info without write",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_store(live, nullptr, href, &reader, &without_write, e);
         }},
        {"open_path session",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_path(nullptr, nullptr, path, &reader, out.get(), e);
         }},
        {"open_path path",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_path(live, nullptr, broken, &reader, out.get(), e);
         }},
        {"open_path out",
         [&](praenora_sink* e) { return t.open_path(live, nullptr, path, nullptr, out.get(), e); }},
        {"open_path info",
         [&](praenora_sink* e) {
             reader = some_reader;
             return t.open_path(live, nullptr, path, &reader, nullptr, e);
         }},
        {"read reader",
         [&](praenora_sink* e) {
             buffer = some_buffer;
             return t.read(nullptr, nullptr, nothing, &buffer, &view, e);
         }},
        {"create_store session",
         [&](praenora_sink* e) {
             writer = some_writer;
             return t.create_store(nullptr, nullptr, store, &writer, e);
         }},
        {"create_store out",
         [&](praenora_sink* e) { return t.create_store(live, nullptr, store, nullptr, e); }},
        {"create_store store",
         [&](praenora_sink* e) {
             writer = some_writer;
             return t.create_store(live, nullptr, broken, &writer, e);
         }},
        {"create_array writer",
         [&](praenora_sink* e) { return t.create_array(nullptr, nullptr, nothing, e); }},
        {"write writer",
         [&](praenora_sink* e) { return t.write(nullptr, nullptr, nothing, &view, e); }},
        {"commit writer",
         [&](praenora_sink* e) { return t.commit(nullptr, nullptr, out.get(), e); }},
    };
    for (const auto& [name, attempt] : attempts) {
        SCOPED_TRACE(name);
        Sink error;
        const praenora_status status = attempt(error.get());
        expect_failure({status, "", error.text()}, PRAENORA_STATUS_INVALID_ARGUMENT);
        // It is not the content of a document that is wrong.
        EXPECT_FALSE(json::parse(error.text()).at("details").contains("pointer")) << error.text();
        EXPECT_EQ(attempt(nullptr), PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(attempt(&without_write), PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_TRUE(session == nullptr && reader == nullptr && writer == nullptr &&
                    buffer == nullptr)
            << "it left something in its out handle";
    }
    EXPECT_EQ(out.text(), "");
    EXPECT_EQ(step_.listing(), std::vector<std::string>{"p"});
    EXPECT_EQ(t.describe(nullptr, out.get()), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(t.describe(t.context, nullptr), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(t.describe(t.context, &without_write), PRAENORA_STATUS_INVALID_ARGUMENT);

    // read(), whose out pointers are two.
    const Writer published = create_store({{"name", "s"}});
    create_array(published, array_of("int8", {1}));
    const Reader readable = open(commit(published));
    const praenora_bytes request = array_store::bytes_of(R"({"array":"a"})");
    Sink error;
    EXPECT_EQ(t.read(readable.get(), nullptr, request, nullptr, &view, error.get()),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    buffer = some_buffer;
    EXPECT_EQ(t.read(readable.get(), nullptr, request, &buffer, nullptr, error.get()),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(buffer, nullptr);
    view.struct_size = 3;
    EXPECT_EQ(t.read(readable.get(), nullptr, request, &buffer, &view, error.get()),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(view.data, nullptr);
}

TEST_P(ArrayStoreService, ASinkThatRefusesEndsTheCallWithItsStatus) {
    constexpr praenora_status kOdd = 4711;
    const praenora_array_store_v0& t = *calls_.table();
    Sink refusing(kOdd);
    EXPECT_EQ(t.describe(t.context, refusing.get()), kOdd);

    Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int8", {1}));
    const Call failed = calls_.commit(writer, refusing);
    expect_failure(failed, kOdd, {{"store", "s"}});
    writer.reset();
    EXPECT_EQ(step_.listing(), std::vector<std::string>{}) << "a store without a reference";

    writer = create_store({{"name", "s"}});
    create_array(writer, array_of("int8", {1}));
    commit(writer);
    Sink error;
    praenora_array_store_reader* reader = nullptr;
    const praenora_status status =
        t.open_store(session_.get(), nullptr, array_store::bytes_of(R"({"href":"analysis/s"})"),
                     &reader, refusing.get(), error.get());
    expect_failure({status, "", error.text()}, kOdd, {{"store", "analysis/s"}});
    EXPECT_EQ(reader, nullptr);
    // An error document that is refused leaves the call's own status.
    EXPECT_EQ(t.open_store(session_.get(), nullptr,
                           array_store::bytes_of(R"({"href":"analysis/t"})"), &reader, error.get(),
                           refusing.get()),
              PRAENORA_STATUS_NOT_FOUND);
}

TEST_P(ArrayStoreService, EveryCallReadsItsDocumentStrictly) {
    const Writer published = create_store({{"name", "p"}});
    create_array(published, array_of("int8", {1}));
    const Reader readable = open(commit(published));
    const std::int8_t one = 1;
    const View view(PRAENORA_DTYPE_INT8, &one, {1});
    int number = 0;
    const auto writer = [&] {
        Writer made = create_store({{"name", "s" + std::to_string(number++)}});
        create_array(made, array_of("int8", {1}));
        return made;
    };
    const std::string create = step_.create().dump();
    Session session;
    Reader reader;
    Writer created;
    Array array;
    const struct {
        const char* name;
        std::function<Call(std::string_view)> call;
        const char* required; // a member that the document must have
        const char* root;     // the pointer of the whole document
    } calls[] = {
        {"open_session create",
         [&](std::string_view text) { return calls_.open_session(session, text, "{}"); },
         "/directories", ""},
        {"open_session options",
         [&](std::string_view text) { return calls_.open_session(session, create, text); },
         nullptr, "/options"},
        {"open_store",
         [&](std::string_view text) { return calls_.open_store(session_, reader, text); }, "/href",
         ""},
        {"open_path",
         [&](std::string_view text) { return calls_.open_path(session_, reader, text); }, "/path",
         ""},
        {"read", [&](std::string_view text) { return calls_.read(readable, array, text); },
         "/array", ""},
        {"create_store",
         [&](std::string_view text) { return calls_.create_store(session_, created, text); },
         "/name", ""},
        {"create_array",
         [&](std::string_view text) { return calls_.create_array(writer(), text); }, "/name", ""},
        {"write",
         [&](std::string_view text) { return calls_.write(writer(), text, view.get()); }, "/array",
         ""},
    };
    const std::string large(PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE + 1, ' ');
    for (const auto& c : calls) {
        SCOPED_TRACE(c.name);
        const bool create_document = std::string(c.name) == "open_session create";
        for (const char* text : {"[]", "{", "nonsense", "{} {}", "\"\"", "\xFF",
                                 R"({"zz":1,"zz":2})"}) {
            expect_failure(c.call(text), PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", c.root}});
        }
        if (!create_document) {
            // The first by its bytes, whatever the order, and before any other check.
            expect_failure(c.call(R"({"zz":1,"aa~/":2})"), PRAENORA_STATUS_INVALID_ARGUMENT,
                           {{"pointer", std::string(c.root) + "/aa~0~1"}});
        }
        if (c.required != nullptr) {
            expect_failure(c.call(""), PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", c.required}});
            expect_failure(c.call("{}"), PRAENORA_STATUS_INVALID_ARGUMENT,
                           {{"pointer", c.required}});
        }
        expect_failure(c.call(large), PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                       {{"limit", "document"},
                        {"size", large.size()},
                        {"maximum", PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE}});
    }
    // An error in a member that is nested, or in an entry of a list.
    expect_failure(calls_.open_session(session, create, R"({"concurrency":0})"),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/options/concurrency"}});
    expect_failure(calls_.create_array(writer(), json{{"name", "b"},
                                                      {"dtype", "int8"},
                                                      {"shape", {1, -1}}}),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/shape/1"}});
    expect_failure(calls_.create_store(session_, created, json{{"name", "a/b"}}),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/name"}});
}

TEST_P(ArrayStoreService, NamesThatDifferOnlyInCaseClash) {
    const Writer writer = create_store({{"name", "s"}});
    create_array(writer, {{"name", "Mean"}, {"dtype", "int8"}, {"shape", {1}}});
    expect_failure(
        calls_.create_array(writer, json{{"name", "mean"}, {"dtype", "int8"}, {"shape", {1}}}),
        PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/name"}, {"array", "mean"}});
}

TEST_P(ArrayStoreService, ANameKeepsItsCase) {
    const Writer writer = create_store({{"name", "Out.zarr"}});
    create_array(writer, {{"name", "Mean"}, {"dtype", "int8"}, {"shape", {1}}});
    const std::int8_t five = 5;
    write(writer, {{"array", "Mean"}}, View(PRAENORA_DTYPE_INT8, &five, {1}));
    const Reader reader = open(commit(writer));
    EXPECT_EQ(read(reader, {{"array", "Mean"}}).values<std::int8_t>().at(0), 5);
    Array array;
    expect_failure(calls_.read(reader, array, json{{"array", "mean"}}), PRAENORA_STATUS_NOT_FOUND);
    EXPECT_EQ(step_.listing(), std::vector<std::string>{"Out.zarr"});
    EXPECT_EQ(files_below(step_.work() / "Out.zarr"),
              (std::vector<std::string>{"Mean/c/0", "Mean/zarr.json", "zarr.json"}));
}

TEST_P(ArrayStoreService, OfTwoThingsThatAreWrongTheFirstIsReported) {
    // The order in which the sections of docs/specs/array-store-service.md name the checks.
    const std::int8_t one = 1;
    // open_store: the metadata, then the digest.
    write_file(step_.work() / "odd/zarr.json", "{");
    Reader reader;
    expect_failure(calls_.open_store(session_, reader,
                                     json{{"href", "analysis/odd"},
                                          {"directory_sha256", std::string(64, '0')}}),
                   PRAENORA_STATUS_DATA_INVALID, {{"reason", "metadata"}});
    // write: the array, the view, the region, the number of chunks.
    const std::uint64_t many = PRAENORA_ARRAY_STORE_MAX_CHUNKS + 1;
    int number = 0;
    const auto writer = [&] {
        Writer made = create_store({{"name", "s" + std::to_string(number++)}});
        create_array(made, array_of("int8", {many}, {{"chunks", {1}}}));
        return made;
    };
    expect_failure(calls_.write(writer(), json{{"array", "b"}}, nullptr),
                   PRAENORA_STATUS_NOT_FOUND);
    const View too_many(PRAENORA_DTYPE_INT8, &one, {many}, {0});
    expect_failure(calls_.write(writer(), json{{"array", "a"}, {"origin", {1}}}, too_many.get()),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/origin"}});
    // create_array: the size of a chunk, the name, the size of the metadata.
    const std::uint64_t large = PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE + 1;
    expect_failure(
        calls_.create_array(writer(), array_of("int8", {large}, {{"chunks", {large}}})),
        PRAENORA_STATUS_RESOURCE_EXHAUSTED, {{"limit", "chunk"}, {"size", large}});
    const json half = {{"attributes", {{"text", std::string(9u << 20, 'x')}}}};
    const Writer full = create_store({{"name", "full"}});
    create_array(full, array_of("int8", {1}, half));
    expect_failure(calls_.create_array(full, array_of("int8", {1}, half)),
                   PRAENORA_STATUS_INVALID_ARGUMENT, {{"pointer", "/name"}});
}

TEST_P(ArrayStoreService, LimitsHoldBeforeAnythingIsAllocated) {
    // A store that declares much and holds nothing.
    const std::uint64_t large = std::uint64_t{1} << 40;
    Writer writer = create_store({{"name", "s"}});
    create_array(writer, array_of("float64", {large, 2}, {{"chunks", {1, 1}}}));
    const Reader reader = open(commit(writer));
    Array array;
    expect_failure(calls_.read(reader, array, kWhole), PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   {{"limit", "buffer"},
                    {"size", large * 16},
                    {"maximum", PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE}});
    const std::uint64_t many = PRAENORA_ARRAY_STORE_MAX_CHUNKS + 1;
    expect_failure(calls_.read(reader, array, region({0, 0}, {many, 1})),
                   PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   {{"limit", "chunks"},
                    {"size", many},
                    {"maximum", PRAENORA_ARRAY_STORE_MAX_CHUNKS}});
    // A session's own limit, which holds to the byte.
    Session small;
    ASSERT_TRUE(calls_.open_session(small, step_.create(), json{{"max_buffer_bytes", 64}}).ok());
    Reader limited;
    ASSERT_TRUE(calls_.open_store(small, limited, json{{"href", "analysis/s"}}).ok());
    EXPECT_TRUE(calls_.read(limited, array, region({0, 0}, {4, 2})).ok());
    expect_failure(calls_.read(limited, array, region({0, 0}, {9, 1})),
                   PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   {{"limit", "buffer"}, {"size", 72}, {"maximum", 64}});
    // Writing.
    writer = create_store({{"name", "t"}});
    create_array(writer, array_of("uint8", {many}, {{"chunks", {1}}}));
    const std::uint8_t one = 1;
    expect_failure(
        calls_.write(writer, kWhole, View(PRAENORA_DTYPE_UINT8, &one, {many}, {0}).get()),
        PRAENORA_STATUS_RESOURCE_EXHAUSTED, {{"limit", "chunks"}, {"size", many}});
    writer = create_store({{"name", "u"}});
    expect_failure(calls_.create_array(
                       writer, array_of("float64", {1 << 25}, {{"chunks", {1 << 25}}})),
                   PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   {{"limit", "chunk"},
                    {"size", 1 << 28},
                    {"maximum", PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE}});
    writer = create_store({{"name", "v"}});
    const std::string text(9u << 20, 'x'); // twice that exceeds the limit
    create_array(writer, array_of("int8", {1}, {{"attributes", {{"text", text}}}}));
    expect_failure(calls_.create_array(writer, json{{"name", "b"},
                                                    {"dtype", "int8"},
                                                    {"shape", {1}},
                                                    {"attributes", {{"text", text}}}}),
                   PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   {{"limit", "metadata"}, {"maximum", PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE}});
    // The metadata of the group counts too.
    writer = create_store({{"name", "w"}, {"attributes", {{"text", text}}}});
    expect_failure(calls_.create_array(
                       writer, array_of("int8", {1}, {{"attributes", {{"text", text}}}})),
                   PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                   {{"limit", "metadata"}, {"maximum", PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE}});
}

// ---------------------------------------------------------------------------------------------
// The host: logging and cancellation.

TEST_P(ArrayStoreService, AHostIsUsedAsFarAsItGoes) {
    const std::vector<double> values = counting<double>(10);
    const auto everything = [&](const Client& calls, const std::string& name) {
        Session session;
        EXPECT_TRUE(calls.open_session(session, step_.create()).ok());
        Writer writer;
        EXPECT_TRUE(calls.create_store(session, writer, json{{"name", name}}).ok());
        EXPECT_TRUE(calls.create_array(writer, array_of("float64", {10})).ok());
        const View view(PRAENORA_DTYPE_FLOAT64, values.data(), {10});
        EXPECT_TRUE(calls.write(writer, kWhole, view.get()).ok());
        const Call committed = calls.commit(writer);
        Reader reader;
        EXPECT_TRUE(calls.open_store(session, reader, committed.document()).ok());
        Array array;
        EXPECT_TRUE(calls.read(reader, array, region({3}, {7})).ok());
    };
    Host host;
    everything(calls_.with(host), "logged");
    EXPECT_GE(host.polls(), 7);
    // What it says, at debug level: the store that was created, published and opened, and the
    // bytes that were written and read; no directory.
    const std::vector<std::string> logged = host.logged();
    ASSERT_EQ(logged.size(), 5u) << json(logged).dump(1);
    for (const std::string& line : logged) {
        EXPECT_EQ(line.substr(0, 2), std::to_string(PRAENORA_LOG_DEBUG) + " ");
        EXPECT_NE(line.find("logged"), std::string::npos) << line;
    }
    EXPECT_NE(logged[1].find(" 80 bytes"), std::string::npos) << logged[1];
    EXPECT_NE(logged[4].find(" 56 bytes"), std::string::npos) << logged[4];
    expect_no_directory(json(logged));

    Host silent; // an older host, whose struct ends before its callbacks
    silent.set_struct_size(offsetof(praenora_host_api, log));
    silent.cancel_after(0);
    everything(calls_.with(silent), "t");
    EXPECT_EQ(silent.polls(), 0);
    EXPECT_TRUE(silent.logged().empty());
}

TEST_P(ArrayStoreService, ACancelledCallComesBeforeItsDocuments) {
    Host host;
    host.cancel_after(0);
    const Client late = calls_.with(host);
    Session session;
    Reader reader;
    Writer writer;
    Array array;
    expect_failure(late.open_session(session, "{", "{"), PRAENORA_STATUS_CANCELLED);
    expect_failure(late.open_store(session_, reader, "{"), PRAENORA_STATUS_CANCELLED);
    expect_failure(late.open_path(session_, reader, "{"), PRAENORA_STATUS_CANCELLED);
    expect_failure(late.create_store(session_, writer, "{"), PRAENORA_STATUS_CANCELLED);
    create_array(create_store({{"name", "s"}}), array_of("int8", {1}));
    const Reader readable = open(commit(create_store({{"name", "t"}})));
    expect_failure(late.read(readable, array, "{"), PRAENORA_STATUS_CANCELLED);
}

TEST_P(ArrayStoreService, ACallCanBeCancelledAtEveryPoll) {
    // Each call is cancelled at its first poll, its second, and so on, until it succeeds. After a
    // cancelled one there is no handle, no store, and a writer that cannot publish.
    const std::vector<std::int32_t> values = counting<std::int32_t>(1000);
    const View view(PRAENORA_DTYPE_INT32, values.data(), {1000});
    const auto until_it_succeeds = [&](const char* what,
                                       const std::function<Call(const Client&)>& call,
                                       const std::function<void(int)>& after_cancel) {
        for (int polls = 0; polls < 1000; ++polls) {
            Host host;
            host.cancel_after(polls);
            const Call result = call(calls_.with(host));
            if (result.ok()) {
                EXPECT_GT(polls, 0) << what << " never polled";
                return;
            }
            expect_failure(result, PRAENORA_STATUS_CANCELLED);
            after_cancel(polls);
        }
        ADD_FAILURE() << what << " did not succeed";
    };
    const auto writer_with_array = [&](const char* name) {
        Writer writer = create_store({{"name", name}});
        create_array(writer, array_of("int32", {1000}, {{"chunks", {90}}}));
        return writer;
    };

    Writer writer;
    // A call that was cancelled at its first poll had not begun, and the writer is as it was.
    const auto spoiled_if_it_began = [&](int polls) {
        if (polls > 0) {
            expect_spoiled(writer);
        }
    };

    Session session;
    until_it_succeeds(
        "open_session",
        [&](const Client& calls) { return calls.open_session(session, step_.create()); },
        [&](int) { EXPECT_EQ(session, nullptr); });
    until_it_succeeds(
        "create_store",
        [&](const Client& calls) {
            return calls.create_store(session_, writer, json{{"name", "s"}});
        },
        [&](int) {
            EXPECT_EQ(writer, nullptr);
            EXPECT_EQ(step_.listing(), std::vector<std::string>{});
        });
    until_it_succeeds(
        "create_array",
        [&](const Client& calls) {
            writer = create_store({{"name", "s"}});
            return calls.create_array(writer, array_of("int32", {1000}));
        },
        spoiled_if_it_began);
    until_it_succeeds(
        "write",
        [&](const Client& calls) {
            writer = writer_with_array("s");
            return calls.write(writer, kWhole, view.get());
        },
        spoiled_if_it_began);
    until_it_succeeds(
        "commit",
        [&](const Client& calls) {
            writer = writer_with_array("s");
            write(writer, kWhole, view);
            return calls.commit(writer);
        },
        [&](int polls) {
            EXPECT_FALSE(fs::exists(step_.work() / "s"));
            spoiled_if_it_began(polls);
        });
    writer.reset();
    EXPECT_EQ(step_.listing(), std::vector<std::string>{"s"});

    const json reference = {{"href", "analysis/s"},
                            {"directory_sha256", expected_digest(step_.work() / "s")}};
    Reader reader;
    until_it_succeeds(
        "open_store",
        [&](const Client& calls) { return calls.open_store(session_, reader, reference); },
        [&](int) { EXPECT_EQ(reader, nullptr); });
    Array array;
    until_it_succeeds(
        "read", [&](const Client& calls) { return calls.read(reader, array, kWhole); },
        [&](int) {
            EXPECT_EQ(array.buffer, nullptr);
            EXPECT_EQ(array.view.data, nullptr);
        });
    EXPECT_EQ(array.values<std::int32_t>(), values);
}

TEST_P(ArrayStoreService, ALongCallEndsSoonAfterItIsCancelled) {
    // Each of these calls would go on for a while: it writes or reads a million chunks, or computes
    // the digest of a file of 1 GiB.
    const auto cancelled = [&](const char* what, const std::function<Call(const Client&)>& call) {
        SCOPED_TRACE(what);
        using Clock = std::chrono::steady_clock;
        Host host;
        Clock::time_point asked;
        std::thread asking([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            asked = Clock::now();
            host.cancel_after(0);
        });
        const Call result = call(calls_.with(host));
        const Clock::time_point ended = Clock::now();
        asking.join();
        expect_failure(result, PRAENORA_STATUS_CANCELLED);
        // The service promises 100 ms and the piece in progress; a busy machine takes longer.
        EXPECT_LT(std::chrono::duration<double>(ended - asked).count(), 5.0);
    };
    const std::uint64_t many = PRAENORA_ARRAY_STORE_MAX_CHUNKS;
    const std::uint8_t one = 1;
    const View view(PRAENORA_DTYPE_UINT8, &one, {many}, {0});
    const auto writer_of = [&](const char* name) {
        Writer writer = create_store({{"name", name}});
        create_array(writer, array_of("uint8", {many}, {{"chunks", {1}}}));
        return writer;
    };
    const auto add_large_file = [](const fs::path& store) {
        write_file(store / "zeros", "");
        fs::resize_file(store / "zeros", std::uint64_t{1} << 30);
    };

    Writer writer = writer_of("s");
    cancelled("write",
              [&](const Client& calls) { return calls.write(writer, kWhole, view.get()); });
    expect_spoiled(writer);
    writer = writer_of("s");
    add_large_file(staging());
    cancelled("commit", [&](const Client& calls) { return calls.commit(writer); });
    expect_spoiled(writer);

    writer = writer_of("s");
    json reference = commit(writer);
    Reader reader = open(reference);
    Array array;
    cancelled("read", [&](const Client& calls) { return calls.read(reader, array, kWhole); });
    EXPECT_EQ(array.buffer, nullptr);
    add_large_file(step_.work() / "s");
    cancelled("open_store",
              [&](const Client& calls) { return calls.open_store(session_, reader, reference); });
    EXPECT_EQ(reader, nullptr);
}

// ---------------------------------------------------------------------------------------------
// Concurrent calls.

TEST_P(ArrayStoreService, CallsFromManyThreadsDoNotDisturbEachOther) {
    const std::vector<double> values = counting<double>(64 * 100);
    const Writer source = create_store({{"name", "source"}});
    create_array(source, array_of("float64", {64, 100}, {{"chunks", {7, 100}}}));
    write(source, kWhole, View(PRAENORA_DTYPE_FLOAT64, values.data(), {64, 100}));
    const json reference = commit(source);
    const Reader shared = open(reference);

    // Each thread reads through the shared reader, and opens and publishes stores, one half of them
    // with the shared session and the other with a session of their own.
    std::mutex mutex;
    std::vector<std::string> digests;
    std::vector<std::thread> threads;
    for (std::uint64_t number = 0; number < 8; ++number) {
        threads.emplace_back([&, number] {
            Session own;
            EXPECT_TRUE(
                calls_.open_session(own, step_.create(), json{{"concurrency", number + 1}}).ok());
            const Session& session = number % 2 == 0 ? session_ : own;
            for (std::uint64_t round = 0; round < 5; ++round) {
                Array rows;
                const Extents origin = {number * 8, 0}, shape = {8, 100};
                EXPECT_TRUE(calls_.read(shared, rows, region(origin, shape)).ok());
                EXPECT_EQ(rows.values<double>().at(1), values[number * 800 + 1]);
                Reader reader;
                EXPECT_TRUE(calls_.open_store(session, reader, reference).ok());
                Array array;
                EXPECT_TRUE(calls_.read(reader, array, kWhole).ok());
                EXPECT_EQ(array.values<double>(), values);

                Writer writer;
                const std::string name = std::to_string(number) + "-" + std::to_string(round);
                EXPECT_TRUE(calls_.create_store(session, writer, json{{"name", name}}).ok());
                const json rows_of_chunks = {{"chunks", {7, 100}}};
                EXPECT_TRUE(
                    calls_.create_array(writer, array_of("float64", {64, 100}, rows_of_chunks))
                        .ok());
                EXPECT_TRUE(calls_.write(writer, kWhole, &array.view).ok());
                const Call committed = calls_.commit(writer);
                EXPECT_TRUE(committed.ok()) << committed;
                const std::lock_guard<std::mutex> lock(mutex);
                digests.push_back(committed.document().value("directory_sha256", ""));
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    ASSERT_EQ(digests.size(), 40u);
    for (const std::string& digest : digests) {
        EXPECT_EQ(digest, reference.value("directory_sha256", "none"));
    }
}

} // namespace praenora::test
