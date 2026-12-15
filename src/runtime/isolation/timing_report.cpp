#include "isolation/timing_report.hpp"

#include "core/saturating.hpp"
#include "document/json_util.hpp"
#include "instance/service_timing.hpp"

#include <praenora/runtime/error.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <limits>
#include <system_error>

namespace praenora::detail {

namespace {

using nlohmann::json;

constexpr std::int64_t kLargest = std::numeric_limits<std::int64_t>::max();

// The longest name in a service key of a report: a counted lookup's name is at most
// kMaxLookupNameBytes, and each of its bytes that is not UTF-8 travels as U+FFFD, three bytes.
constexpr std::size_t kMaxReportedNameBytes = 3 * kMaxLookupNameBytes;

// The most keys a report's services or between-calls usage may hold: those of the timed services
// and the other keys a timing state counts.
constexpr std::size_t kMaxReportedKeys = kTimedServices + kMaxLookupKeys;

// The longest end of a report: `],"dropped":` and a number of up to 20 digits, then `}`.
constexpr std::size_t kMaxTailBytes = 12 + 20 + 1;

std::int64_t nanoseconds_of(Clock::time_point instant) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(instant.time_since_epoch()).count();
}

Clock::time_point instant_of(std::int64_t ns) {
    return Clock::time_point(
        std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(ns)));
}

std::string dumped(const json& value) {
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

json usage_of(const ServiceTimings& used) {
    return json::array({std::min(used.calls, kMaxCount), used.total_ns,
                        std::min(used.lookups, kMaxCount), used.lookup_ns});
}

// A count or a number of nanoseconds of a report: an integer from 0 to 2^63 - 1.
std::optional<std::int64_t> amount_of(const json& value) {
    if (!value.is_number_unsigned() ||
        value.get<std::uint64_t>() > static_cast<std::uint64_t>(kLargest)) {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(value.get<std::uint64_t>());
}

// A count of a report: an integer from 0 to kMaxCount (2^53 - 1), the largest count the status
// snapshot and the run record hold.
std::optional<std::uint64_t> count_of(const json& value) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > kMaxCount) {
        return std::nullopt;
    }
    return value.get<std::uint64_t>();
}

// A service key of a report, `<name>@<major>`: the name and the major, or nullopt.
std::optional<std::pair<std::string_view, std::uint32_t>> key_of(std::string_view key) {
    const std::string_view::size_type at = key.rfind('@');
    if (at == std::string_view::npos || at == 0 || at > kMaxReportedNameBytes ||
        at + 1 == key.size() || (key[at + 1] == '0' && at + 2 != key.size())) {
        return std::nullopt;
    }
    std::uint32_t major = 0;
    const char* first = key.data() + at + 1;
    const char* last = key.data() + key.size();
    const auto [end, error] = std::from_chars(first, last, major);
    if (error != std::errc() || end != last) {
        return std::nullopt;
    }
    return std::make_pair(key.substr(0, at), major);
}

// Reads a report's services or between-calls usage (`what`) into `out`, sorted by key.
bool read_usage(const json& value, const char* what,
                std::vector<std::pair<std::string, ServiceTimings>>& out, std::string& problem) {
    if (!value.is_object()) {
        problem = std::string("its ") + what + " are not an object";
        return false;
    }
    if (value.size() > kMaxReportedKeys) {
        problem = std::string("its ") + what + " name " + std::to_string(value.size()) +
                  " services, more than " + std::to_string(kMaxReportedKeys);
        return false;
    }
    for (const auto& [key, used] : value.items()) {
        const auto parts = key_of(key);
        if (!parts) {
            problem = std::string("its ") + what + " name a service that is not <name>@<major>";
            return false;
        }
        if (!used.is_array() || used.size() != 4) {
            problem = std::string("its ") + what +
                      " of a service are not [calls, total_ns, "
                      "lookups, lookup_ns]";
            return false;
        }
        const std::optional<std::uint64_t> calls = count_of(used[0]);
        const std::optional<std::int64_t> total = amount_of(used[1]);
        const std::optional<std::uint64_t> lookups = count_of(used[2]);
        const std::optional<std::int64_t> lookup_ns = amount_of(used[3]);
        if (!calls || !lookups) {
            problem = std::string("its ") + what +
                      " of a service hold a count that is not an integer from 0 to 2^53 - 1";
            return false;
        }
        if (!total || !lookup_ns) {
            problem = std::string("its ") + what +
                      " of a service hold a time that is not an integer from 0 to 2^63 - 1";
            return false;
        }
        if ((*calls != 0 || *total != 0) && !is_timed_service(parts->first, parts->second)) {
            problem = std::string("its ") + what + " count calls of a service that is not timed";
            return false;
        }
        ServiceTimings timings;
        timings.calls = *calls;
        timings.total_ns = *total;
        timings.lookups = *lookups;
        timings.lookup_ns = *lookup_ns;
        out.emplace_back(key, timings); // an object's items come sorted by key
    }
    return true;
}

