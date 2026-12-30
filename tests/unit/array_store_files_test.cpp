// The files of a store as every provider of praenora.array-store@0 reads, publishes and digests
// them (src/providers/common/array_store/store.hpp, digest.hpp and cancel.hpp;
// docs/specs/array-store-service.md).
#include "array_store/cancel.hpp"
#include "array_store/digest.hpp"
#include "array_store/documents.hpp"
#include "array_store/failure.hpp"
#include "array_store/metadata.hpp"
#include "array_store/store.hpp"

#include "temp_dir.hpp"
#include "test_support.hpp"

#include <praenora/sdk/abi.h>
#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>

#include <atomic>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <variant>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {

namespace fs = std::filesystem;
namespace store = praenora::detail::array_store;
using praenora::test::ScratchDir;
using store::Failure;
using store::json;
using store::Poll;

const store::Capabilities kPlain{{"bytes"}, {"none"}, false};

// The value pinned for tests/fixtures/python-digest, whose rules a store's digest has
// (docs/specs/python-service.md#the-directory-digest).
constexpr const char* kPinnedFixtureDigest =
    "6abd23f2aa8ccc218a422d41e7e218a08fa00ba40e42455d3895446393056a85";
constexpr const char* kDigestOfNoFiles =
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

const Poll kNoHost{nullptr};

// A host that asks its call to stop from the poll number `after` + 1 on, and counts the polls.
struct StoppingHost {
    explicit StoppingHost(int after) : polls_left(after) {
        api.struct_size = static_cast<std::uint32_t>(sizeof api);
        api.context = this;
        api.cancel_requested = [](void* context) -> std::int32_t {
            return static_cast<StoppingHost*>(context)->polls_left-- <= 0 ? 1 : 0;
        };
    }
    std::atomic<int> polls_left;
    praenora_host_api api{};
};

// The polls that a call makes when nobody asks it to stop.
int polls_of(const std::function<void(const Poll&)>& call) {
    constexpr int kMany = 1 << 30;
    StoppingHost host(kMany);
    call(Poll(&host.api));
    return kMany - host.polls_left;
}

// Takes every permission from a file or directory for a scope. enforced() is false where that has
// no effect: for the superuser, and on Windows.
class Locked {
public:
    explicit Locked(const fs::path& path, fs::perms left = fs::perms::none)
        : restore_(path, fs::perms::owner_all) {
        fs::permissions(path, left);
        std::error_code ec;
        enforced_ = fs::is_directory(path, ec)
                        ? (static_cast<void>(fs::directory_iterator(path, ec)), !!ec)
                        : !std::ifstream(path, std::ios::binary).is_open();
    }
    bool enforced() const noexcept { return enforced_; }

private:
    praenora::test::RestorePermissions restore_;
    bool enforced_ = false;
};

void write_file(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

const std::string kGroup = R"({"zarr_format":3,"node_type":"group","attributes":{"title":"t"}})";
const std::string kArray =
    R"({"zarr_format":3,"node_type":"array","shape":[2],"data_type":"int8","fill_value":0,
        "chunk_grid":{"name":"regular","configuration":{"chunk_shape":[2]}},
        "chunk_key_encoding":{"name":"default"},"codecs":["bytes"]})";

Failure failure_of(const std::function<void()>& call) {
    try {
        call();
    } catch (const Failure& failure) {
        return failure;
    }
    ADD_FAILURE() << "the call succeeded";
    return Failure{PRAENORA_STATUS_OK, "", json::object()};
}

Failure read_failure(const fs::path& directory) {
    return failure_of([&] { store::read_store(directory, kPlain, kNoHost); });
}

std::string digest_of(const fs::path& directory, unsigned threads = 2) {
    store::Slots slots(threads);
    return store::store_digest(directory, slots, kNoHost);
}

} // namespace

