// A program that the isolation tests put where the runtime looks for its module host, to see how
// the runtime refuses one that does not answer as a module host of its own build does. It reads
// the runtime's hello on descriptor 3 and then does what the environment variable
// PRAENORA_TEST_FAKE_MODULE_HOST says: "build" answers as a module host of another runtime
// version, "protocol" as one of another channel protocol, "garbage" with bytes that are no frame,
// "hello" with a frame of the wrong kind, "exit" ends at once with code 7, and "silent" never
// answers. Two modes answer the handshake as a module host of this build does and then answer the
// load as none does: "provider-log" with a provider's log record of provider 5, and
// "provider-error" with a load error located in the manifest of provider 5 (the load names fewer).
// Five more break the rules of the shared compiled models instead: "store-unshared" asks the store
// (as a module host of a step that does not share would not), "store-provider" asks it for
// provider 5, "store-key" saves under a key of 300 bytes, "store-huge" announces a save of nearly
// 4 GiB and sends none of it, "store-save-unshared" announces a save of 128 MiB (within the
// frame's limit), as a module host of a step that does not share would not, sends its first 8
// bytes and then nothing more for 3 s before it ends, "store-entry-over" saves an entry one byte
// over 128 MiB under an empty key (within the frame's limit), and "store-refused-within" refuses an
// entry within the limits; and
// "store-deaf" asks the store for the entry "deaf" of provider 0 and then reads nothing more for
// 60 s, as a module host that stopped would. Three more answer the load as a module host does (they
// load the module themselves, with the loader) and then stop reading for 60 s: "deaf-after-load",
// "deaf-store-after-load", which first asks the store for "deaf" as "store-deaf" does, and
// "deaf-at-invoke", which first answers a create (an instance made) and an initialize as a module
// host whose module succeeds would, without calling the module, and stops reading once it has
// answered the initialize, before the first invoke. The modes "timing-<variant>" answer the load as
// a module host does too, and then answer every call as one whose module succeeds would, without
// calling the module, but for its timing report, which they send as <variant> says: "missing"
// sends none; "reversed" one whose module span ends before it starts; "not-json" one that is not
// JSON; "twice" two good ones; "late" a good one after the result; "long" one whose module span
// lasts an hour; "stray" a good one for no call (the call's id plus 1000) and none for the call;
// "events" one with 4097 events, one more than a call keeps; "good" one good report; and "keys" a
// good one whose every amount is the largest a report may hold (counts 2^53 - 1, nanoseconds
// 2^63 - 1), with praenora.simulation@0 and praenora.python@0 in its
// services and between calls, and 30 fresh keys looked up in the call (each with its event) and
// 30 more between calls, other ones in each call ("test.k<call>-<i>@0", "test.b<call>-<i>@0",
// <call> counting the calls from 0), its invokes writing fx-noop's outputs. It ends when the
// runtime closes the channel or asks it to exit.
#include "core/paths.hpp"
#include "discovery/manifest.hpp"
#include "isolation/channel.hpp"
#include "loader/loaded_module.hpp"

#include <praenora/runtime/version.hpp>

#include <nlohmann/json.hpp>

#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>

