// The service praenora.array-store@0 over an engine that a test scripts
// (src/providers/common/array_store/service.hpp and engine.hpp): what the engine is given, and
// what a module sees of an engine that fails, is slow or keeps memory. What every provider does
// is checked through a real one (tests/contract/array_store_service_checks.hpp).
#include "array_store/service.hpp"

#include "array_store_client.hpp"
#include "directory_checks.hpp"

#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace as = praenora::detail::array_store;
namespace client = praenora::test::array_store;
using client::Array;
using client::Call;
using client::Client;
using client::Extents;
using client::Host;
using client::json;
using client::Reader;
using client::Session;
using client::Sink;
using client::Step;
using client::View;
using client::Writer;

// What a test makes the engine do, and what the engine saw.
struct Script {
    std::function<void(const as::Region&, const as::TargetView&, const praenora_host_api*)> read =
        [](const auto&, const auto&, const auto*) {};
    std::function<void(const Extents&, const as::SourceView&)> write = [](const auto&,
                                                                          const auto&) {};
    std::function<void()> open = [] {}, open_session = [] {};

    std::vector<as::StoredArray> opened;
    std::vector<as::EngineSession::Access> accesses; // of `opened`
    std::vector<unsigned> concurrency;
    std::atomic<int> sessions{0}, arrays{0}; // alive
};

class ScriptedArray final : public as::EngineArray {
public:
    explicit ScriptedArray(Script& script) : script_(script) { ++script_.arrays; }
    ~ScriptedArray() override { --script_.arrays; }

    void read(const as::Region& region, const as::TargetView& target,
              const praenora_host_api* host) override {
        script_.read(region, target, host);
    }
    void write(const Extents& origin, const as::SourceView& source) override {
        script_.write(origin, source);
    }

private:
    Script& script_;
};

class ScriptedSession final : public as::EngineSession {
public:
    explicit ScriptedSession(Script& script) : script_(script) { ++script_.sessions; }
    ~ScriptedSession() override { --script_.sessions; }

    std::unique_ptr<as::EngineArray> open(const as::StoredArray& array, Access access) override {
        script_.opened.push_back(array);
        script_.accesses.push_back(access);
        script_.open();
        return std::make_unique<ScriptedArray>(script_);
    }

private:
    Script& script_;
};

class ScriptedEngine final : public as::Engine {
public:
    explicit ScriptedEngine(Script& script) : script_(script) {}
    std::unique_ptr<as::EngineSession> open_session(unsigned concurrency) const override {
        script_.concurrency.push_back(concurrency);
        script_.open_session();
        return std::make_unique<ScriptedSession>(script_);
    }

private:
    Script& script_;
};

class ArrayStoreEngine : public ::testing::Test {
protected:
    void SetUp() override {
        const Call call = calls_.open_session(session_, step_.create());
        ASSERT_TRUE(call.ok()) << call;
    }

    // A writer with an array "a" of the data type and shape given.
    Writer writer_with(const json& array) {
        Writer writer;
        const Call store = calls_.create_store(session_, writer, json{{"name", "s"}});
        EXPECT_TRUE(store.ok()) << store;
        const Call created = calls_.create_array(writer, array);
        EXPECT_TRUE(created.ok()) << created;
        return writer;
    }

    // A reader of a published store with one array.
    Reader reader_of(const json& array) {
        Writer writer = writer_with(array);
        const Call committed = calls_.commit(writer);
        EXPECT_TRUE(committed.ok()) << committed;
        Reader reader;
        const Call opened = calls_.open_store(session_, reader, committed.document());
        EXPECT_TRUE(opened.ok()) << opened;
        return reader;
    }

    // Expects that no text of the error document names a directory of the step.
    void expect_no_directory(const Call& call) const {
        std::vector<std::string> forms = praenora::test::directory_forms({step_.scratch()});
        forms.emplace_back(Step::kMark);
        praenora::test::expect_names_none(call.failure(), forms);
    }