TEST(ArrayStoreFiles, AStoreIsRead) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a.zarr";
    write_file(root / "zarr.json", kGroup);
    write_file(root / "x" / "zarr.json", kArray);
    write_file(root / fs::u8path("\xC3\xA4 b") / "zarr.json", kArray);
    // Left out: a group, a directory without metadata, one of Zarr v2, reserved names, a file.
    write_file(root / "group" / "zarr.json", kGroup);
    write_file(root / "none" / "c" / "0", "x");
    write_file(root / "old" / ".zarray", "{}");
    write_file(root / ".x.staging-0" / "zarr.json", kArray);
    write_file(root / "__x" / "zarr.json", kArray);
    write_file(root / "readme.txt", "x");
    // Unreadable, each for a reason of its own, and no reason for the store not to open.
    write_file(root / "nan" / "zarr.json", R"({"attributes":{"x":NaN}})");
    write_file(root / "text" / "zarr.json",
               R"({"zarr_format":3,"node_type":"array","shape":[1],"data_type":"string"})");
    write_file(root / "deep" / "zarr.json",
               "{\"attributes\":" + std::string(100000, '[') + std::string(100000, ']') + "}");

    const store::StoreMetadata metadata = store::read_store(root, kPlain, kNoHost);
    EXPECT_EQ(metadata.attributes, (json{{"title", "t"}}));
    std::vector<std::string> names;
    for (const auto& [name, entry] : metadata.arrays) {
        names.push_back(name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"deep", "nan", "text", "x", "\xC3\xA4 b"}));
    EXPECT_TRUE(std::holds_alternative<store::ArrayMetadata>(metadata.arrays.at("x")));
    const auto unreadable = [&](const std::string& name) {
        return std::get<Failure>(metadata.arrays.at(name));
    };
    EXPECT_EQ(unreadable("nan").code, PRAENORA_STATUS_DATA_INVALID);
    EXPECT_EQ(unreadable("nan").details.at("reason"), "metadata");
    EXPECT_EQ(unreadable("deep").code, PRAENORA_STATUS_DATA_INVALID);
    EXPECT_EQ(unreadable("text").code, PRAENORA_STATUS_UNSUPPORTED);
    EXPECT_EQ(unreadable("text").details.at("reason"), "dtype");
    const json info = store::info_document(metadata);
    EXPECT_EQ(info.at("arrays").at("text"), (json{{"unreadable", unreadable("text").message}}));
    EXPECT_EQ(info.at("arrays").at("x").dump(),
              R"({"attributes":{},"chunks":[2],"dimensions":null,"dtype":"int8","shape":[2],)"
              R"("shards":null})");
}

TEST(ArrayStoreFiles, WhatIsNoStoreIsRefused) {
    const ScratchDir scratch;
    EXPECT_EQ(read_failure(scratch.path() / "missing").code, PRAENORA_STATUS_NOT_FOUND);
    const auto refused = [&](const char* name, const char* file, const std::string& text,
                             praenora_status code, const std::string& reason) {
        SCOPED_TRACE(name);
        write_file(scratch.path() / name / file, text);
        const Failure failure = read_failure(scratch.path() / name);
        EXPECT_EQ(failure.code, code) << failure.message;
        EXPECT_EQ(failure.details.value("reason", ""), reason);
        // The message does not say where the run's files are.
        EXPECT_EQ(failure.message.find(scratch.path().u8string()), std::string::npos);
    };
    refused("empty", "x", "x", PRAENORA_STATUS_DATA_INVALID, "metadata");
    refused("v2-group", ".zgroup", "{}", PRAENORA_STATUS_UNSUPPORTED, "zarr-format");
    refused("v2-array", ".zarray", "{}", PRAENORA_STATUS_UNSUPPORTED, "zarr-format");
    refused("v2-store", ".zmetadata", "{}", PRAENORA_STATUS_UNSUPPORTED, "zarr-format");
    refused("array", "zarr.json", kArray, PRAENORA_STATUS_DATA_INVALID, "metadata");
    refused("broken", "zarr.json", "{", PRAENORA_STATUS_DATA_INVALID, "metadata");
    write_file(scratch.path() / "file", "x");
    EXPECT_EQ(read_failure(scratch.path() / "file").code, PRAENORA_STATUS_DATA_INVALID);
}