// Reads one event of a report.
bool read_event(const json& value, TimedEvent& event, std::string& problem) {
    if (!value.is_array() || value.size() != 6 || !value[0].is_string() || !value[1].is_string() ||
        !value[4].is_boolean() || !value[5].is_boolean()) {
        problem = "an event is not [name, service, start_ns, end_ns, other_thread, provided]";
        return false;
    }
    const std::string& name = value[0].get_ref<const std::string&>();
    const std::string& service = value[1].get_ref<const std::string&>();
    const auto start = amount_of(value[2]);
    const auto end = amount_of(value[3]);
    if (!start || !end) {
        problem = "an event has an instant that is not an integer from 0 to 2^63 - 1";
        return false;
    }
    if (*end < *start) {
        problem = "an event ends before it starts";
        return false;
    }
    if (name.empty() || name.size() > kMaxTimedEventNameBytes) {
        problem = "an event has a name of " + std::to_string(name.size()) + " bytes";
        return false;
    }
    const auto parts = key_of(service);
    if (!parts) {
        problem = "an event names a service that is not <name>@<major>";
        return false;
    }
    if (name != kLookupEvent) {
        // A call through a forwarding table: a function of a timed service.
        if (!is_timed_service(parts->first, parts->second) ||
            name.compare(0, parts->first.size(), parts->first) != 0 ||
            name.size() <= parts->first.size() + 1 || name[parts->first.size()] != '.') {
            problem = "an event is neither a lookup nor a call of a timed service's function";
            return false;
        }
    }
    event.name = name;
    event.service = service;
    event.start = instant_of(*start);
    event.end = instant_of(*end);
    event.other_thread = value[4].get<bool>();
    event.provided = value[5].get<bool>();
    return true;
}

// `instant` moved by `shift` nanoseconds, within the instants a report may give (0 to 2^63 - 1).
Clock::time_point shifted(Clock::time_point instant, std::int64_t shift) noexcept {
    const std::int64_t ns = nanoseconds_of(instant);
    std::int64_t moved = 0;
    if (shift >= 0) {
        moved = ns > kLargest - shift ? kLargest : ns + shift;
    } else {
        moved = ns < -shift ? 0 : ns + shift;
    }
    return instant_of(moved);
}

} // namespace

std::string encode_timing_report(const CallTiming& call,
                                 const std::map<std::string, ServiceTimings>& between,
                                 std::size_t limit) {
    json module = nullptr;
    if (call.module_start && call.module_end) {
        module = json::array({std::max<std::int64_t>(nanoseconds_of(*call.module_start), 0),
                              std::max<std::int64_t>(nanoseconds_of(*call.module_end), 0)});
    }
    json services = json::object();
    for (const auto& [key, used] : call.services) {
        services[key] = usage_of(used);
    }
    json usage = json::object();
    for (const auto& [key, used] : between) {
        usage[key] = usage_of(used);
    }
    // Built by hand, so that the events are added as long as they fit: each one is written whole
    // or counted as dropped.
    std::string text = "{\"module\":" + dumped(module) + ",\"services\":" + dumped(services) +
                       ",\"between\":" + dumped(usage) + ",\"events\":[";
    if (text.size() + kMaxTailBytes > limit) {
        return std::string();
    }
    std::uint64_t kept = 0;
    for (const TimedEvent& event : call.events) {
        const std::string line = dumped(json::array(
            {event.name, event.service, std::max<std::int64_t>(nanoseconds_of(event.start), 0),
             std::max<std::int64_t>(nanoseconds_of(event.end), 0), event.other_thread,
             event.provided}));
        const std::size_t needed = line.size() + (kept > 0 ? 1 : 0);
        if (text.size() + needed + kMaxTailBytes > limit) {
            break;
        }
        if (kept > 0) {
            text += ',';
        }
        text += line;
        ++kept;
    }
    const std::uint64_t dropped = add_count(call.dropped, call.events.size() - kept);
    text += "],\"dropped\":" + std::to_string(dropped) + "}";
    return text;
}