    Script script_;
    as::Service service_{{{"bytes", "crc32c", "sharding_indexed", "zstd"}, {"none", "zstd"}, true},
                         R"({"name":"scripted","version":"1.0.0"})",
                         std::make_unique<ScriptedEngine>(script_)};
    Step step_;
    Client calls_{service_.table()};
    Session session_;
};

const json kBytes10 = {{"name", "a"}, {"dtype", "uint8"}, {"shape", {10}}};

} // namespace

TEST_F(ArrayStoreEngine, TheEngineIsTiedToTheSessionsConcurrency) {
    Session other;
    ASSERT_TRUE(calls_.open_session(other, step_.create(), json{{"concurrency", 3}}).ok());
    EXPECT_EQ(script_.concurrency, (std::vector<unsigned>{8, 3}));
}

TEST_F(ArrayStoreEngine, DescribeSaysWhatItsProviderSaid) {
    const json description = calls_.describe().document();
    EXPECT_EQ(description.at("codecs"), (json{"bytes", "crc32c", "sharding_indexed", "zstd"}));
    EXPECT_EQ(description.at("compressions"), (json{"none", "zstd"}));
    EXPECT_EQ(description.at("sharding"), true);
    EXPECT_EQ(description.at("engine"), (json{{"name", "scripted"}, {"version", "1.0.0"}}));
}

TEST_F(ArrayStoreEngine, TheEngineGetsWhatShapesTheDataAndNoMore) {
    const Writer writer = writer_with({{"name", "a"},
                                       {"dtype", "int16"},
                                       {"shape", {6, 4}},
                                       {"chunks", {4, 2}},
                                       {"dimensions", {"x", "x"}},
                                       {"attributes", {{"units", "mM"}}},
                                       {"fill_value", 258},
                                       {"compression", {{"name", "none"}}}});
    ASSERT_EQ(script_.opened.size(), 1u);
    const as::StoredArray& array = script_.opened.front();
    EXPECT_EQ(array.directory.parent_path().parent_path(), step_.work());
    EXPECT_EQ(array.directory.filename(), "a");
    EXPECT_TRUE(std::filesystem::is_regular_file(array.directory / "zarr.json"));
    EXPECT_EQ(array.dtype, static_cast<std::uint32_t>(PRAENORA_DTYPE_INT16));
    EXPECT_EQ(array.shape, (Extents{6, 4}));
    EXPECT_EQ(array.chunks, (Extents{4, 2}));
    EXPECT_EQ(array.files, (Extents{4, 2}));
    const std::int16_t fill = 258;
    EXPECT_EQ(array.fill, std::string(reinterpret_cast<const char*>(&fill), sizeof fill));
    const json metadata = json::parse(array.metadata);
    EXPECT_EQ(metadata.at("data_type"), "int16");
    EXPECT_FALSE(metadata.contains("attributes")) << metadata;
    EXPECT_FALSE(metadata.contains("dimension_names")) << metadata;
}

TEST_F(ArrayStoreEngine, TheEngineLearnsHowAnArrayIsUsed) {
    using Access = as::EngineSession::Access;
    const Reader reader = reader_of(kBytes10);
    EXPECT_EQ(script_.accesses, std::vector<Access>{Access::write});
    // The array is opened when it is read, and the engine polls the host of that call.
    Host host;
    const praenora_host_api* polled = nullptr;
    script_.read = [&](const as::Region& region, const auto&, const praenora_host_api* given) {
        polled = given;
        EXPECT_EQ(region.origin, Extents{2});
        EXPECT_EQ(region.shape, Extents{3});
    };
    Array array;
    const Call call = calls_.with(host).read(
        reader, array, json{{"array", "a"}, {"origin", {2}}, {"shape", {3}}});
    ASSERT_TRUE(call.ok()) << call;
    EXPECT_EQ(polled, host.api());
    EXPECT_EQ(script_.accesses, (std::vector<Access>{Access::write, Access::read}));
}