TEST(ArrayStoreFiles, TheMetadataOfAStoreIsLimited) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    // Two arrays that are within the limit alone.
    const std::string large = "{\"attributes\":{\"x\":\"" + std::string(9u << 20, 'x') + "\"}}";
    write_file(root / "x" / "zarr.json", large);
    EXPECT_NO_THROW(store::read_store(root, kPlain, kNoHost));
    write_file(root / "y" / "zarr.json", large);
    const Failure failure = read_failure(root);
    EXPECT_EQ(failure.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(failure.details.at("limit"), "metadata");
    EXPECT_EQ(failure.details.at("maximum"), PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE);
}

TEST(ArrayStoreFiles, TheMetadataMayReachItsLimit) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    const std::string head = "{\"attributes\":{\"x\":\"", tail = "\"}}";
    const std::size_t rest = PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE - kGroup.size() -
                             head.size() - tail.size();
    write_file(root / "x" / "zarr.json", head + std::string(rest, 'x') + tail);
    EXPECT_NO_THROW(store::read_store(root, kPlain, kNoHost));
    write_file(root / "x" / "zarr.json", head + std::string(rest + 1, 'x') + tail);
    EXPECT_EQ(read_failure(root).details.value("limit", ""), "metadata");
}

TEST(ArrayStoreFiles, WhatCannotBeReadIsAnError) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    write_file(root / "x" / "zarr.json", kArray);
    const auto io_error = [&](const std::string& array) {
        const Failure failure = read_failure(root);
        EXPECT_EQ(failure.code, PRAENORA_STATUS_IO_ERROR) << failure.message;
        EXPECT_EQ(failure.details.value("array", ""), array);
        EXPECT_EQ(failure.message.find(scratch.path().u8string()), std::string::npos);
    };
    // Something else has the name of a metadata file.
    fs::create_directories(root / "y" / "zarr.json");
    io_error("y");
    fs::remove_all(root / "y");
#ifndef _WIN32
    // Opening this one would wait for somebody who writes to it.
    fs::create_directories(root / "z");
    ASSERT_EQ(::mkfifo((root / "z" / "zarr.json").c_str(), 0600), 0);
    io_error("z");
    fs::remove_all(root / "z");
#endif
    EXPECT_NO_THROW(store::read_store(root, kPlain, kNoHost));

    if (const Locked locked(root / "x" / "zarr.json"); locked.enforced()) {
        io_error("x");
    }
    if (const Locked locked(root / "zarr.json"); locked.enforced()) {
        io_error("");
    }
    // Its files can be opened, but not listed.
    if (const Locked locked(root, fs::perms::owner_exec); locked.enforced()) {
        io_error("");
    }
    if (const Locked locked(scratch.path()); locked.enforced()) {
        io_error("");
    }
}

TEST(ArrayStoreFiles, LinksAreFollowed) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    write_file(scratch.path() / "elsewhere" / "zarr.json", kArray);
    std::error_code ec;
    fs::create_directory_symlink(scratch.path() / "elsewhere", root / "x", ec);
    if (ec) {
        GTEST_SKIP() << "cannot create a symbolic link: " << ec.message();
    }
    // A link that leads nowhere is no array.
    fs::create_directory_symlink(scratch.path() / "nowhere", root / "y");
    fs::create_directory_symlink(root, scratch.path() / "b");
    const store::StoreMetadata metadata =
        store::read_store(scratch.path() / "b", kPlain, kNoHost);
    EXPECT_EQ(metadata.arrays.size(), 1u);
    EXPECT_EQ(metadata.arrays.count("x"), 1u);
    // One of which nobody can say where it leads may hide an array.
    fs::create_directory_symlink(root / "loop", root / "loop");
    const Failure failure = read_failure(root);
    EXPECT_EQ(failure.code, PRAENORA_STATUS_IO_ERROR);
    EXPECT_NE(failure.message.find("'loop'"), std::string::npos) << failure.message;
}

