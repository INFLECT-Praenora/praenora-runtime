// What the provider tensorstore (src/providers/tensorstore) does beyond the rules that every
// provider of praenora.array-store@0 keeps (docs/specs/array-store-service.md, the tensorstore
// provider's section): it reads what zarr-python writes with each codec and layout; it tells a
// chunk that cannot be decoded from a file that cannot be read; nothing of a write goes on once it
// returned, whatever failed; it ends a read that hangs when it is cancelled; it keeps to the threads
// of a session and caches nothing; and its errors name no directory of the run, wherever on a path
// TensorStore failed. Built with PRAENORA_WITH_TENSORSTORE.
#include "array_store_service_checks.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace praenora::test {

namespace {

namespace fs = std::filesystem;
using array_store::Array;
using array_store::Call;
using array_store::Extents;
using array_store::Host;
using array_store::json;
using array_store::Reader;
using array_store::Session;
using array_store::View;
using array_store::Writer;

const json kWhole = {{"array", "a"}};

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

// The store that zarr-python wrote (tests/fixtures/stores/write_zarr_python.py), and what its arrays
// of `count` elements hold.
fs::path zarr_python() { return fixture_path("stores/zarr-python"); }
std::vector<double> zarr_python_values(std::size_t count) {
    std::vector<double> values(count);
    for (std::size_t i = 0; i < count; ++i) {
        values[i] = static_cast<double>(i) * 1.5 - 2;
    }
    return values;
}

// A Zstandard frame that says nothing of its size and holds `blocks` runs of 128 KiB zeros, each of
// which takes 4 bytes.
std::string zstd_zeros(std::uint32_t blocks) {
    std::string frame("\x28\xB5\x2F\xFD\x00\x58", 6);
    for (std::uint32_t i = 1; i <= blocks; ++i) {
        const std::uint32_t header = (128u * 1024) << 3 | 1u << 1 | (i == blocks ? 1u : 0u);
        frame += {static_cast<char>(header), static_cast<char>(header >> 8),
                  static_cast<char>(header >> 16), '\0'};
    }
    return frame;
}

#ifndef _WIN32
// Lets the thread go on that waits for a writer of `pipe`.
void release_reader(const fs::path& pipe) {
    int writer = -1;
    for (int i = 0; i < 500 && writer < 0; ++i) {
        writer = ::open(pipe.c_str(), O_WRONLY | O_NONBLOCK);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GE(writer, 0) << "nothing reads " << pipe;
    ::close(writer);
}
#endif

#ifdef __linux__
// How many threads of the process run, or wait for a processor, but for the caller's.
std::size_t running_threads() {
    std::size_t count = 0;
    for (const auto& task : fs::directory_iterator("/proc/self/task")) {
        const std::string line = read_file(task.path() / "stat"); // "<id> (<name>) <state> ..."
        const std::size_t name_end = line.rfind(')');
        count += name_end != std::string::npos && line.compare(name_end, 3, ") R") == 0 ? 1 : 0;
    }
    return count - 1;
}
#endif

class TensorstoreProvider : public ArrayStoreService {
protected:
    // A writer of the store "s" with the array `array`, which is named "a".
    Writer writer_with(json array) const {
        array["name"] = "a";
        Writer writer = create_store({{"name", "s"}});
        create_array(writer, array);
        return writer;
    }

    // Makes the store `path`, below the base, of copies of the array `name` of the store that
    // zarr-python wrote. Returns its directory.
    fs::path copy(const std::string& name, const std::string& path,
                  const std::vector<std::string>& arrays = {"a"}) const {
        const fs::path store = step_.base() / fs::u8path(path);
        fs::remove_all(store);
        write_file(store / "zarr.json", R"({"zarr_format":3,"node_type":"group"})");
        for (const std::string& array : arrays) {
            fs::copy(zarr_python() / name, store / array, fs::copy_options::recursive);
        }
        return store;
    }

    // The call that reads such a copy, whose one chunk file holds `chunk`.
    Call read_with_chunk(const std::string& name, const std::string& chunk) const {
        write_file(copy(name, "copy.zarr") / "a/c/0/0", chunk);
        Reader reader = open_path("copy.zarr");
        Array array;
        return calls_.read(reader, array, kWhole);
    }

    Reader open_path(const std::string& path) const {
        Reader reader;
        const Call call = calls_.open_path(session_, reader, json{{"path", path}});
        EXPECT_TRUE(call.ok()) << call;
        return reader;
    }
};

} // namespace

TEST_P(TensorstoreProvider, IsTheTensorStoreOfTheBuild) {
    EXPECT_EQ(description_.at("engine"),
              (json{{"name", "tensorstore"}, {"version", PRAENORA_TEST_TENSORSTORE_VERSION}}));
    EXPECT_EQ(description_.at("codecs"), (json{"blosc", "bytes", "crc32c", "gzip",
                                               "sharding_indexed", "transpose", "zstd"}));
    EXPECT_EQ(description_.at("compressions"), (json{"gzip", "none", "zstd"}));
    EXPECT_EQ(description_.at("sharding"), true);
}

TEST_P(TensorstoreProvider, ReadsEveryFormThatZarrPythonWrites) {
    Reader reader;
    const Call opened =
        calls_.open_path(session_, reader, json{{"path", zarr_python().u8string()}});
    ASSERT_TRUE(opened.ok()) << opened;
    EXPECT_EQ(opened.document().at("attributes"), (json{{"written_by", "zarr-python"}}));
    const json arrays = opened.document().at("arrays");
    EXPECT_EQ(arrays.size(), 16u);
    for (const auto& [name, info] : arrays.items()) {
        SCOPED_TRACE(name);
        ASSERT_FALSE(info.contains("unreadable")) << info;
        const auto rows = info.at("shape").at(0).get<std::size_t>();
        const auto columns = info.at("shape").at(1).get<std::size_t>();
        const std::vector<double> values = zarr_python_values(rows * columns);
        EXPECT_EQ(read(reader, {{"array", name}}).values<double>(), values);
        // Two elements of the second row, which is the second chunk of a shard.
        EXPECT_EQ(read(reader, {{"array", name}, {"origin", {1, 1}}, {"shape", {1, 2}}})
                      .values<double>(),
                  (std::vector<double>{values[columns + 1], values[columns + 2]}));
        // The flag of a Blosc chunk whose data were not compressed but copied, which would test no
        // compressor.
        if (name.rfind("blosc", 0) == 0) {
            EXPECT_EQ(read_file(zarr_python() / name / "c/0/0").at(2) & 2, 0);
        }
    }
}

TEST_P(TensorstoreProvider, AChunkThatCannotBeDecodedIsInvalidData) {
    const auto invalid = [&](const std::string& name, const std::string& what,
                             const std::string& chunk) {
        SCOPED_TRACE(name + ", " + what);
        const Call call = read_with_chunk(name, chunk);
        expect_failure(call, PRAENORA_STATUS_DATA_INVALID,
                       {{"store", "copy.zarr"}, {"array", "a"}});
        EXPECT_NE(call.detail("engine_error").find("\"copy.zarr/a/c/0/0\""), std::string::npos)
            << call;
    };
    const json arrays = json::parse(read_file(zarr_python() / "zarr.json"))
                            .at("consolidated_metadata")
                            .at("metadata");
    for (const auto& [name, metadata] : arrays.items()) {
        const std::string chunk = read_file(zarr_python() / name / "c/0/0");
        ASSERT_FALSE(chunk.empty()) << name;
        invalid(name, "cut", chunk.substr(0, chunk.size() - 3));
        invalid(name, "empty", "");
        invalid(name, "something else", "this is no chunk of the array but some other bytes");
    }
    for (const char* name : {"crc32c", "zstd-checksum", "gzip"}) {
        // A byte of the data, or of what checks it.
        std::string chunk = read_file(zarr_python() / name / "c/0/0");
        chunk[chunk.size() - 6] ^= 1;
        invalid(name, "a byte changed", chunk);
    }
    // 4 GiB from 128 KiB, for a chunk of 48 bytes: TensorStore stops at the 49th.
    invalid("zstd", "a frame that is much larger than the chunk", zstd_zeros(32768));
    // The size that a Blosc header claims.
    std::string claims = read_file(zarr_python() / "blosc-lz4" / "c/0/0");
    claims.replace(4, 4, "\xEF\xFF\xFF\x7F");
    invalid("blosc-lz4", "a header that claims 2 GiB", claims);
}

TEST_P(TensorstoreProvider, AChunkThatWouldBeDecodedWithoutALimitIsNotRead) {
    // Blosc takes the whole output of the decoder before it, whose size nothing limits: with one
    // byte of a small chunk changed, TensorStore would ask for more memory than there is, on a
    // thread of its own, and end the process.
    const fs::path metadata = copy("blosc-lz4", "in.zarr") / "a/zarr.json";
    json array = json::parse(read_file(metadata));
    array.at("codecs").push_back({{"name", "zstd"}, {"configuration", {{"level", 1}}}});
    write_file(metadata, array.dump());
    Array target;
    const Call call = calls_.read(open_path("in.zarr"), target, kWhole);
    expect_failure(call, PRAENORA_STATUS_UNSUPPORTED, {{"reason", "codec"}});
}

TEST_P(TensorstoreProvider, NothingIsCached) {
    // The file of a chunk changes, but not its time, by which TensorStore tells whether what it has
    // is still what the file holds.
    const fs::path chunk = copy("bytes-little", "in.zarr") / "a/c/0/0";
    const Reader reader = open_path("in.zarr");
    EXPECT_EQ(read(reader, kWhole).values<double>(), zarr_python_values(6));
    const auto time = fs::last_write_time(chunk);
    write_file(chunk, std::string(48, '\0'));
    fs::last_write_time(chunk, time);
    EXPECT_EQ(read(reader, kWhole).values<double>(), std::vector<double>(6, 0.0));
}

TEST_P(TensorstoreProvider, AFailedWriteIsOverWhenItReturns) {
    // 64 chunks of 1 MiB, the first of which cannot be written. TensorStore reports that while it
    // still encodes and writes the others, which would make the directory of the store again after
    // the writer removed it.
    constexpr std::size_t kRows = 64, kColumns = std::size_t{1} << 17;
    std::vector<double> values(kRows * kColumns);
    for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = static_cast<double>(i * 2654435761u % 1000003);
    }
    const View view(PRAENORA_DTYPE_FLOAT64, values.data(), {kRows, kColumns});
    for (const std::uint64_t shard : {1, 4}) {
        SCOPED_TRACE(shard);
        {
            const Writer writer =
                writer_with({{"dtype", "float64"},
                             {"shape", {kRows, kColumns}},
                             {"chunks", {1, kColumns}},
                             {"shards", {shard, kColumns}},
                             {"compression", {{"name", "zstd"}, {"level", 12}}}});
            write_file(staging() / "a/c/0", "a file where a directory goes");
            expect_failure(calls_.write(writer, kWhole, view.get()), PRAENORA_STATUS_IO_ERROR,
                           {{"store", "s"}, {"array", "a"}});
            expect_spoiled(writer);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        EXPECT_TRUE(fs::is_empty(step_.work()));
    }
}

TEST_P(TensorstoreProvider, EveryLevelOfACompressionIsWritten) {
    const std::vector<double> values(1000, 1.25);
    const View view(PRAENORA_DTYPE_FLOAT64, values.data(), {1000});
    for (const auto& [name, level] : std::vector<std::pair<std::string, int>>{
             {"zstd", 1}, {"zstd", 22}, {"gzip", 1}, {"gzip", 9}}) {
        SCOPED_TRACE(name + " " + std::to_string(level));
        const json compression = {{"name", name}, {"level", level}};
        const Writer writer = writer_with(
            {{"dtype", "float64"}, {"shape", {1000}}, {"compression", compression}});
        write(writer, kWhole, view);
        const Reader reader = open(commit(writer));
        EXPECT_EQ(read(reader, kWhole).values<double>(), values);
        fs::remove_all(step_.work() / "s");
    }
}

TEST_P(TensorstoreProvider, ShardsOfTheMostAxesOnOneThread) {
    const Call opened = calls_.open_session(session_, step_.create(), json{{"concurrency", 1}});
    ASSERT_TRUE(opened.ok()) << opened;
    Extents shape(31, 1), chunks(31, 1);
    shape[0] = 8;
    shape[30] = 6;
    Extents shards = shape;
    shards[0] = 4;
    std::vector<std::int32_t> values(48);
    for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = static_cast<std::int32_t>(i * i);
    }
    const Writer writer = writer_with(
        {{"dtype", "int32"}, {"shape", shape}, {"chunks", chunks}, {"shards", shards}});
    write(writer, kWhole, View(PRAENORA_DTYPE_INT32, values.data(), shape));
    const json reference = commit(writer);
    EXPECT_EQ(read(open(reference), kWhole).values<std::int32_t>(), values);
    // One file for each shard, and none that TensorStore wrote on the way.
    std::size_t files = 0;
    for (const auto& entry : fs::recursive_directory_iterator(step_.work() / "s")) {
        files += entry.is_regular_file() ? 1 : 0;
        EXPECT_EQ(entry.path().filename().string().find("__lock"), std::string::npos) << entry;
    }
    EXPECT_EQ(files, 4u);
}