TEST_F(ArrayStoreEngine, TheEngineGetsPlainDirectories) {
    // An engine need not know '.', '..' and separators that follow each other. A link is followed
    // before the '..' behind it, as POSIX systems do; Windows removes both names first.
    namespace fs = std::filesystem;
    const Writer writer = writer_with(kBytes10);
    const fs::path staging = script_.opened.front().directory.parent_path();
    fs::create_directories(step_.base() / "data");
    fs::create_directories(step_.base() / "elsewhere/deep");
    fs::copy(staging, step_.base() / "elsewhere/in.zarr", fs::copy_options::recursive);
    const fs::path base = fs::canonical(step_.base());
    // Name by name: Windows keeps a '/' within one, and the directories are compared as they are.
    const fs::path array_directory = fs::path("elsewhere") / "in.zarr" / "a";
#ifndef _WIN32
    fs::create_directory_symlink(step_.base() / "elsewhere/deep", step_.base() / "link");
#endif
    for (const auto& [path, expected] : std::vector<std::pair<std::string, fs::path>>{
             {"data/../elsewhere//./in.zarr", base / array_directory},
#ifndef _WIN32
             {"link/../in.zarr", base / array_directory},
#endif
             {step_.base().u8string() + "//elsewhere/in.zarr/", step_.base() / array_directory},
         }) {
        Reader reader;
        const Call opened = calls_.open_path(session_, reader, json{{"path", path}});
        ASSERT_TRUE(opened.ok()) << opened;
        Array array;
        const Call call = calls_.read(reader, array, json{{"array", "a"}});
        ASSERT_TRUE(call.ok()) << call;
        EXPECT_EQ(script_.opened.back().directory.native(), expected.native()) << path;
    }
    // The step's own directory too.
    json create = step_.create();
    const std::string root = step_.base().u8string() + "/../work";
    create["directories"]["work_root"] = root;
    create["directories"]["work"] = root + "//analysis";
    Session session;
    ASSERT_TRUE(calls_.open_session(session, create).ok());
    Writer other;
    ASSERT_TRUE(calls_.create_store(session, other, json{{"name", "t"}}).ok());
    ASSERT_TRUE(calls_.create_array(other, kBytes10).ok());
    EXPECT_EQ(script_.opened.back().directory.native(),
              (fs::canonical(step_.work()) / ".t.staging-0" / "a").native());
}

TEST_F(ArrayStoreEngine, ALargeWriteGoesInPiecesWithAPollBeforeEach) {
    // 3 GiB of one byte, which a stride of 0 repeats, over chunks of 96 MiB: one in each piece.
    const std::uint64_t chunk = 96u << 20, size = 32 * chunk;
    const Writer writer = writer_with(
        {{"name", "a"}, {"dtype", "uint8"}, {"shape", {size}}, {"chunks", {chunk}}});
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pieces; // where, how much
    const char* data = nullptr;
    script_.write = [&](const Extents& origin, const as::SourceView& source) {
        pieces.emplace_back(origin.at(0), source.shape.at(0));
        data = source.data;
    };
    const std::uint8_t one = 1;
    const View view(PRAENORA_DTYPE_UINT8, &one, {size - 10}, {0});
    Host host;
    const Call call = calls_.with(host).write(
        writer, json{{"array", "a"}, {"origin", {5}}}, view.get());
    ASSERT_TRUE(call.ok()) << call;
    ASSERT_EQ(pieces.size(), 32u);
    EXPECT_EQ(pieces.front(), std::make_pair(std::uint64_t{5}, chunk - 5));
    EXPECT_EQ(pieces[1], std::make_pair(chunk, chunk));
    EXPECT_EQ(pieces.back(), std::make_pair(31 * chunk, chunk - 5));
    EXPECT_EQ(data, reinterpret_cast<const char*>(&one));
    EXPECT_GE(host.polls(), 32);
}