TEST(ArrayStoreFiles, ReadingCanBeCancelledAtEveryFile) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    for (const char* name : {"x", "y", "z"}) {
        write_file(root / name / "zarr.json", kArray);
    }
    const int polls =
        polls_of([&](const Poll& poll) { store::read_store(root, kPlain, poll); });
    // Before each of the four files, and at each of the four entries of the store's directory.
    EXPECT_EQ(polls, 8);
    for (int after = 0; after < polls; ++after) {
        StoppingHost host(after);
        const Failure failure =
            failure_of([&] { store::read_store(root, kPlain, Poll(&host.api)); });
        EXPECT_EQ(failure.code, PRAENORA_STATUS_CANCELLED) << after;
    }
}

TEST(ArrayStoreFiles, AStoreAppearsWhenItIsPublished) {
    const ScratchDir scratch;
    const fs::path work = scratch.path();
    {
        store::Staging staging(work, "a.zarr");
        // Its name is one that no reference can hold, and that another writer does not take.
        EXPECT_EQ(staging.path().parent_path(), work);
        EXPECT_EQ(staging.path().filename().u8string().front(), '.');
        store::Staging other(work, "a.zarr");
        EXPECT_NE(other.path(), staging.path());
        store::write_json(staging.path() / "zarr.json", json{{"a", 1}});
        EXPECT_FALSE(fs::exists(work / "a.zarr"));
        staging.publish();
        EXPECT_TRUE(fs::exists(work / "a.zarr" / "zarr.json"));
        // The second one comes too late.
        const Failure late = failure_of([&] { other.publish(); });
        EXPECT_EQ(late.code, PRAENORA_STATUS_INVALID_STATE);
        EXPECT_EQ(late.details.at("reason"), "exists");
    }
    // What was published stays, what was not is gone.
    std::vector<std::string> left;
    for (const auto& entry : fs::directory_iterator(work)) {
        left.push_back(entry.path().filename().u8string());
    }
    EXPECT_EQ(left, std::vector<std::string>{"a.zarr"});
    const Failure taken = failure_of([&] { store::Staging again(work, "a.zarr"); });
    EXPECT_EQ(taken.code, PRAENORA_STATUS_INVALID_STATE);
    EXPECT_EQ(taken.details.at("reason"), "exists");
}

TEST(ArrayStoreFiles, ADirectoryThatCannotBeReadIsNoTakenName) {
    const ScratchDir scratch;
    const auto refused = [&](const fs::path& work) {
        const Failure failure = failure_of([&] { store::Staging staging(work, "a.zarr"); });
        EXPECT_EQ(failure.code, PRAENORA_STATUS_IO_ERROR) << failure.message;
        EXPECT_EQ(failure.message.find(scratch.path().u8string()), std::string::npos);
    };
    refused(scratch.path() / "missing");
    refused(scratch.path() / std::string(300, 'x')); // no file system has so long a name
    fs::create_directory(scratch.path() / "work");
    store::Staging staging(scratch.path() / "work", "a.zarr");
    if (const Locked locked(scratch.path() / "work"); locked.enforced()) {
        refused(scratch.path() / "work");
        EXPECT_EQ(failure_of([&] { staging.publish(); }).code, PRAENORA_STATUS_IO_ERROR);
    }
}