namespace {

using praenora::detail::Channel;
using praenora::detail::Frame;
using praenora::detail::FrameKind;
using praenora::detail::PayloadWriter;

// A timing report whose module span is [start, end], without services or events.
std::string report(std::int64_t start, std::int64_t end, const std::string& events = "[]") {
    return "{\"module\":[" + std::to_string(start) + "," + std::to_string(end) +
           "],\"services\":{},\"between\":{},\"events\":" + events + ",\"dropped\":0}";
}

// Now on the steady clock, in nanoseconds, as a module host reports its instants.
std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void write(Channel& channel, FrameKind kind, std::uint64_t id, std::string payload) {
    Frame frame;
    frame.kind = kind;
    frame.id = id;
    frame.payload = std::move(payload);
    static_cast<void>(channel.write(frame));
}

// The "keys" variant's report of call number `call` (see above), from `start` to `end`.
std::string many_keys(int call, std::int64_t start, std::int64_t end) {
    const std::string count = "9007199254740991";
    const std::string ns = "9223372036854775807";
    const std::string timed = "[" + count + "," + ns + ",0,0]";
    const std::string looked_up = "[0,0," + count + "," + ns + "]";
    std::string services =
        "{\"praenora.python@0\":" + timed + ",\"praenora.simulation@0\":" + timed;
    std::string between = services;
    std::string events = "[";
    for (int i = 0; i < 30; ++i) {
        const std::string suffix = std::to_string(call) + "-" + std::to_string(i) + "@0\"";
        services += ",\"test.k" + suffix + ":" + looked_up;
        between += ",\"test.b" + suffix + ":" + looked_up;
        events += std::string(i > 0 ? "," : "") + "[\"service.lookup\",\"test.k" + suffix + "," +
                  std::to_string(start) + "," + std::to_string(end) + ",false,true]";
    }
    return "{\"module\":[" + std::to_string(start) + "," + std::to_string(end) +
           "],\"services\":" + services + "},\"between\":" + between + "},\"events\":" + events +
           "],\"dropped\":0}";
}

// Answers every call as a module host whose module succeeds would (create making an instance),
// with the timing report that `variant` says (see above), until the channel ends or the runtime
// asks it to exit.
int answer_calls(Channel& channel, const std::string& variant) {
    for (int calls = 0;; ++calls) {
        const Channel::ReadResult call = channel.read();
        if (call.status != Channel::ReadStatus::frame || call.frame.kind == FrameKind::exit) {
            return 0;
        }
        if (call.frame.kind == FrameKind::cancel) {
            continue;
        }
        const std::uint64_t id = call.frame.id;
        const std::int64_t start = now_ns();
        const std::int64_t end = now_ns();
        const std::string good = report(start, end);
        if (variant == "reversed") {
            write(channel, FrameKind::timing, id, report(end + 1000, start));
        } else if (variant == "not-json") {
            write(channel, FrameKind::timing, id, "{\"module\":");
        } else if (variant == "twice") {
            write(channel, FrameKind::timing, id, good);
            write(channel, FrameKind::timing, id, good);
        } else if (variant == "long") {
            write(channel, FrameKind::timing, id, report(start, start + 3600'000'000'000));
        } else if (variant == "stray") {
            write(channel, FrameKind::timing, id + 1000, good);
        } else if (variant == "events") {
            std::string events = "[";
            for (int i = 0; i < 4097; ++i) {
                events += (i > 0 ? "," : "") + std::string("[\"service.lookup\",\"a@0\",") +
                          std::to_string(start) + "," + std::to_string(end) + ",false,false]";
            }
            write(channel, FrameKind::timing, id, report(start, end, events + "]"));
        } else if (variant == "good") {
            write(channel, FrameKind::timing, id, good);
        } else if (variant == "keys") {
            if (call.frame.kind == FrameKind::invoke) {
                write(channel, FrameKind::sink, id,
                      PayloadWriter().u8(0).bytes(R"({"outputs":{"out":{"data":{}}}})").take());
            }
            write(channel, FrameKind::timing, id, many_keys(calls, start, end));
        }
        write(channel, FrameKind::result, id,
              PayloadWriter().i32(0).u8(call.frame.kind == FrameKind::create ? 1 : 0).take());
        if (variant == "late") {
            write(channel, FrameKind::timing, id, good);
        }
    }
}

} // namespace

int main() {
    const char* value = std::getenv("PRAENORA_TEST_FAKE_MODULE_HOST");
    const std::string mode = value != nullptr ? value : "";
    if (mode == "exit") {
        return 7;
    }
    Channel channel(3);
    const Channel::ReadResult hello = channel.read();
    if (hello.status != Channel::ReadStatus::frame) {
        return 1;
    }
    Frame answer;
    answer.kind = FrameKind::ready;
    if (mode == "build") {
        answer.payload = PayloadWriter()
                             .u32(praenora::detail::kChannelProtocol)
                             .bytes(praenora::version_info().runtime + "-other")
                             .take();
    } else if (mode == "protocol") {
        answer.payload = PayloadWriter().u32(999).bytes(praenora::version_info().runtime).take();
    } else if (mode == "hello") {
        answer.kind = FrameKind::hello;
        answer.payload = PayloadWriter()
                             .u32(praenora::detail::kChannelProtocol)
                             .bytes(praenora::version_info().runtime)
                             .take();
    } else if (mode == "garbage") {
        const std::string garbage(64, 'g');
        static_cast<void>(::send(3, garbage.data(), garbage.size(), 0));
    }
    const bool timing = mode.rfind("timing-", 0) == 0;
    const bool deaf_after_load = mode == "deaf-after-load" || mode == "deaf-store-after-load" ||
                                 mode == "deaf-at-invoke" || timing;
    if (deaf_after_load) {
        answer.payload = PayloadWriter()
                             .u32(praenora::detail::kChannelProtocol)
                             .bytes(praenora::version_info().runtime)
                             .take();
        static_cast<void>(channel.write(answer));
        const Channel::ReadResult load = channel.read();
        if (load.status != Channel::ReadStatus::frame || load.frame.kind != FrameKind::load) {
            return 1;
        }
        // The answer of a module host of this build: the module loaded with the loader.
        const nlohmann::json request = nlohmann::json::parse(load.frame.payload);
        const auto module = praenora::detail::LoadedModule::load(praenora::detail::load_manifest(
            praenora::detail::path_from_utf8(request.at("manifest").get<std::string>())));
        Frame loaded;
        loaded.kind = FrameKind::loaded;
        loaded.id = load.frame.id;
        loaded.payload = nlohmann::json{{"describe", module->describe()},
                                        {"library_sha256", module->library_sha256()},
                                        {"diagnostics", module->api().diagnostics != nullptr},
                                        {"self_test", module->api().self_test != nullptr}}
                             .dump();
        static_cast<void>(channel.write(loaded));
        if (timing) {
            return answer_calls(channel, mode.substr(7));
        }
        if (mode == "deaf-store-after-load") {
            Frame ask;
            ask.kind = FrameKind::store_load;
            ask.id = 1;
            ask.payload = PayloadWriter().u32(0).bytes("deaf").take();
            static_cast<void>(channel.write(ask));
        }
        if (mode == "deaf-at-invoke") {
            for (const FrameKind kind : {FrameKind::create, FrameKind::initialize}) {
                const Channel::ReadResult call = channel.read();
                if (call.status != Channel::ReadStatus::frame || call.frame.kind != kind) {
                    return 1;
                }
                Frame result;
                result.kind = FrameKind::result;
                result.id = call.frame.id;
                result.payload =
                    PayloadWriter().i32(0).u8(kind == FrameKind::create ? 1 : 0).take();
                static_cast<void>(channel.write(result));
            }
        }
        std::this_thread::sleep_for(std::chrono::seconds(60));
        return 0;
    }
    const bool store = mode.rfind("store-", 0) == 0;
    if (mode == "provider-log" || mode == "provider-error" || store) {
        answer.payload = PayloadWriter()
                             .u32(praenora::detail::kChannelProtocol)
                             .bytes(praenora::version_info().runtime)
                             .take();
        static_cast<void>(channel.write(answer));
        const Channel::ReadResult load = channel.read();
        if (load.status != Channel::ReadStatus::frame || load.frame.kind != FrameKind::load) {
            return 1;
        }
        Frame reply;
        reply.id = load.frame.id;
        if (mode == "provider-log") {
            reply.kind = FrameKind::provider_log;
            reply.payload = PayloadWriter().u32(5).i32(2).u32(2).bytes("[]").bytes("hi").take();
        } else if (mode == "store-deaf") {
            reply.kind = FrameKind::store_load;
            reply.payload = PayloadWriter().u32(0).bytes("deaf").take();
        } else if (mode == "store-unshared") {
            reply.kind = FrameKind::store_load;
            reply.payload = PayloadWriter().u32(0).bytes("key").take();
        } else if (mode == "store-provider") {
            reply.kind = FrameKind::store_load;
            reply.payload = PayloadWriter().u32(5).bytes("key").take();
        } else if (mode == "store-key") {
            reply.kind = FrameKind::store_save;
            reply.payload =
                PayloadWriter().u32(0).u32(300).bytes(std::string(300, 'k')).bytes("data").take();
        } else if (mode == "store-entry-over") {
            // Within the frame's limit (its key is empty), and one byte over the entry's.
            reply.kind = FrameKind::store_save;
            reply.payload = PayloadWriter()
                                .u32(0)
                                .u32(0)
                                .bytes(std::string((std::size_t{128} << 20) + 1, 'e'))
                                .take();
        } else if (mode == "store-refused-within") {
            reply.kind = FrameKind::store_refused;
            reply.payload = PayloadWriter().u32(0).u64(3).u64(10).bytes("key").take();
        } else if (mode == "store-huge") {
            const auto header =
                praenora::detail::encode_header(FrameKind::store_save, 1, 0xFFFFFFF0u);
            static_cast<void>(::send(3, header.data(), header.size(), 0));
        } else if (mode == "store-save-unshared") {
            // The provider's index and an empty key; the entry never follows.
            const std::string start = PayloadWriter().u32(0).u32(0).take();
            const auto header = praenora::detail::encode_header(
                FrameKind::store_save, 1, start.size() + (std::size_t{128} << 20));
            static_cast<void>(::send(3, header.data(), header.size(), 0));
            static_cast<void>(::send(3, start.data(), start.size(), 0));
            std::this_thread::sleep_for(std::chrono::seconds(3));
            return 0;
        } else {
            reply.kind = FrameKind::load_failed;
            reply.payload = R"({"code":303,"message":"m","pointer":"","line":0,"column":0,)"
                            R"("details":"{}","provider":5})";
        }
        if (mode != "store-huge") {
            static_cast<void>(channel.write(reply));
        }
        if (mode == "store-deaf") {
            std::this_thread::sleep_for(std::chrono::seconds(60));
            return 0;
        }
    }
    if (mode == "build" || mode == "protocol" || mode == "hello") {
        static_cast<void>(channel.write(answer));
    }
    // Until the runtime lets go.
    while (channel.read().status == Channel::ReadStatus::frame) {
    }
    return 0;
}