TEST_F(ArrayStoreEngine, AWriteOfManySmallFilesGoesInPiecesToo) {
    const Writer writer =
        writer_with({{"name", "a"}, {"dtype", "uint8"}, {"shape", {1000}}, {"chunks", {1}}});
    std::vector<std::uint64_t> pieces;
    script_.write = [&](const Extents&, const as::SourceView& source) {
        pieces.push_back(source.shape.at(0));
    };
    const std::uint8_t one = 1;
    const View view(PRAENORA_DTYPE_UINT8, &one, {1000}, {0});
    Host host;
    const Call call = calls_.with(host).write(writer, json{{"array", "a"}}, view.get());
    ASSERT_TRUE(call.ok()) << call;
    EXPECT_EQ(pieces, (std::vector<std::uint64_t>{256, 256, 256, 232}));
    EXPECT_GE(host.polls(), 4);
}

TEST_F(ArrayStoreEngine, ALargeReadGoesInPiecesWithAPollBeforeEach) {
    // Two rows of three chunks of 60 MiB, two of them in a piece; the region leaves out the first
    // ten elements of each row. The engine marks where each piece begins.
    const std::uint64_t chunk = 60u << 20, row = 3 * chunk - 10;
    const Reader reader = reader_of({{"name", "a"},
                                     {"dtype", "uint8"},
                                     {"shape", {2, 3 * chunk}},
                                     {"chunks", {1, chunk}}});
    std::vector<std::pair<Extents, Extents>> pieces;
    script_.read = [&](const as::Region& region, const as::TargetView& target, const auto*) {
        pieces.emplace_back(region.origin, region.shape);
        EXPECT_EQ(target.strides, (std::vector<std::int64_t>{static_cast<std::int64_t>(row), 1}));
        *target.data = static_cast<char>(pieces.size());
    };
    Host host;
    Array array;
    const Call call = calls_.with(host).read(
        reader, array, json{{"array", "a"}, {"origin", {0, 10}}});
    ASSERT_TRUE(call.ok()) << call;
    EXPECT_EQ(pieces, (std::vector<std::pair<Extents, Extents>>{{{0, 10}, {1, 2 * chunk - 10}},
                                                                {{0, 2 * chunk}, {1, chunk}},
                                                                {{1, 10}, {1, 2 * chunk - 10}},
                                                                {{1, 2 * chunk}, {1, chunk}}}));
    const char* const data = static_cast<const char*>(array.view.data);
    EXPECT_EQ(data[0], 1);
    EXPECT_EQ(data[2 * chunk - 10], 2);
    EXPECT_EQ(data[row], 3);
    EXPECT_EQ(data[row + 2 * chunk - 10], 4);
    EXPECT_GE(host.polls(), 4);
}

TEST_F(ArrayStoreEngine, ACancelledReadStopsAfterThePieceInProgress) {
    const Reader reader = reader_of(
        {{"name", "a"}, {"dtype", "uint8"}, {"shape", {10000}}, {"chunks", {1}}});
    Host host;
    int pieces = 0;
    script_.read = [&](const auto&, const auto&, const auto*) {
        if (++pieces == 3) {
            host.cancel_after(0);
        }
    };
    Array array;
    const Call call = calls_.with(host).read(reader, array, json{{"array", "a"}});
    EXPECT_EQ(call.status, PRAENORA_STATUS_CANCELLED) << call;
    EXPECT_FALSE(call.details().contains("engine_error")) << call;
    EXPECT_EQ(array.buffer, nullptr);
    EXPECT_EQ(pieces, 3);
}

TEST_F(ArrayStoreEngine, AShardIsWrittenAsAWhole) {
    // Two chunks and more would go into a piece, but a shard and a third of the next one do not.
    const std::uint64_t chunk = 32u << 20, shard = 3 * chunk;
    const Writer writer = writer_with({{"name", "a"},
                                       {"dtype", "uint8"},
                                       {"shape", {2 * shard + chunk}},
                                       {"chunks", {chunk}},
                                       {"shards", {shard}}});
    EXPECT_EQ(script_.opened.front().chunks, Extents{chunk});
    EXPECT_EQ(script_.opened.front().files, Extents{shard});
    std::vector<std::uint64_t> pieces;
    script_.write = [&](const Extents&, const as::SourceView& source) {
        pieces.push_back(source.shape.at(0));
    };
    const std::uint8_t one = 1;
    const View view(PRAENORA_DTYPE_UINT8, &one, {2 * shard + chunk}, {0});
    ASSERT_TRUE(calls_.write(writer, json{{"array", "a"}}, view.get()).ok());
    EXPECT_EQ(pieces, (std::vector<std::uint64_t>{shard, shard, chunk}));
}

