// The timing report of a call into a module in a module host (isolation/timing_report.hpp): the
// module host's encoding and the runtime's reading of it, which refuses every report that is not
// one as the module host writes it, the events left out of a report that would not fit its frame,
// and the placing of the module host's instants within the call's window as the runtime saw it.
#include "isolation/timing_report.hpp"

#include "instance/service_timing.hpp"
#include "isolation/channel.hpp"

#include <praenora/runtime/status.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using praenora::ServiceTimings;
using praenora::detail::CallTiming;
using praenora::detail::decode_timing_report;
using praenora::detail::encode_timing_report;
using praenora::detail::kLookupEvent;
using praenora::detail::kMaxLookupKeys;
using praenora::detail::kMaxTimedEventsPerCall;
using praenora::detail::kMaxTimingReportBytes;
using praenora::detail::kTimedServices;
using praenora::detail::place_timing_report;
using praenora::detail::TimedEvent;
using praenora::detail::TimingReport;
using Clock = std::chrono::steady_clock;

namespace {

Clock::time_point at(std::int64_t ns) {
    return Clock::time_point(
        std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(ns)));
}

std::int64_t ns_of(Clock::time_point instant) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(instant.time_since_epoch()).count();
}

ServiceTimings used(std::uint64_t calls, std::int64_t total_ns, std::uint64_t lookups,
                    std::int64_t lookup_ns) {
    ServiceTimings timings;
    timings.calls = calls;
    timings.total_ns = total_ns;
    timings.lookups = lookups;
    timings.lookup_ns = lookup_ns;
    return timings;
}

TimedEvent event(const std::string& name, const std::string& service, std::int64_t start,
                 std::int64_t end, bool other_thread = false, bool provided = false) {
    TimedEvent timed;
    timed.name = name;
    timed.service = service;
    timed.start = at(start);
    timed.end = at(end);
    timed.other_thread = other_thread;
    timed.provided = provided;
    return timed;
}

// A call of a module that looked the simulation service up, ran it twice (once on a thread of its
// own) and looked another service up.
CallTiming sample_call() {
    CallTiming call;
    call.module_start = at(1000);
    call.module_end = at(9000);
    call.services = {{"praenora.simulation@0", used(2, 3000, 1, 50)},
                     {"test.other@1", used(0, 0, 1, 20)}};
    call.events = {event(kLookupEvent, "praenora.simulation@0", 1100, 1150, false, true),
                   event("praenora.simulation.run", "praenora.simulation@0", 2000, 3000),
                   event("praenora.simulation.run", "praenora.simulation@0", 2500, 4500, true),
                   event(kLookupEvent, "test.other@1", 5000, 5020)};
    call.dropped = 3;
    return call;
}

// A report as the module host writes it, as JSON, to be spoiled by a test.
json sample_report() {
    return json::parse(encode_timing_report(
        sample_call(), {{"praenora.python@0", used(1, 40, 0, 0)}}, kMaxTimingReportBytes));
}

bool same(const ServiceTimings& a, const ServiceTimings& b) {
    return a.calls == b.calls && a.total_ns == b.total_ns && a.lookups == b.lookups &&
           a.lookup_ns == b.lookup_ns;
}

} // namespace