TEST(ArrayStoreFiles, AnEmptyDirectoryOrAFileTakesTheNameToo) {
    const ScratchDir scratch;
    const fs::path work = scratch.path();
    store::Staging staging(work, "a");
    store::Staging second(work, "b");
    fs::create_directory(work / "a"); // POSIX would let a rename replace it
    write_file(work / "b", "x");
    EXPECT_EQ(failure_of([&] { staging.publish(); }).code, PRAENORA_STATUS_INVALID_STATE);
    EXPECT_EQ(failure_of([&] { second.publish(); }).code, PRAENORA_STATUS_INVALID_STATE);
}

TEST(ArrayStoreDigest, IsTheDirectoryDigest) {
    const fs::path fixture = fs::path(PRAENORA_TEST_FIXTURES_DIR) / "python-digest";
    for (const unsigned threads : {1u, 2u, 8u}) {
        EXPECT_EQ(digest_of(fixture, threads), kPinnedFixtureDigest) << threads;
    }
    const ScratchDir scratch;
    EXPECT_EQ(digest_of(scratch.path()), kDigestOfNoFiles);
}

TEST(ArrayStoreDigest, CoversEveryFile) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    // More files than threads, one of them larger than what is read at once.
    for (int i = 0; i < 40; ++i) {
        write_file(root / "x" / "c" / std::to_string(i), std::string(static_cast<size_t>(i), 'x'));
    }
    write_file(root / "large", std::string((3u << 20) + 7, 'y'));
    const std::string before = digest_of(root, 1);
    EXPECT_EQ(digest_of(root, 8), before);
    write_file(root / "x" / "c" / "39", std::string(39, 'z'));
    const std::string changed = digest_of(root);
    EXPECT_NE(changed, before);
    // But those in a directory of this name, which holds what Python makes.
    write_file(root / "x" / "__pycache__" / "y", "y");
    EXPECT_EQ(digest_of(root), changed);
    write_file(root / "__pycache__.zarr" / "y", "y");
    EXPECT_NE(digest_of(root), changed);
    fs::remove_all(root / "__pycache__.zarr");
    fs::rename(root / "x" / "c" / "39", root / "x" / "c" / "40");
    EXPECT_NE(digest_of(root), changed);
}

TEST(ArrayStoreDigest, LinksAreRefused) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    std::error_code ec;
    fs::create_symlink(root / "zarr.json", root / "link", ec);
    if (ec) {
        GTEST_SKIP() << "cannot create a symbolic link: " << ec.message();
    }
    const Failure failure = failure_of([&] { digest_of(root); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_DATA_INVALID);
    EXPECT_EQ(failure.details.at("reason"), "link");
    EXPECT_EQ(failure.message.find(scratch.path().u8string()), std::string::npos);
    // A link that leads to the store is followed.
    fs::remove(root / "link");
    fs::create_directory_symlink(root, scratch.path() / "b", ec);
    ASSERT_FALSE(ec) << ec.message();
    EXPECT_EQ(digest_of(scratch.path() / "b"), digest_of(root));
}

TEST(ArrayStoreDigest, OnlyRegularFilesAreCovered) {
#ifdef _WIN32
    GTEST_SKIP() << "Windows has no such files in a directory";
#else
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    write_file(root / "zarr.json", kGroup);
    ASSERT_EQ(::mkfifo((root / "pipe").c_str(), 0600), 0);
    const Failure failure = failure_of([&] { digest_of(root); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_DATA_INVALID);
    EXPECT_EQ(failure.details.at("reason"), "link");
#endif
}

TEST(ArrayStoreDigest, TheFirstFailureIsReported) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    for (int i = 100; i < 164; ++i) {
        write_file(root / "x" / std::to_string(i), "x");
    }
    // By the bytes of its name, whatever the order in which the threads and the directory come to
    // them.
    std::vector<std::unique_ptr<Locked>> locked;
    for (int i = 131; i < 164; ++i) {
        locked.push_back(std::make_unique<Locked>(root / "x" / std::to_string(i)));
    }
    if (!locked.front()->enforced()) {
        GTEST_SKIP() << "the files stay readable here (permissions are not enforced)";
    }
    for (int round = 0; round < 20; ++round) {
        const Failure failure = failure_of([&] { digest_of(root, 8); });
        EXPECT_EQ(failure.code, PRAENORA_STATUS_IO_ERROR);
        EXPECT_NE(failure.message.find("'x/131'"), std::string::npos) << failure.message;
    }
    const Locked directory(root / "x");
    const Failure failure = failure_of([&] { digest_of(root); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_IO_ERROR);
    EXPECT_NE(failure.message.find("'x'"), std::string::npos) << failure.message;
}

TEST(ArrayStoreDigest, TheFirstLinkIsReported) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    std::error_code ec;
    for (const char* name : {"5", "3", "9", "2", "7", "4", "8", "6"}) {
        fs::create_directories(root / name);
        fs::create_directory_symlink(root, root / name / "link", ec);
        if (ec) {
            GTEST_SKIP() << "cannot create a symbolic link: " << ec.message();
        }
    }
    const Failure failure = failure_of([&] { digest_of(root); });
    EXPECT_NE(failure.message.find("'2/link'"), std::string::npos) << failure.message;
}

