// What a module host does when its runtime is gone, white-box
// (docs/specs/process-isolation.md#the-module-host): it ends, whatever its module is doing, and
// first removes its own temporary directory, which a runtime that was killed cannot remove.
//
// Most tests start the real praenora-module-host as the runtime starts one, with a directory of
// theirs, speak the channel's protocol with it and then close their end of the channel, as the end
// of a runtime's process does. No sandbox profile is needed for that, so they run on every platform
// that has module hosts, although the runtime itself gives only a module host under the restricted
// profile a directory (macOS). The test process goes on, so on Linux no parent-death signal ends
// the module host before it sees the end of its channel. Two tests kill a runtime: the helper
// praenora_isolation_parent_probe, in the middle of a call.
//
// A module host whose peer closed with something unread, or in the middle of the handshake, exits
// with another code than one that reads a clean end of the stream: only the test that has read
// everything looks at the code, and the others that it exited, not that a signal ended it.
#include "core/paths.hpp"
#include "discovery/manifest.hpp"
#include "isolation/channel.hpp"
#include "isolation/child_module.hpp"
#include "isolation/child_process.hpp"
#include "isolation/sandbox.hpp"
#include "platform/platform.hpp"

#include "instance_fixtures.hpp"
#include "isolation_support.hpp"
#include "module_fixtures.hpp"
#include "sandbox_support.hpp"
#include "scoped_environment.hpp"
#include "temp_dir.hpp"

#include <praenora/runtime/version.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::detail::Channel;
using praenora::detail::ChildExit;
using praenora::detail::ChildProcess;
using praenora::detail::Frame;
using praenora::detail::FrameKind;
using praenora::detail::PayloadWriter;
using praenora::detail::PrivateTemporaryDirectory;
using praenora::test::ScratchDir;
using praenora::test::write_text_file;

namespace {

// Longer than a module host may take to remove its directory (10 s, module_host_server.cpp).
constexpr std::chrono::seconds kEndLimit{20};

std::string utf8(const fs::path& path) { return praenora::detail::path_to_utf8(path); }

// The module host's own program, started with this process's id as the runtime starts it, and with
// `directory` as its temporary directory.
ChildProcess::Started start_module_host(const std::string& directory) {
    return ChildProcess::start(
        praenora::detail::module_host_executable().value(),
        {std::to_string(praenora::detail::current_process_id()), directory});
}

// A module host and this process's end of its channel, which plays the runtime.
class DrivenModuleHost {
public:
    explicit DrivenModuleHost(const std::string& directory) {
        ChildProcess::Started started = start_module_host(directory);
        process_ = std::move(started.process);
        channel_ = std::make_unique<Channel>(started.channel);
    }

    // Makes the handshake; whether the module host answered it as one of this build.
    bool handshake() {
        return send(FrameKind::hello, PayloadWriter()
                                          .u32(praenora::detail::kChannelProtocol)
                                          .bytes(praenora::version_info().runtime)
                                          .take()) &&
               answered(FrameKind::ready);
    }

    // Has fx-slow loaded, without a profile, and an instance of it created with `parameters` and
    // initialized.
    bool start_slow_module(const json& parameters) {
        const auto manifest =
            praenora::detail::load_manifest(praenora::test::fixture_manifest("fx-slow"));
        const json load = {{"manifest", utf8(manifest.manifest_path)},
                           {"manifest_sha256", manifest.manifest_sha256},
                           {"library_sha256", nullptr},
                           {"providers", json::array()},
                           {"share_compiled_models", false},
                           {"sandbox", "none"},
                           {"work_directory", nullptr},
                           {"timing_events", false}};
        return send(FrameKind::load, load.dump()) && answered(FrameKind::loaded) &&
               call(FrameKind::create, praenora::test::create_document("fx-slow", parameters)) &&
               answered(FrameKind::result) &&
               call(FrameKind::initialize, praenora::test::initialize_document()) &&
               answered(FrameKind::result);
    }

    // Sends an invoke and does not wait for its result.
    bool invoke() { return call(FrameKind::invoke, praenora::test::invocation_document(0)); }

    // Closes this end of the channel, as the end of the runtime's process does.
    void close_channel() { channel_.reset(); }

    // How the module host ended, within kEndLimit.
    std::optional<ChildExit> exit() { return process_->wait(kEndLimit); }

private:
    bool send(FrameKind kind, std::string payload) {
        Frame frame;
        frame.kind = kind;
        frame.id = ++id_;
        frame.payload = std::move(payload);
        return channel_->write(frame);
    }

    // A call that records no log and whose sinks take 1 MiB each.
    bool call(FrameKind kind, const std::string& document) {
        constexpr std::uint64_t limit = std::uint64_t{1} << 20;
        return send(kind, PayloadWriter()
                              .u64(limit)
                              .u64(limit)
                              .i32(PRAENORA_LOG_CRITICAL + 1)
                              .u8(0)
                              .bytes(document)
                              .take());
    }