TEST(TimingReport, RoundTrips) {
    const CallTiming call = sample_call();
    const std::string text = encode_timing_report(call, {{"praenora.python@0", used(1, 40, 0, 0)}},
                                                  kMaxTimingReportBytes);
    // The documented members, and no other.
    const json document = json::parse(text);
    EXPECT_EQ(document.size(), 5u);
    EXPECT_EQ(document.at("module"), json::array({1000, 9000}));
    EXPECT_EQ(document.at("services").at("praenora.simulation@0"), json::array({2, 3000, 1, 50}));
    EXPECT_EQ(document.at("between"), (json{{"praenora.python@0", json::array({1, 40, 0, 0})}}));
    EXPECT_EQ(
        document.at("events").at(2),
        json::array({"praenora.simulation.run", "praenora.simulation@0", 2500, 4500, true, false}));
    EXPECT_EQ(document.at("dropped"), 3);

    std::string problem;
    const std::optional<TimingReport> report = decode_timing_report(text, problem);
    ASSERT_TRUE(report.has_value()) << problem;
    EXPECT_EQ(report->call.module_start, call.module_start);
    EXPECT_EQ(report->call.module_end, call.module_end);
    EXPECT_FALSE(report->call.estimated);
    EXPECT_FALSE(report->call.process_id.has_value());
    ASSERT_EQ(report->call.services.size(), call.services.size());
    for (std::size_t i = 0; i < call.services.size(); ++i) {
        EXPECT_EQ(report->call.services[i].first, call.services[i].first);
        EXPECT_TRUE(same(report->call.services[i].second, call.services[i].second)) << i;
    }
    ASSERT_EQ(report->call.events.size(), call.events.size());
    for (std::size_t i = 0; i < call.events.size(); ++i) {
        SCOPED_TRACE(i);
        const TimedEvent& got = report->call.events[i];
        const TimedEvent& sent = call.events[i];
        EXPECT_EQ(got.name, sent.name);
        EXPECT_EQ(got.service, sent.service);
        EXPECT_EQ(got.start, sent.start);
        EXPECT_EQ(got.end, sent.end);
        EXPECT_EQ(got.other_thread, sent.other_thread);
        EXPECT_EQ(got.provided, sent.provided);
    }
    EXPECT_EQ(report->call.dropped, 3u);
    ASSERT_EQ(report->between.size(), 1u);
    EXPECT_EQ(report->between[0].first, "praenora.python@0");
    EXPECT_TRUE(same(report->between[0].second, used(1, 40, 0, 0)));
}

TEST(TimingReport, ACallTheModuleHostRefusedHasNoModuleSpan) {
    CallTiming call;
    const std::string text = encode_timing_report(call, {}, kMaxTimingReportBytes);
    EXPECT_EQ(json::parse(text),
              json::parse(R"({"module":null,"services":{},"between":{},"events":[],"dropped":0})"));
    std::string problem;
    const auto report = decode_timing_report(text, problem);
    ASSERT_TRUE(report.has_value()) << problem;
    EXPECT_FALSE(report->call.module_start.has_value());
    EXPECT_FALSE(report->call.module_end.has_value());
    EXPECT_TRUE(report->call.services.empty());
    EXPECT_TRUE(report->between.empty());
}