TEST_F(ArrayStoreEngine, TheLimitOfChunksCountsThoseInShards) {
    const std::uint64_t most = PRAENORA_ARRAY_STORE_MAX_CHUNKS;
    const json array = {{"name", "a"},
                        {"dtype", "uint8"},
                        {"shape", {2 * most}},
                        {"chunks", {1}},
                        {"shards", {most}}};
    const std::uint8_t one = 1;
    const View whole(PRAENORA_DTYPE_UINT8, &one, {most}, {0});
    const View more(PRAENORA_DTYPE_UINT8, &one, {most + 1}, {0});
    const Writer writer = writer_with(array);
    EXPECT_TRUE(calls_.write(writer, json{{"array", "a"}}, whole.get()).ok());
    const Call failed = calls_.write(writer, json{{"array", "a"}}, more.get());
    EXPECT_EQ(failed.status, PRAENORA_STATUS_RESOURCE_EXHAUSTED) << failed;
    EXPECT_EQ(failed.details().value("limit", ""), "chunks");
    EXPECT_EQ(failed.details().value("size", std::uint64_t{0}), most + 1);

    const Reader reader = reader_of(array);
    Array target;
    EXPECT_TRUE(calls_.read(reader, target, json{{"array", "a"}, {"shape", {most}}}).ok());
    EXPECT_EQ(calls_.read(reader, target, json{{"array", "a"}, {"shape", {most + 1}}}).status,
              PRAENORA_STATUS_RESOURCE_EXHAUSTED);
}

TEST_F(ArrayStoreEngine, APieceOfAStridedViewStartsAtItsElement) {
    // Two rows of three chunks: every piece is a row, read backwards from the module's memory.
    const std::uint64_t chunk = 60u << 20;
    const Writer writer = writer_with({{"name", "a"},
                                       {"dtype", "uint8"},
                                       {"shape", {2, 2 * chunk}},
                                       {"chunks", {1, chunk}}});
    std::vector<std::ptrdiff_t> starts;
    std::vector<char> rows(2);
    script_.write = [&](const Extents& origin, const as::SourceView& source) {
        starts.push_back(source.data - rows.data());
        EXPECT_EQ(source.strides, (std::vector<std::int64_t>{-1, 0}));
        EXPECT_EQ(source.shape, (Extents{1, 2 * chunk}));
        EXPECT_EQ(origin, (Extents{starts.size() - 1, 0}));
    };
    const View view(PRAENORA_DTYPE_UINT8, &rows[1], {2, 2 * chunk}, {-1, 0});
    ASSERT_TRUE(calls_.write(writer, json{{"array", "a"}}, view.get()).ok());
    EXPECT_EQ(starts, (std::vector<std::ptrdiff_t>{1, 0}));
}

TEST_F(ArrayStoreEngine, ACancelledWriteStopsAfterThePieceInProgress) {
    const std::uint64_t chunk = 96u << 20;
    const Writer writer = writer_with(
        {{"name", "a"}, {"dtype", "uint8"}, {"shape", {8 * chunk}}, {"chunks", {chunk}}});
    Host host;
    int pieces = 0;
    script_.write = [&](const Extents&, const as::SourceView&) {
        if (++pieces == 3) {
            host.cancel_after(0);
        }
    };
    const std::uint8_t one = 1;
    const View view(PRAENORA_DTYPE_UINT8, &one, {8 * chunk}, {0});
    const Call call = calls_.with(host).write(writer, json{{"array", "a"}}, view.get());
    EXPECT_EQ(call.status, PRAENORA_STATUS_CANCELLED) << call;
    EXPECT_EQ(pieces, 3);
    EXPECT_EQ(calls_.commit(writer).detail("reason"), "spoiled");
}