    // Reads frames until one of `kind` comes (the timing report comes before a call's result).
    bool answered(FrameKind kind) {
        for (;;) {
            const auto read = channel_->read(std::chrono::steady_clock::now() + kEndLimit);
            if (read.status != Channel::ReadStatus::frame) {
                return false;
            }
            if (read.frame.kind == kind) {
                return true;
            }
        }
    }

    std::unique_ptr<ChildProcess> process_;
    std::unique_ptr<Channel> channel_;
    std::uint64_t id_ = 0;
};

// Waits up to kEndLimit until `file` exists.
bool appears(const fs::path& file) {
    const auto deadline = std::chrono::steady_clock::now() + kEndLimit;
    std::error_code ec;
    while (!fs::exists(file, ec)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Whether nothing, not even a link, is at `path`.
bool nothing_at(const fs::path& path) {
    std::error_code ec;
    return !fs::exists(fs::symlink_status(path, ec));
}

// What is named as a module host's temporary directory in `parent`.
std::vector<fs::path> module_host_directories(const fs::path& parent) {
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(parent)) {
        if (entry.path().filename().string().rfind("praenora-module-host-", 0) == 0) {
            found.push_back(entry.path());
        }
    }
    return found;
}

// A runtime (praenora_isolation_parent_probe) with a module host under `profile`, in the middle of
// a call that sleeps for a minute: started with `temporary` as the system's temporary directory.
struct KilledRuntime {
    std::unique_ptr<ChildProcess> process;
    std::int64_t module_host = 0; // its module host's process id; 0 when it started none
};

KilledRuntime start_runtime(const std::string& profile, const fs::path& temporary) {
    const praenora::test::ScopedEnvironment tmpdir("TMPDIR", utf8(temporary));
    ChildProcess::Started started = ChildProcess::start(PRAENORA_TEST_PARENT_PROBE, {profile});
    const std::string line = praenora::test::read_within(started.channel, kEndLimit, true);
    ::close(started.channel);
    KilledRuntime runtime;
    runtime.process = std::move(started.process);
    runtime.module_host = line.empty() ? 0 : std::stoll(line);
    return runtime;
}

} // namespace

// The end of the channel after the handshake: the module host removes its directory with
// everything in it, what a module closed to itself (mode 000) included, follows no link out of it,
// and exits with 0.
TEST(Isolation, AModuleHostWhoseChannelEndsRemovesItsTemporaryDirectory) {
    const ScratchDir outside;
    write_text_file(outside.path() / "file", "kept");
    std::string problem;
    const auto directory = PrivateTemporaryDirectory::make(problem);
    ASSERT_TRUE(directory.has_value()) << problem;
    const fs::path path = praenora::detail::path_from_utf8(directory->path());
    write_text_file(path / "file", "written");
    write_text_file(path / "closed" / "file", "written");
    fs::create_directory_symlink(outside.path(), path / "link");
    fs::permissions(path / "closed", fs::perms::none);

    DrivenModuleHost host(directory->path());
    ASSERT_TRUE(host.handshake());
    EXPECT_TRUE(fs::exists(path / "file"));
    host.close_channel();
    const auto exit = host.exit();
    ASSERT_TRUE(exit.has_value());
    EXPECT_EQ(exit->exit_code, 0);
    EXPECT_TRUE(nothing_at(path)) << path;
    EXPECT_TRUE(fs::exists(outside.path() / "file"));
}

// A runtime that dies before the handshake leaves nothing either: the module host knows its
// directory from its start on, not only from the load.
TEST(Isolation, AModuleHostWhoseChannelEndsBeforeTheHandshakeRemovesItsTemporaryDirectory) {
    std::string problem;
    const auto directory = PrivateTemporaryDirectory::make(problem);
    ASSERT_TRUE(directory.has_value()) << problem;

    DrivenModuleHost host(directory->path());
    host.close_channel();
    const auto exit = host.exit();
    ASSERT_TRUE(exit.has_value());
    EXPECT_TRUE(exit->exit_code.has_value()) << describe(*exit);
    EXPECT_TRUE(nothing_at(praenora::detail::path_from_utf8(directory->path())));
}

// In the middle of a call that never looks at cancellation and would sleep for a minute.
TEST(Isolation, AModuleHostInACallRemovesItsTemporaryDirectoryWhenItsChannelEnds) {
    const ScratchDir scratch;
    const fs::path entered = scratch.path() / "entered";
    std::string problem;
    const auto directory = PrivateTemporaryDirectory::make(problem);
    ASSERT_TRUE(directory.has_value()) << problem;
    const fs::path path = praenora::detail::path_from_utf8(directory->path());
    write_text_file(path / "file", "written");

    DrivenModuleHost host(directory->path());
    ASSERT_TRUE(host.handshake());
    ASSERT_TRUE(host.start_slow_module(
        {{"sleep_ms", 60000}, {"cooperative", false}, {"entered_file", utf8(entered)}}));
    ASSERT_TRUE(host.invoke());
    ASSERT_TRUE(appears(entered));
    host.close_channel();
    const auto exit = host.exit();
    ASSERT_TRUE(exit.has_value());
    EXPECT_TRUE(exit->exit_code.has_value()) << describe(*exit);
    EXPECT_TRUE(nothing_at(path)) << path;
}

// The module runs on while the module host removes its directory, so the module host tries again
// while something is left, and a call that ends meanwhile, whose result can no longer be written,
// does not end the process before that is done. Here the directory's parent lets nothing be removed
// from it, so the directory itself has to stay, and each try finds it: the module host tries again
// 50 times, 10 ms apart, although its call ends after 50 ms, and what is written once the first try
// has emptied the directory is removed as well.
TEST(Isolation, AModuleHostTriesTheRemovalAgainAndOutlastsItsCall) {
    if (::geteuid() == 0) {
        GTEST_SKIP() << "the superuser may remove a directory whatever its parent's permissions";
    }
    constexpr std::chrono::milliseconds tries{500};
    const ScratchDir scratch;
    const fs::path entered = scratch.path() / "entered";
    const fs::path parent = scratch.path() / "parent";
    const fs::path path = parent / "praenora-module-host-abcdef";
    write_text_file(path / "file", "written");
    const praenora::test::RestorePermissions restore(parent, fs::perms::owner_all);

    DrivenModuleHost host(utf8(path));
    ASSERT_TRUE(host.handshake());
    ASSERT_TRUE(host.start_slow_module(
        {{"sleep_ms", 50}, {"cooperative", false}, {"entered_file", utf8(entered)}}));
    fs::permissions(parent, fs::perms::owner_read | fs::perms::owner_exec);
    ASSERT_TRUE(host.invoke());
    ASSERT_TRUE(appears(entered));
    const auto closed = std::chrono::steady_clock::now();
    host.close_channel();
    while (!nothing_at(path / "file") && std::chrono::steady_clock::now() < closed + kEndLimit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(nothing_at(path / "file"));
    write_text_file(path / "later", "written");
    // The last try comes no sooner than this after the end of the channel: on a machine so slow
    // that the file came later, nothing says that it is removed.
    const bool in_time = std::chrono::steady_clock::now() < closed + tries;
    const auto exit = host.exit();
    EXPECT_GE(std::chrono::steady_clock::now() - closed, tries);
    ASSERT_TRUE(exit.has_value());
    EXPECT_TRUE(exit->exit_code.has_value()) << describe(*exit);
    EXPECT_TRUE(fs::is_directory(path));
    EXPECT_TRUE(nothing_at(path / "later") || !in_time);
}

// The module host removes the directory it is given with everything in it, so it takes only one
// named as the runtime names them, by an absolute path; it refuses any other as a wrong start.
TEST(Isolation, AModuleHostRefusesADirectoryTheRuntimeDidNotMake) {
    const ScratchDir scratch;
    const fs::path other = scratch.path() / "other";
    write_text_file(other / "file", "kept");
    for (const std::string& directory :
         {utf8(other), std::string("praenora-module-host-abcdef"), std::string()}) {
        DrivenModuleHost host(directory);
        host.close_channel();
        const auto exit = host.exit();
        ASSERT_TRUE(exit.has_value()) << directory;
        EXPECT_EQ(exit->exit_code, 2) << directory;
    }
    EXPECT_TRUE(fs::exists(other / "file"));
}

// A module host whose runtime is killed in the middle of a call ends on its own: the runtime is
// killed with its process group, which does not hold the module host. Without a sandbox profile
// the module host has no temporary directory of its own, so none is made.
TEST(Isolation, AModuleHostWhoseRuntimeDiesEnds) {
    const ScratchDir temporary;
    const KilledRuntime runtime = start_runtime("none", temporary.path());
    ASSERT_NE(runtime.module_host, 0) << "the probe wrote no module host pid";
    EXPECT_TRUE(praenora::test::process_running(runtime.module_host));
    EXPECT_TRUE(module_host_directories(temporary.path()).empty());
    runtime.process->terminate();
    runtime.process->wait();
    EXPECT_TRUE(praenora::test::gone_within(runtime.module_host, std::chrono::seconds(5)))
        << runtime.module_host;
    EXPECT_TRUE(module_host_directories(temporary.path()).empty());
}

// Under the restricted profile the module host has a temporary directory of its own, and a runtime
// that is killed leaves none behind: the module host removes it, which its profile allows.
TEST(Isolation, AModuleHostWhoseRuntimeIsKilledLeavesNoTemporaryDirectory) {
    if (const char* why = praenora::test::restricted_profile_skip()) {
        GTEST_SKIP() << why;
    }
    const ScratchDir temporary;
    const KilledRuntime runtime = start_runtime("restricted", temporary.path());
    ASSERT_NE(runtime.module_host, 0) << "the probe wrote no module host pid";
    EXPECT_TRUE(praenora::test::process_running(runtime.module_host));
    EXPECT_EQ(module_host_directories(temporary.path()).size(), 1u);
    runtime.process->terminate();
    runtime.process->wait();
    ASSERT_TRUE(praenora::test::gone_within(runtime.module_host, kEndLimit))
        << runtime.module_host;
    const std::vector<fs::path> left = module_host_directories(temporary.path());
    EXPECT_TRUE(left.empty()) << left.front();
}