TEST(TimingReport, RefusesMalformedReports) {
    struct Case {
        const char* what;
        std::string payload;
    };
    const auto spoiled = [](const auto& edit) {
        json report = sample_report();
        edit(report);
        return report.dump();
    };
    std::vector<Case> cases = {
        {"not JSON", "{\"module\":"},
        {"not an object", "[1,2]"},
        {"empty", ""},
        {"a member missing", spoiled([](json& r) { r.erase("dropped"); })},
        {"another member", spoiled([](json& r) { r["extra"] = 1; })},
        {"module reversed", spoiled([](json& r) { r["module"] = {2000, 1000}; })},
        {"module negative", spoiled([](json& r) { r["module"] = {-1, 1000}; })},
        {"module fractional", spoiled([](json& r) { r["module"] = {1.5, 1000}; })},
        {"module of three", spoiled([](json& r) { r["module"] = {1, 2, 3}; })},
        {"module a string", spoiled([](json& r) { r["module"] = "1-2"; })},
        {"module beyond 2^63 - 1",
         spoiled([](json& r) { r["module"] = {1, std::uint64_t{1} << 63}; })},
        {"services not an object", spoiled([](json& r) { r["services"] = json::array(); })},
        {"a service of three numbers",
         spoiled([](json& r) { r["services"]["praenora.simulation@0"] = {1, 2, 3}; })},
        {"a negative total",
         spoiled([](json& r) { r["services"]["praenora.simulation@0"] = {1, -2, 0, 0}; })},
        {"a total beyond 2^63 - 1", spoiled([](json& r) {
             r["services"]["praenora.simulation@0"] = {1, std::uint64_t{1} << 63, 0, 0};
         })},
        {"a key without a major", spoiled([](json& r) { r["services"]["nokey"] = {0, 0, 1, 1}; })},
        {"a key without a name", spoiled([](json& r) { r["services"]["@0"] = {0, 0, 1, 1}; })},
        {"a key with an empty major", spoiled([](json& r) { r["services"]["a@"] = {0, 0, 1, 1}; })},
        {"a major with a leading zero",
         spoiled([](json& r) { r["services"]["a@01"] = {0, 0, 1, 1}; })},
        {"a major beyond 32 bits",
         spoiled([](json& r) { r["services"]["a@4294967296"] = {0, 0, 1, 1}; })},
        {"a major that is no number",
         spoiled([](json& r) { r["services"]["a@x"] = {0, 0, 1, 1}; })},
        {"a name too long",
         spoiled([](json& r) { r["services"][std::string(769, 'n') + "@0"] = {0, 0, 1, 1}; })},
        {"calls of a service that is not timed",
         spoiled([](json& r) { r["services"]["test.other@1"] = {1, 10, 1, 20}; })},
        {"too many services", spoiled([](json& r) {
             // The sample holds two keys: this makes one more than the timed services' and
             // kMaxLookupKeys others.
             for (std::size_t i = 0; i < kTimedServices + kMaxLookupKeys - 1; ++i) {
                 r["services"]["test.s" + std::to_string(i) + "@0"] = {0, 0, 1, 1};
             }
         })},
        {"a bad between", spoiled([](json& r) { r["between"]["praenora.python@0"] = "1"; })},
        {"too many betweens", spoiled([](json& r) {
             // Beside the sample's one key.
             for (std::size_t i = 0; i < kTimedServices + kMaxLookupKeys; ++i) {
                 r["between"]["test.s" + std::to_string(i) + "@0"] = {0, 0, 1, 1};
             }
         })},
        {"events not an array", spoiled([](json& r) { r["events"] = json::object(); })},
        {"more events than the cap", spoiled([](json& r) {
             const json one = r["events"][1];
             r["events"] = json::array();
             for (std::size_t i = 0; i <= kMaxTimedEventsPerCall; ++i) {
                 r["events"].push_back(one);
             }
         })},
        {"an event reversed", spoiled([](json& r) {
             r["events"][1] = {
                 "praenora.simulation.run", "praenora.simulation@0", 3000, 2000, false, false};
         })},
        {"an event of five", spoiled([](json& r) {
             r["events"][1] = {"praenora.simulation.run", "praenora.simulation@0", 1, 2, false};
         })},
        {"an event without a name", spoiled([](json& r) {
             r["events"][1] = {"", "praenora.simulation@0", 1, 2, false, false};
         })},
        {"an event's name too long", spoiled([](json& r) {
             r["events"][1] = {std::string(129, 'e'), "praenora.simulation@0", 1, 2, false, false};
         })},
        {"a call event of a service that is not timed", spoiled([](json& r) {
             r["events"][1] = {"praenora.simulation.run", "test.other@1", 1, 2, false, false};
         })},
        {"a call event named after another service", spoiled([](json& r) {
             r["events"][1] = {"praenora.python.call", "praenora.simulation@0", 1, 2, false, false};
         })},
        {"an event's key bad",
         spoiled([](json& r) { r["events"][0] = {kLookupEvent, "nokey", 1, 2, false, true}; })},
        {"an event's flag a number", spoiled([](json& r) {
             r["events"][1] = {"praenora.simulation.run", "praenora.simulation@0", 1, 2, 0, false};
         })},
        {"an event's instant negative", spoiled([](json& r) {
             r["events"][1] = {
                 "praenora.simulation.run", "praenora.simulation@0", -1, 2, false, false};
         })},
        {"dropped negative", spoiled([](json& r) { r["dropped"] = -1; })},
        {"dropped fractional", spoiled([](json& r) { r["dropped"] = 0.5; })},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.what);
        std::string problem;
        EXPECT_FALSE(decode_timing_report(c.payload, problem).has_value());
        EXPECT_FALSE(problem.empty());
    }
    // The sample itself, unspoiled, is a report.
    std::string problem;
    EXPECT_TRUE(decode_timing_report(sample_report().dump(), problem).has_value()) << problem;
}

