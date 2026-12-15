// The timing profile's writer (trace/timings.json below a run's output directory): the number
// format of its instants and durations, its lines, how it ends, and a file that a killed process
// leaves behind.
#include "io/timing_writer.hpp"

#include "core/sha256.hpp"

#include "temp_dir.hpp"

#include <praenora/runtime/error.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using nlohmann::json;
using praenora::Error;
using praenora::ErrorCode;
using praenora::detail::microseconds_text;
using praenora::detail::sha256_hex;
using praenora::detail::TimingFileSummary;
using praenora::detail::TimingWriter;
using praenora::test::ScratchDir;
using Clock = std::chrono::steady_clock;
using std::chrono::nanoseconds;

namespace {

std::string read_file(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + file.u8string());
    }
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

template <class Call> Error error_of(Call&& call) {
    try {
        call();
    } catch (const Error& error) {
        return error;
    }
    ADD_FAILURE() << "no praenora::Error was thrown";
    return Error(ErrorCode::OK, "nothing thrown");
}

} // namespace

TEST(TimingWriter, MicrosecondsText) {
    EXPECT_EQ(microseconds_text(0), "0.000");
    EXPECT_EQ(microseconds_text(1), "0.001");
    EXPECT_EQ(microseconds_text(1234567), "1234.567");
    EXPECT_EQ(microseconds_text(-5), "0.000"); // never before the origin, never negative
    EXPECT_EQ(microseconds_text(1000), "1.000");
    EXPECT_EQ(microseconds_text(90'071'992'547'409'910), "90071992547409.910");
}

TEST(TimingWriter, LineForm) {
    ScratchDir dir;
    const fs::path file = dir.path() / "trace" / "timings.json";
    const Clock::time_point origin = Clock::now();
    TimingWriter writer(file, origin);
    writer.process(42, "praenora test.single@0.1.0", 0);
    writer.thread(42, 1, "praenora:run", 1);
    writer.complete("run", "open", origin, origin + nanoseconds(1500), 42, 1, json::object());
    writer.complete("step", "invoke", origin + nanoseconds(2'000'001),
                    origin + nanoseconds(3'000'000), 42, 2,
                    {{"step", "a"}, {"tick", 0}, {"outcome", "succeeded"}});
    EXPECT_EQ(writer.events(), 6u); // two of the process, two of the thread, two spans
    writer.flush();
    const TimingFileSummary summary =
        writer.close("run", "run", origin, origin + nanoseconds(4'000'000), 42, 1,
                     {{"fingerprint", "f"}, {"final_state", "completed"}});
    EXPECT_EQ(summary.events, 7u);
    EXPECT_EQ(writer.events(), 7u);

    const std::string text = read_file(file);
    EXPECT_EQ(summary.sha256, sha256_hex(text));
    EXPECT_EQ(text,
              "[\n"
              R"({"name":"process_name","cat":"__metadata","ph":"M","ts":0.000,"pid":42,"tid":0,)"
              R"("args":{"name":"praenora test.single@0.1.0"}},)"
              "\n"
              R"({"name":"process_sort_index","cat":"__metadata","ph":"M","ts":0.000,"pid":42,)"
              R"("tid":0,"args":{"sort_index":0}},)"
              "\n"
              R"({"name":"thread_name","cat":"__metadata","ph":"M","ts":0.000,"pid":42,"tid":1,)"
              R"("args":{"name":"praenora:run"}},)"
              "\n"
              R"({"name":"thread_sort_index","cat":"__metadata","ph":"M","ts":0.000,"pid":42,)"
              R"("tid":1,"args":{"sort_index":1}},)"
              "\n"
              // No args: none are written.
              R"({"name":"open","cat":"run","ph":"X","ts":0.000,"dur":1.500,"pid":42,"tid":1},)"
              "\n"
              R"({"name":"invoke","cat":"step","ph":"X","ts":2000.001,"dur":999.999,"pid":42,)"
              R"("tid":2,"args":{"outcome":"succeeded","step":"a","tick":0}},)"
              "\n"
              // The last event without the comma, then the end of the array.
              R"({"name":"run","cat":"run","ph":"X","ts":0.000,"dur":4000.000,"pid":42,"tid":1,)"
              R"("args":{"final_state":"completed","fingerprint":"f"}})"
              "\n]\n");
    const json events = json::parse(text);
    ASSERT_TRUE(events.is_array());
    EXPECT_EQ(events.size(), summary.events);
    EXPECT_EQ(events.at(5).at("ts").get<double>(), 2000.001);

    // Closed: nothing more is written.
    EXPECT_EQ(error_of([&] {
                  writer.complete("run", "late", origin, origin, 42, 1, json::object());
              }).code(),
              ErrorCode::INVALID_STATE);
    EXPECT_EQ(read_file(file), text);
}

TEST(TimingWriter, CutShortFileParses) {
    // A process killed after a flush leaves complete lines, the last one ending in ",\n" and no
    // "]": dropping that comma and closing the array gives the events written so far.
    ScratchDir dir;
    const fs::path file = dir.path() / "trace" / "timings.json";
    const Clock::time_point origin = Clock::now();
    TimingWriter writer(file, origin);
    writer.complete("tick", "tick", origin + nanoseconds(10), origin + nanoseconds(20), 7, 1,
                    {{"tick", 0}, {"logical_time", 1.0}});
    writer.complete("tick", "inputs", origin + nanoseconds(10), origin + nanoseconds(12), 7, 1,
                    json::object());
    writer.flush();
    std::string text = read_file(file);
    ASSERT_GE(text.size(), 2u);
    EXPECT_EQ(text.substr(0, 2), "[\n");
    EXPECT_EQ(text.substr(text.size() - 2), ",\n");
    text.resize(text.size() - 2);
    text += "]";
    const json events = json::parse(text);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events.at(0).at("name"), "tick");
    EXPECT_EQ(events.at(1).at("name"), "inputs");
    EXPECT_EQ(events.at(1).at("dur").get<double>(), 0.002);
}

TEST(TimingWriter, WritesOutWholeLinesPastItsThreshold) {
    // Lines kept past 1 MiB are handed to the operating system without a flush(), whole: after
    // each event, the file on disk holds only "[\n" or ends after a complete line.
    ScratchDir dir;
    const fs::path file = dir.path() / "trace" / "timings.json";
    const Clock::time_point origin = Clock::now();
    TimingWriter writer(file, origin);
    const std::string name(1000, 'x'); // about 1 KB a line: 2500 lines pass 1 MiB twice
    std::uintmax_t written = 2;
    int write_outs = 0;
    for (int i = 0; i < 2500; ++i) {
        writer.complete("step", name, origin + nanoseconds(i), origin + nanoseconds(i + 1), 7, 1,
                        {{"i", i}});
        if (fs::file_size(file) == written) {
            continue;
        }
        ++write_outs;
        std::string text = read_file(file);
        written = text.size();
        ASSERT_EQ(text.substr(0, 2), "[\n");
        ASSERT_EQ(text.substr(text.size() - 2), ",\n") << "after event " << i;
        text.resize(text.size() - 2);
        text += "]";
        const json events = json::parse(text);
        ASSERT_EQ(events.size(), static_cast<std::size_t>(i) + 1); // every event so far
    }
    EXPECT_EQ(write_outs, 2);
    writer.flush();
    std::string text = read_file(file);
    EXPECT_GT(text.size(), written);
    text.resize(text.size() - 2);
    EXPECT_EQ(json::parse(text + "]").size(), 2500u);
}

TEST(TimingWriter, RefusesAFileItCannotCreate) {
    // Where trace/ would go is a file: the writer cannot create its file, which it says, located.
    ScratchDir dir;
    {
        std::ofstream blocker(dir.path() / "trace", std::ios::binary);
        blocker << "a file, not a directory\n";
    }
    const Error error =
        error_of([&] { TimingWriter writer(dir.path() / "trace" / "timings.json", Clock::now()); });
    EXPECT_EQ(error.code(), ErrorCode::IO_ERROR);
    EXPECT_FALSE(error.location().file.empty()) << error.to_json();
}