TEST_P(TensorstoreProvider, TheLastElementsOfTheLargestArray) {
    const std::uint64_t size = std::uint64_t{1} << 60;
    const Writer writer =
        writer_with({{"dtype", "uint8"}, {"shape", {size}}, {"chunks", {1u << 20}}});
    const std::vector<std::uint8_t> values = {1, 2, 3, 4, 5};
    write(writer, {{"array", "a"}, {"origin", {size - 5}}},
          View(PRAENORA_DTYPE_UINT8, values.data(), {5}));
    const Reader reader = open(commit(writer));
    EXPECT_EQ(read(reader, {{"array", "a"}, {"origin", {size - 6}}}).values<std::uint8_t>(),
              (std::vector<std::uint8_t>{0, 1, 2, 3, 4, 5}));
}

TEST_P(TensorstoreProvider, AnErrorNamesNoDirectoryWhereverItWasRaised) {
    const std::vector<double> values(8, 1.5);
    const View view(PRAENORA_DTYPE_FLOAT64, values.data(), {8});
    const json array = {{"dtype", "float64"}, {"shape", {8}}};
    // The array's directory is a file, and then the step's, and the work root.
    for (const fs::path& path :
         {step_.work() / ".s.staging-0" / "a", step_.work(), step_.work_root()}) {
        SCOPED_TRACE(path.u8string());
        const Writer writer = writer_with(array);
        const fs::path aside = step_.scratch() / "aside";
        fs::rename(path, aside);
        write_file(path, "a file");
        const Call call = calls_.write(writer, kWhole, view.get());
        fs::remove(path);
        fs::rename(aside, path);
        expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", "s"}, {"array", "a"}});
        const std::string text = call.detail("engine_error");
        EXPECT_NE(text.find("\"s/a/c/0\""), std::string::npos) << call;
        EXPECT_EQ(text.find('\\'), std::string::npos) << call;
    }
}