TEST(TimingReport, ReadsTheKeysOfEveryTimedServiceAndTheOthers) {
    // A report may hold the key of each timed service (the simulation, the model conversion, the
    // Python, the simulation core and the array store services) and kMaxLookupKeys others, in its
    // services and in its calls between; its events name the functions of each service.
    const std::vector<std::string> timed = {"praenora.array-store@0", "praenora.model-conversion@0",
                                            "praenora.python@0", "praenora.sim-core@0",
                                            "praenora.simulation@0"};
    ASSERT_EQ(timed.size(), kTimedServices);
    json report = sample_report();
    for (const std::string& key : timed) {
        report["services"][key] = {1, 10, 1, 5};
        report["between"][key] = {1, 10, 1, 5};
    }
    report["services"].erase("test.other@1");
    for (std::size_t i = 0; i < kMaxLookupKeys; ++i) {
        report["services"]["test.key" + std::to_string(i) + "@0"] = {0, 0, 1, 1};
        report["between"]["test.key" + std::to_string(i) + "@0"] = {0, 0, 1, 1};
    }
    const std::string key = "praenora.sim-core@0";
    report["events"] = json::array({
        json::array({"praenora.sim-core.describe", key, 1000, 1100, false, false}),
        json::array({"praenora.sim-core.simulate", key, 2000, 3000, false, false}),
        json::array({kLookupEvent, key, 500, 600, false, true}),
    });
    std::string problem;
    const std::optional<TimingReport> read = decode_timing_report(report.dump(), problem);
    ASSERT_TRUE(read.has_value()) << problem;
    EXPECT_EQ(read->call.services.size(), kTimedServices + kMaxLookupKeys);
    EXPECT_EQ(read->between.size(), kTimedServices + kMaxLookupKeys);
    ASSERT_EQ(read->call.events.size(), 3u);
    EXPECT_EQ(read->call.events[1].name, "praenora.sim-core.simulate");
    EXPECT_EQ(read->call.events[1].service, "praenora.sim-core@0");

    // One more key is too many; calls of a service that is not timed are refused, and so are
    // events whose name is another service's function.
    json more = report;
    more["services"]["test.more@0"] = {0, 0, 1, 1};
    EXPECT_FALSE(decode_timing_report(more.dump(), problem).has_value());
    json mixed = report;
    mixed["events"][1][0] = "praenora.simulation.run";
    EXPECT_FALSE(decode_timing_report(mixed.dump(), problem).has_value());
}

TEST(TimingReport, ReadsAmountsUpToTheirLargest) {
    // A report's times may be as large as 2^63 - 1, its counts as 2^53 - 1 (the largest count of a
    // status snapshot), one beyond is refused; and it may hold as many keys as an instance counts
    // (the timed services' and 64 others). What adds them up saturates, and the keys count under
    // the step's cap (instance/service_timing.hpp, admit_reported_keys()).
    constexpr std::uint64_t time = (std::uint64_t{1} << 63) - 1;
    constexpr std::uint64_t count = (std::uint64_t{1} << 53) - 1;
    json report = sample_report();
    report["services"]["praenora.simulation@0"] = {count, time, count, time};
    report["between"]["praenora.python@0"] = {count, time, count, time};
    for (int i = 0; i < 64; ++i) {
        report["between"]["test.key" + std::to_string(i) + "@0"] = {0, 0, count, time};
    }
    report["dropped"] = count;
    std::string problem;
    const std::optional<TimingReport> read = decode_timing_report(report.dump(), problem);
    ASSERT_TRUE(read.has_value()) << problem;
    const ServiceTimings& simulation = read->call.services.at(0).second;
    EXPECT_EQ(read->call.services.at(0).first, "praenora.simulation@0");
    EXPECT_EQ(simulation.calls, count);
    EXPECT_EQ(simulation.total_ns, static_cast<std::int64_t>(time));
    EXPECT_EQ(simulation.lookups, count);
    EXPECT_EQ(read->between.size(), 65u);
    EXPECT_EQ(read->call.dropped, count);

    for (const char* what : {"calls", "lookups", "dropped"}) {
        SCOPED_TRACE(what);
        json beyond = report;
        if (std::string(what) == "dropped") {
            beyond["dropped"] = count + 1;
        } else {
            beyond["services"]["praenora.simulation@0"][what == std::string("calls") ? 0 : 2] =
                count + 1;
        }
        EXPECT_FALSE(decode_timing_report(beyond.dump(), problem).has_value());
        EXPECT_NE(problem.find("2^53 - 1"), std::string::npos) << problem;
    }

    // The module host writes a count beyond it as the largest.
    CallTiming call = sample_call();
    call.services[0].second.calls = std::uint64_t{1} << 60;
    call.dropped = std::uint64_t{1} << 60;
    const json written = json::parse(encode_timing_report(call, {}, kMaxTimingReportBytes));
    EXPECT_EQ(written.at("services").at("praenora.simulation@0").at(0), count);
    EXPECT_EQ(written.at("dropped"), count);
}