TEST_F(ArrayStoreEngine, AnEnginesFailureNamesTheStoreAndNoDirectory) {
    const Writer writer = writer_with(kBytes10);
    script_.write = [&](const Extents&, const as::SourceView&) {
        const std::filesystem::path chunk = script_.opened.at(0).directory / "c" / "0";
        throw as::EngineFailure{PRAENORA_STATUS_IO_ERROR, "cannot write a chunk",
                                "write \"" + chunk.u8string() + "\": disk full \xFF"};
    };
    const std::vector<std::uint8_t> values(10);
    const View view(PRAENORA_DTYPE_UINT8, values.data(), {10});
    const Call call = calls_.write(writer, json{{"array", "a"}}, view.get());
    EXPECT_EQ(call.status, PRAENORA_STATUS_IO_ERROR);
    EXPECT_EQ(call.failure().at("message"), "praenora.array-store: cannot write a chunk");
    const std::string slash(1, static_cast<char>(std::filesystem::path::preferred_separator));
    EXPECT_EQ(call.details(),
              (json{{"service", "praenora.array-store"},
                    {"store", "s"},
                    {"array", "a"},
                    {"engine_error", "write \"s" + slash + "a" + slash + "c" + slash +
                                         "0\": disk full \xEF\xBF\xBD"}}));
    // The failed call spoiled the writer, and closing it removes the store.
    EXPECT_EQ(calls_.create_array(writer, json{{"name", "b"}}).detail("reason"), "spoiled");
    EXPECT_EQ(step_.listing().size(), 1u);
}

TEST_F(ArrayStoreEngine, WhateverAnEngineThrowsIsAStatus) {
    const Reader reader = reader_of(kBytes10);
    const std::string chunk = (step_.work() / "s" / "a").generic_u8string();
    const struct {
        std::function<void()> raise;
        praenora_status status;
        const char* message;
        json engine_error; // null for none
    } cases[] = {
        {[] { throw std::bad_alloc(); }, PRAENORA_STATUS_RESOURCE_EXHAUSTED, "out of memory",
         nullptr},
        {[&] { throw std::runtime_error("odd: " + chunk); }, PRAENORA_STATUS_INTERNAL,
         "the engine failed", "odd: analysis/s/a"},
        {[] { throw 7; }, PRAENORA_STATUS_INTERNAL, "the engine failed", "an unknown exception"},
        {[&] {
             throw as::EngineFailure{PRAENORA_STATUS_DATA_INVALID, "bad chunk", "in " + chunk};
         },
         PRAENORA_STATUS_DATA_INVALID, "bad chunk", "in analysis/s/a"},
        // An engine that has no text of its own.
        {[] { throw as::EngineFailure{PRAENORA_STATUS_IO_ERROR, "no such path", ""}; },
         PRAENORA_STATUS_IO_ERROR, "no such path", "no such path"},
        // One that fails and says that it did not.
        {[] { throw as::EngineFailure{PRAENORA_STATUS_OK, "fine", "odd"}; },
         PRAENORA_STATUS_INTERNAL, "fine", "odd"},
    };
    for (const auto& c : cases) {
        for (const bool while_opening : {true, false}) {
            script_.open = while_opening ? c.raise : [] {};
            script_.read = [&](const auto&, const auto&, const auto*) { c.raise(); };
            Array array;
            const Call call = calls_.read(reader, array, json{{"array", "a"}});
            EXPECT_EQ(call.status, c.status) << call;
            json details = {
                {"service", "praenora.array-store"}, {"store", "analysis/s"}, {"array", "a"}};
            if (!c.engine_error.is_null()) {
                details["engine_error"] = c.engine_error;
            }
            EXPECT_EQ(call.failure(),
                      (json{{"code", c.status},
                            {"message", std::string("praenora.array-store: ") + c.message},
                            {"details", details}}));
            EXPECT_EQ(array.buffer, nullptr);
            EXPECT_EQ(array.view.data, nullptr);
        }
    }
    // The text of a failure of std::filesystem differs from library to library, and on Windows its
    // paths are not UTF-8: the service writes one of its own.
    const std::error_code denied = std::make_error_code(std::errc::permission_denied);
    script_.read = [&](const auto&, const auto&, const auto*) {
        throw std::filesystem::filesystem_error("stat", step_.work() / "s", denied);
    };
    script_.open = [] {};
    Array array;
    const Call call = calls_.read(reader, array, json{{"array", "a"}});
    EXPECT_EQ(call.status, PRAENORA_STATUS_IO_ERROR) << call;
    EXPECT_EQ(call.detail("engine_error"), denied.message() + ": analysis/s") << call;
    expect_no_directory(call);
}