TEST(ArrayStoreDigest, PollsAtEveryEntry) {
    const ScratchDir scratch;
    const fs::path root = scratch.path() / "a";
    // Directories, which are no files to hash, take their time too.
    for (int i = 0; i < 50; ++i) {
        fs::create_directories(root / "x" / std::to_string(i));
    }
    EXPECT_GE(polls_of([&](const Poll& poll) {
                  store::Slots slots(1);
                  store::store_digest(root, slots, poll);
              }),
              51);
}

TEST(ArrayStoreDigest, StopsWhenAsked) {
    const ScratchDir scratch;
    // Enough that hashing it takes much longer than polls are apart: 128 MiB that hold no blocks.
    const fs::path file = scratch.path() / "a" / "sparse";
    write_file(file, "x");
    fs::resize_file(file, std::uintmax_t{128} << 20);
    store::Slots slots(2);
    const auto digest = [&](const Poll& poll) {
        const std::clock_t start = std::clock();
        try {
            store::store_digest(scratch.path() / "a", slots, poll);
        } catch (const Failure& failure) {
            EXPECT_EQ(failure.code, PRAENORA_STATUS_CANCELLED);
        }
        return std::clock() - start;
    };
    const std::clock_t whole = digest(kNoHost);
    // The first polls are those before any file is hashed.
    StoppingHost host(3);
    const std::clock_t part = digest(Poll(&host.api));
    EXPECT_EQ(host.polls_left, -1) << "it polled after it was asked to stop";
    // Processor time where there is such a clock, so that a busy machine does not matter.
    EXPECT_LT(part, whole / 2);
    // The threads were given back.
    EXPECT_EQ(slots.take(2, kNoHost), 2u);
}

TEST(ArrayStoreSlots, AreSharedByTheCalls) {
    store::Slots slots(3);
    EXPECT_EQ(slots.take(2, kNoHost), 2u);
    EXPECT_EQ(slots.take(2, kNoHost), 1u) << "what is left";
    // None is left: a third call waits until some are given back, or until it is cancelled.
    StoppingHost host(1);
    const Failure failure = failure_of([&] { slots.take(1, Poll(&host.api)); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_CANCELLED);
    std::thread later([&] { slots.give(2); });
    EXPECT_GE(slots.take(3, kNoHost), 1u);
    later.join();
}

TEST(ArrayStorePoll, AHostWithoutTheCallbackIsNotPolled) {
    EXPECT_NO_THROW(Poll(nullptr).check());
    StoppingHost host(0);
    EXPECT_EQ(failure_of([&] { Poll(&host.api).check(); }).code, PRAENORA_STATUS_CANCELLED);
    host.api.struct_size = static_cast<std::uint32_t>(offsetof(praenora_host_api, context));
    EXPECT_NO_THROW(Poll(&host.api).check());
}