TEST(TimingReport, EventsThatDoNotFitAreDropped) {
    // 4096 lookups of a service whose name is 256 bytes long take more than a frame's 1 MiB: the
    // report holds as many as fit, and counts the others as dropped.
    CallTiming call;
    call.module_start = at(1);
    call.module_end = at(2);
    call.dropped = 5;
    const std::string key = std::string(256, 'n') + "@7";
    for (std::size_t i = 0; i < kMaxTimedEventsPerCall; ++i) {
        call.events.push_back(event(kLookupEvent, key, 1, 2, false, true));
    }
    const std::string text = encode_timing_report(call, {}, kMaxTimingReportBytes);
    EXPECT_LE(text.size(), kMaxTimingReportBytes);
    std::string problem;
    const auto report = decode_timing_report(text, problem);
    ASSERT_TRUE(report.has_value()) << problem;
    EXPECT_GT(report->call.events.size(), 0u);
    EXPECT_LT(report->call.events.size(), kMaxTimedEventsPerCall);
    EXPECT_EQ(report->call.events.size() + report->call.dropped, kMaxTimedEventsPerCall + 5);
    // A report that does not fit even without its events is none.
    EXPECT_EQ(encode_timing_report(call, {}, 10), "");
}

TEST(TimingReport, NamesThatAreNotUtf8AreReplaced) {
    // A module may look up any bytes: in a report a byte that is not UTF-8 becomes U+FFFD, so a
    // name of 256 such bytes, the longest that is counted, becomes 768 bytes, which is read.
    CallTiming call;
    const std::string key = std::string(256, '\xFF') + "@0";
    call.services = {{key, used(0, 0, 1, 10)}};
    std::string problem;
    const auto report =
        decode_timing_report(encode_timing_report(call, {}, kMaxTimingReportBytes), problem);
    ASSERT_TRUE(report.has_value()) << problem;
    ASSERT_EQ(report->call.services.size(), 1u);
    std::string replaced;
    for (int i = 0; i < 256; ++i) {
        replaced += "\xEF\xBF\xBD";
    }
    EXPECT_EQ(report->call.services[0].first, replaced + "@0");
}

TEST(TimingReport, PlacesInstantsWithinTheWindow) {
    // Within the window: as they are.
    CallTiming inside;
    inside.module_start = at(2000);
    inside.module_end = at(5000);
    inside.events = {event("praenora.simulation.run", "praenora.simulation@0", 2500, 3000)};
    EXPECT_TRUE(place_timing_report(inside, at(1000), at(9000)));
    EXPECT_EQ(inside.module_start, at(2000));
    EXPECT_EQ(inside.module_end, at(5000));
    EXPECT_EQ(inside.events[0].start, at(2500));
    EXPECT_FALSE(inside.estimated);

    // Outside it: the same durations, ending at the window's end, and estimated.
    CallTiming outside;
    outside.module_start = at(100000);
    outside.module_end = at(103000);
    outside.events = {event("praenora.simulation.run", "praenora.simulation@0", 99000, 101000)};
    EXPECT_TRUE(place_timing_report(outside, at(1000), at(9000)));
    EXPECT_EQ(outside.module_start, at(6000));
    EXPECT_EQ(outside.module_end, at(9000));
    EXPECT_EQ(outside.events[0].start, at(5000));
    EXPECT_EQ(outside.events[0].end, at(7000));
    EXPECT_TRUE(outside.estimated);

    // An event far from the module span saturates at the clock's limit instead of overflowing.
    CallTiming far;
    far.module_start = at(0);
    far.module_end = at(10);
    const std::int64_t last = std::numeric_limits<std::int64_t>::max();
    far.events = {event("praenora.simulation.run", "praenora.simulation@0", last - 5, last)};
    EXPECT_TRUE(place_timing_report(far, at(1000000), at(2000000)));
    EXPECT_EQ(far.module_end, at(2000000));
    EXPECT_EQ(ns_of(far.events[0].end), last);
    EXPECT_EQ(ns_of(far.events[0].start), last);

    // Longer than the window: refused, and left as it was.
    CallTiming longer;
    longer.module_start = at(100000);
    longer.module_end = at(110000);
    EXPECT_FALSE(place_timing_report(longer, at(1000), at(9000)));
    EXPECT_EQ(longer.module_start, at(100000));
    EXPECT_FALSE(longer.estimated);

    // No module span: nothing to place.
    CallTiming none;
    EXPECT_TRUE(place_timing_report(none, at(1000), at(9000)));
    EXPECT_FALSE(none.module_start.has_value());
    EXPECT_FALSE(none.estimated);
}