TEST_F(ArrayStoreEngine, AnEngineMayFailToOpenASession) {
    const struct {
        std::function<void()> raise;
        praenora_status status;
        const char* engine_error;
    } cases[] = {
        {[] { throw as::EngineFailure{PRAENORA_STATUS_IO_ERROR, "no thread pool", "text"}; },
         PRAENORA_STATUS_IO_ERROR, "text"},
        {[] { throw std::runtime_error("odd"); }, PRAENORA_STATUS_INTERNAL, "odd"},
        {[] { throw std::bad_alloc(); }, PRAENORA_STATUS_RESOURCE_EXHAUSTED, ""},
    };
    for (const auto& c : cases) {
        script_.open_session = c.raise;
        Session session;
        const Call call = calls_.open_session(session, step_.create());
        EXPECT_EQ(call.status, c.status) << call;
        EXPECT_EQ(call.detail("engine_error"), c.engine_error) << call;
        EXPECT_FALSE(call.details().contains("store")) << call;
        EXPECT_EQ(session, nullptr);
    }
}

TEST_F(ArrayStoreEngine, ACancelledReadLeavesTheEngineItsMemory) {
    const Reader reader = reader_of(kBytes10);
    std::thread late;
    std::atomic<bool> returned{false};
    script_.read = [&](const as::Region&, const as::TargetView& target, const auto*) {
        late = std::thread([memory = target.data, &returned] {
            while (!returned) {
                std::this_thread::yield();
            }
            std::memset(memory.get(), 7, 10); // freed memory for a sanitizer otherwise
        });
        throw as::EngineFailure{PRAENORA_STATUS_CANCELLED, "the call was cancelled", ""};
    };
    Array array;
    const Call call = calls_.read(reader, array, json{{"array", "a"}});
    returned = true;
    late.join();
    EXPECT_EQ(call.status, PRAENORA_STATUS_CANCELLED);
    EXPECT_EQ(array.buffer, nullptr);
}

TEST_F(ArrayStoreEngine, TheEngineIsAskedForElementsOnly) {
    int reads = 0, writes = 0;
    script_.read = [&](const auto&, const auto&, const auto*) { ++reads; };
    script_.write = [&](const auto&, const auto&) { ++writes; };
    const json empty = {{"name", "a"}, {"dtype", "float64"}, {"shape", {4, 0}}};
    {
        const Writer writer = writer_with(empty);
        const View view(PRAENORA_DTYPE_FLOAT64, nullptr, {4, 0});
        EXPECT_TRUE(calls_.write(writer, json{{"array", "a"}}, view.get()).ok());
    }
    const Reader reader = reader_of(empty);
    Array array;
    const Call call = calls_.read(reader, array, json{{"array", "a"}});
    ASSERT_TRUE(call.ok()) << call;
    EXPECT_EQ(array.shape(), (Extents{4, 0}));
    EXPECT_NE(array.view.data, nullptr);
    EXPECT_EQ(reads + writes, 0);
}