std::optional<TimingReport> decode_timing_report(std::string_view payload, std::string& problem) {
    json document;
    try {
        document = parse_json_text(payload, "the timing report");
    } catch (const Error& error) {
        problem = std::string("it is not JSON: ") + error.what();
        return std::nullopt;
    }
    if (!document.is_object()) {
        problem = "it is not a JSON object";
        return std::nullopt;
    }
    for (const char* member : {"module", "services", "between", "events", "dropped"}) {
        if (!document.contains(member)) {
            problem = std::string("it has no member ") + member;
            return std::nullopt;
        }
    }
    if (document.size() != 5) {
        problem = "it has members it should not have";
        return std::nullopt;
    }
    TimingReport report;
    const json& module = document.at("module");
    if (!module.is_null()) {
        if (!module.is_array() || module.size() != 2) {
            problem = "its module span is not [start_ns, end_ns]";
            return std::nullopt;
        }
        const auto start = amount_of(module[0]);
        const auto end = amount_of(module[1]);
        if (!start || !end) {
            problem = "its module span has an instant that is not an integer from 0 to 2^63 - 1";
            return std::nullopt;
        }
        if (*end < *start) {
            problem = "its module span ends before it starts";
            return std::nullopt;
        }
        report.call.module_start = instant_of(*start);
        report.call.module_end = instant_of(*end);
    }
    if (!read_usage(document.at("services"), "services", report.call.services, problem) ||
        !read_usage(document.at("between"), "between-calls services", report.between, problem)) {
        return std::nullopt;
    }
    const json& events = document.at("events");
    if (!events.is_array()) {
        problem = "its events are not an array";
        return std::nullopt;
    }
    if (events.size() > kMaxTimedEventsPerCall) {
        problem = "it has " + std::to_string(events.size()) + " events, more than " +
                  std::to_string(kMaxTimedEventsPerCall);
        return std::nullopt;
    }
    report.call.events.reserve(events.size());
    for (const json& value : events) {
        TimedEvent event;
        if (!read_event(value, event, problem)) {
            return std::nullopt;
        }
        report.call.events.push_back(std::move(event));
    }
    const auto dropped = count_of(document.at("dropped"));
    if (!dropped) {
        problem = "its dropped count is not an integer from 0 to 2^53 - 1";
        return std::nullopt;
    }
    report.call.dropped = *dropped;
    return report;
}

bool place_timing_report(CallTiming& call, Clock::time_point window_start,
                         Clock::time_point window_end) noexcept {
    if (!call.module_start || !call.module_end) {
        return true;
    }
    if (*call.module_end - *call.module_start > window_end - window_start) {
        return false;
    }
    if (window_start <= *call.module_start && *call.module_end <= window_end) {
        return true; // the same clock: as they are
    }
    // Another clock: the module's duration, ending at the window's end, its events moved with it.
    const std::int64_t shift = nanoseconds_of(window_end) - nanoseconds_of(*call.module_end);
    const Clock::duration length = *call.module_end - *call.module_start;
    call.module_end = window_end;
    call.module_start = window_end - length;
    for (TimedEvent& event : call.events) {
        event.start = shifted(event.start, shift);
        event.end = shifted(event.end, shift);
    }
    call.estimated = true;
    return true;
}

} // namespace praenora::detail