TEST_P(TensorstoreProvider, NoFileIsLocked) {
    // The names of the files that TensorStore would lock are taken by directories.
    const Writer writer = writer_with({{"dtype", "float64"}, {"shape", {2}}, {"chunks", {1}}});
    const fs::path chunks = staging() / "a" / "c";
    for (const char* chunk : {"0", "1"}) {
        fs::create_directories(chunks / (std::string(chunk) + ".__lock"));
    }
    const std::vector<double> values = {1, 2};
    write(writer, kWhole, View(PRAENORA_DTYPE_FLOAT64, values.data(), {2}));
    EXPECT_TRUE(fs::is_regular_file(chunks / "0"));
    EXPECT_TRUE(fs::is_regular_file(chunks / "1"));
}

TEST_P(TensorstoreProvider, ACancelledReadKeepsItsMemoryUntilItIsOver) {
    // One thread decodes 128 chunks of 2 MiB. The read is cancelled among them and its buffer is
    // given up, while TensorStore still decodes a chunk into it: memory that was unmapped by then
    // would end the process.
    const Call opened = calls_.open_session(session_, step_.create(), json{{"concurrency", 1}});
    ASSERT_TRUE(opened.ok()) << opened;
    constexpr std::uint64_t kChunks = 128, kChunk = std::uint64_t{1} << 21;
    const std::vector<std::uint8_t> values(kChunks * kChunk, 1);
    const Writer writer = writer_with({{"dtype", "uint8"},
                                       {"shape", {kChunks, kChunk}},
                                       {"chunks", {1, kChunk}},
                                       {"compression", {{"name", "gzip"}}}});
    write(writer, kWhole, View(PRAENORA_DTYPE_UINT8, values.data(), {kChunks, kChunk}));
    const Reader reader = open(commit(writer));
    for (int polls = 1; polls <= 3; ++polls) {
        Host host;
        host.cancel_after(polls);
        Array target;
        expect_failure(calls_.with(host).read(reader, target, kWhole), PRAENORA_STATUS_CANCELLED);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

#ifndef _WIN32
TEST_P(TensorstoreProvider, AFileThatCannotBeReadIsAnInputOutputError) {
    const std::string path = "it's \"x\"\t\n\x01\x7F é/in.zarr";
    const fs::path chunk = copy("bytes-little", path) / "a/c/0/0";
    fs::remove(chunk);
    fs::create_symlink("0", chunk); // to itself
    Array target;
    const Call call = calls_.read(open_path(path), target, kWhole);
    expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", path}, {"array", "a"}});
    EXPECT_NE(call.detail("engine_error").find('"' + path + "/a/c/0/0\""), std::string::npos)
        << call;
}

TEST_P(TensorstoreProvider, APathInAnErrorIsWrittenAsPathsAre) {
    // The directory of the chunks is a link to nothing. TensorStore's message has a NUL in the
    // place of each '/' of the path below the directory that it could not open.
    const Writer writer = writer_with({{"dtype", "float64"}, {"shape", {2, 2}}});
    fs::create_symlink("nowhere", staging() / "a" / "c");
    const std::vector<double> values(4, 1.5);
    const View view(PRAENORA_DTYPE_FLOAT64, values.data(), {2, 2});
    const Call call = calls_.write(writer, kWhole, view.get());
    expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", "s"}, {"array", "a"}});
    const std::string text = call.detail("engine_error");
    EXPECT_NE(text.find("directory: \"s/a/c/0/0\""), std::string::npos) << call;
}

TEST_P(TensorstoreProvider, APathThatTensorStoreWouldChangeIsRefused) {
    // TensorStore takes '\' for '/': it would look beside the store, and write there.
    for (const char* name : {"a\\b", "x.__lock"}) {
        SCOPED_TRACE(name);
        copy("bytes-little", name);
        Array target;
        const Call call = calls_.read(open_path(name), target, kWhole);
        expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", name}, {"array", "a"}});
    }
}

TEST_P(TensorstoreProvider, AReadThatHangsEndsWhenItIsCancelled) {
    // A chunk that is a pipe without a writer: opening it does not return.
    const fs::path pipe = copy("bytes-little", "in.zarr", {"a", "b"}) / "a/c/0/0";
    fs::remove(pipe);
    ASSERT_EQ(mkfifo(pipe.c_str(), 0600), 0);
    const Reader reader = open_path("in.zarr");
    Host host;
    host.cancel_after(5);
    const auto begin = std::chrono::steady_clock::now();
    Array target;
    const Call call = calls_.with(host).read(reader, target, kWhole);
    const std::chrono::duration<double> took = std::chrono::steady_clock::now() - begin;
    expect_failure(call, PRAENORA_STATUS_CANCELLED);
    EXPECT_EQ(target.buffer, nullptr);
    EXPECT_EQ(host.polls(), 6);
    EXPECT_LT(took.count(), 5.0);
    // The rest of the session goes on, also once TensorStore got something from the pipe.
    EXPECT_EQ(read(reader, {{"array", "b"}}).values<double>(), zarr_python_values(6));
    release_reader(pipe);
    EXPECT_EQ(read(reader, {{"array", "b"}}).values<double>(), zarr_python_values(6));
}

TEST_P(TensorstoreProvider, ASessionReadsFilesOnAsManyThreadsAsItsConcurrency) {
    // Two threads: with one that waits for a pipe the session still reads, and with two it does not.
    const Call opened = calls_.open_session(session_, step_.create(), json{{"concurrency", 2}});
    ASSERT_TRUE(opened.ok()) << opened;
    const fs::path store = copy("bytes-little", "in.zarr", {"a", "b", "c"});
    for (const char* array : {"a", "b"}) {
        fs::remove(store / array / "c/0/0");
        ASSERT_EQ(mkfifo((store / array / "c/0/0").c_str(), 0600), 0);
    }
    const Reader reader = open_path("in.zarr");
    const auto status_of_reading = [&](const char* array) {
        Host host;
        host.cancel_after(10);
        Array target;
        return calls_.with(host).read(reader, target, json{{"array", array}}).status;
    };
    EXPECT_EQ(status_of_reading("a"), PRAENORA_STATUS_CANCELLED);
    EXPECT_EQ(read(reader, {{"array", "c"}}).values<double>(), zarr_python_values(6));
    EXPECT_EQ(status_of_reading("b"), PRAENORA_STATUS_CANCELLED);
    EXPECT_EQ(status_of_reading("c"), PRAENORA_STATUS_CANCELLED);
    release_reader(store / "a/c/0/0");
    release_reader(store / "b/c/0/0");
    EXPECT_EQ(read(reader, {{"array", "c"}}).values<double>(), zarr_python_values(6));
}

TEST_P(TensorstoreProvider, AFailedWriteReadsItsMemoryNoMore) {
    // As AFailedWriteIsOverWhenItReturns. A module may free its memory then; here it becomes
    // unreadable, so that whatever still reads it ends the process.
    constexpr std::size_t kRows = 64, kColumns = std::size_t{1} << 17;
    constexpr std::size_t kSize = kRows * kColumns * sizeof(double);
    void* memory = mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    ASSERT_NE(memory, MAP_FAILED);
    auto* values = static_cast<double*>(memory);
    for (std::size_t i = 0; i < kRows * kColumns; ++i) {
        values[i] = static_cast<double>(i * 2654435761u % 1000003);
    }
    const Writer writer = writer_with(
        {{"dtype", "float64"}, {"shape", {kRows, kColumns}}, {"chunks", {1, kColumns}}});
    write_file(staging() / "a/c/0", "a file where a directory goes");
    const View view(PRAENORA_DTYPE_FLOAT64, memory, {kRows, kColumns});
    const Call call = calls_.write(writer, kWhole, view.get());
    ASSERT_EQ(mprotect(memory, kSize, PROT_NONE), 0);
    expect_failure(call, PRAENORA_STATUS_IO_ERROR, {{"store", "s"}, {"array", "a"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    munmap(memory, kSize);
}

TEST_P(TensorstoreProvider, WhatIsNoFileInThePlaceOfAChunkReadsAsTheFillValue) {
    const std::vector<std::pair<const char*, std::function<void(const fs::path&)>>> cases = {
        {"a directory", [](const fs::path& c) { fs::create_directories(c / "0/0"); }},
        {"a link that leads nowhere",
         [](const fs::path& c) {
             fs::create_directories(c / "0");
             fs::create_symlink("nowhere", c / "0/0");
         }},
        {"a link to a device",
         [](const fs::path& c) {
             fs::create_directories(c / "0");
             fs::create_symlink("/dev/null", c / "0/0");
         }},
        {"a file in the place of the directory c/0",
         [](const fs::path& c) { write_file(c / "0", "x"); }},
        {"a file in the place of the directory c", [](const fs::path& c) { write_file(c, "x"); }},
    };
    for (const auto& [what, make] : cases) {
        SCOPED_TRACE(what);
        const fs::path array = copy("bytes-little", "in.zarr") / "a";
        json metadata = json::parse(read_file(array / "zarr.json"));
        metadata["fill_value"] = 7;
        write_file(array / "zarr.json", metadata.dump());
        fs::remove_all(array / "c");
        make(array / "c");
        EXPECT_EQ(read(open_path("in.zarr"), kWhole).values<double>(), std::vector<double>(6, 7.0));
    }
}
#endif

#ifdef __linux__
TEST_P(TensorstoreProvider, ASessionDecodesOnAsManyThreadsAsItsConcurrency) {
    // 128 chunks of 1 MiB, whose decoding takes longer than reading their files.
    constexpr std::uint64_t kChunks = 128, kChunk = std::uint64_t{1} << 20;
    std::vector<std::uint8_t> values(kChunks * kChunk);
    for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = static_cast<std::uint8_t>((i * 2654435761u) >> 28);
    }
    const Writer writer = writer_with({{"dtype", "uint8"},
                                       {"shape", {kChunks, kChunk}},
                                       {"chunks", {1, kChunk}},
                                       {"compression", {{"name", "gzip"}, {"level", 1}}}});
    write(writer, kWhole, View(PRAENORA_DTYPE_UINT8, values.data(), {kChunks, kChunk}));
    const json reference = commit(writer);
    const auto most_running = [&](int concurrency) {
        const Call opened =
            calls_.open_session(session_, step_.create(), json{{"concurrency", concurrency}});
        EXPECT_TRUE(opened.ok()) << opened;
        const Reader reader = open(reference);
        std::atomic<bool> stop{false};
        std::size_t most = 0;
        std::thread sampler([&] {
            while (!stop) {
                most = std::max(most, running_threads());
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        EXPECT_EQ(read(reader, kWhole).values<std::uint8_t>(), values);
        stop = true;
        sampler.join();
        return most;
    };
    // One that decodes, one that reads files, and the test's.
    EXPECT_LE(most_running(1), 3u);
    EXPECT_GE(most_running(6), 5u);
}
#endif

INSTANTIATE_TEST_SUITE_P(Tensorstore, TensorstoreProvider,
                         ::testing::Values(ArrayStoreCase{"Zarr",
                                                          PRAENORA_TEST_TENSORSTORE_MANIFEST}),
                         array_store_case_name);

} // namespace praenora::test