TEST_F(ArrayStoreEngine, WhatExceedsALimitDoesNotReachTheEngine) {
    const Reader reader = reader_of({{"name", "a"},
                                     {"dtype", "float32"},
                                     {"shape", {std::uint64_t{1} << 40, 8}},
                                     {"chunks", {1, 8}}});
    const std::size_t opened = script_.opened.size();
    Array array;
    const Call whole = calls_.read(reader, array, json{{"array", "a"}});
    EXPECT_EQ(whole.status, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(whole.details(), (json{{"service", "praenora.array-store"},
                                     {"store", "analysis/s"},
                                     {"array", "a"},
                                     {"limit", "buffer"},
                                     {"size", std::uint64_t{1} << 45},
                                     {"maximum", std::uint64_t{8} << 30}}));
    const Call many = calls_.read(
        reader, array, json{{"array", "a"}, {"shape", {(std::uint64_t{1} << 20) + 1, 1}}});
    EXPECT_EQ(many.status, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(many.detail("limit"), "chunks");
    EXPECT_EQ(many.details().value("size", 0), (1 << 20) + 1);
    EXPECT_EQ(many.details().value("maximum", 0), 1 << 20);
    EXPECT_EQ(script_.opened.size(), opened);
}

TEST_F(ArrayStoreEngine, CommitClosesTheArraysBeforeItReadsTheirFiles) {
    const Writer writer = writer_with(kBytes10);
    ASSERT_EQ(script_.arrays, 1);
    std::vector<int> alive; // at each poll: when it has its turn, and while it computes the digest
    Host host;
    host.on_poll([&] { alive.push_back(script_.arrays); });
    ASSERT_TRUE(calls_.with(host).commit(writer).ok());
    ASSERT_GE(alive.size(), 2u);
    EXPECT_EQ(std::vector<int>(alive.begin() + 1, alive.end()),
              std::vector<int>(alive.size() - 1, 0));
}

TEST_F(ArrayStoreEngine, ReleaseFreesTheMemoryOfABuffer) {
    const Reader reader = reader_of(kBytes10);
    std::weak_ptr<char> memory;
    script_.read = [&](const auto&, const as::TargetView& target, const auto*) {
        memory = target.data;
    };
    Array array;
    ASSERT_TRUE(calls_.read(reader, array, json{{"array", "a"}}).ok());
    EXPECT_FALSE(memory.expired());
    array.buffer.reset();
    EXPECT_TRUE(memory.expired());
}

TEST_F(ArrayStoreEngine, ADigestLeavesTheThreadsThatItDoesNotNeed) {
    // Two files, one of them of 1 GiB, take two of the session's three threads; a store of one file
    // is published with the third in the meantime.
    Session session;
    ASSERT_TRUE(calls_.open_session(session, step_.create(), json{{"concurrency", 3}}).ok());
    Writer large, small;
    ASSERT_TRUE(calls_.create_store(session, large, json{{"name", "large"}}).ok());
    ASSERT_TRUE(calls_.create_store(session, small, json{{"name", "small"}}).ok());
    const std::filesystem::path zeros = step_.work() / ".large.staging-0" / "zeros";
    std::ofstream(zeros).close();
    std::filesystem::resize_file(zeros, std::uint64_t{1} << 30);
    Host host;
    Call cancelled;
    std::thread hashing([&] { cancelled = calls_.with(host).commit(large); });
    for (int i = 0; i < 10000 && host.polls() < 12; ++i) { // it waits for its threads by then
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const Call committed = calls_.commit(small);
    host.cancel_after(0);
    hashing.join();
    EXPECT_TRUE(committed.ok()) << committed;
    EXPECT_EQ(cancelled.status, PRAENORA_STATUS_CANCELLED) << "it ended before the other began";
}

TEST_F(ArrayStoreEngine, AReaderAndAWriterKeepTheSessionsResources) {
    Reader reader = reader_of(kBytes10);
    Writer writer;
    ASSERT_TRUE(calls_.create_store(session_, writer, json{{"name", "t"}}).ok());
    session_.reset();
    EXPECT_EQ(script_.sessions, 1);
    Array array;
    EXPECT_TRUE(calls_.read(reader, array, json{{"array", "a"}}).ok());
    reader.reset();
    EXPECT_EQ(script_.sessions, 1);
    EXPECT_TRUE(calls_.create_array(writer, kBytes10).ok());
    writer.reset();
    EXPECT_EQ(script_.sessions, 0);
    EXPECT_EQ(script_.arrays, 0);
}
