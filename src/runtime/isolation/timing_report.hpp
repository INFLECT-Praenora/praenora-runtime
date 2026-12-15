// The timing report of one call into a module in a module host (FrameKind::timing,
// docs/specs/process-isolation.md#timing-reports): what the module host measured of the call, on
// its own steady clock, which it sends just before the call's result. The module host encodes it
// (encode_timing_report()); the runtime, for which it is untrusted input, reads and checks it
// (decode_timing_report()) and places its instants on its own clock (place_timing_report()).
//
// The payload is JSON:
//   {"module": [start_ns, end_ns] or null,
//    "services": {"<name>@<major>": [calls, total_ns, lookups, lookup_ns], ...},
//    "between": {"<name>@<major>": [calls, total_ns, lookups, lookup_ns], ...},
//    "events": [[name, service, start_ns, end_ns, other_thread, provided], ...],
//    "dropped": n}
// `module`: the instants the module's function was entered and left, in nanoseconds since the
// module host's steady clock's epoch; null when no function of the module was called (the module
// host refused the call). `services`: what the module used of its services during the call, as
// CallTiming::services; `between`: what it used between its calls since the module host's last
// report; `events`: the call's timed events (CallTiming::events), with their instants on the same
// clock; `dropped`: how many events there were beyond those, CallTiming::dropped. Each member is
// always written, and no other. Counts (calls, lookups, dropped) go up to 2^53 - 1, times and
// instants up to 2^63 - 1.
#ifndef PRAENORA_RUNTIME_ISOLATION_TIMING_REPORT_HPP
#define PRAENORA_RUNTIME_ISOLATION_TIMING_REPORT_HPP

#include "instance/call_timing.hpp"

#include <praenora/runtime/status.hpp>

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace praenora::detail {

// The longest name of a timed event a report may carry: a service function's or kLookupEvent.
inline constexpr std::size_t kMaxTimedEventNameBytes = 128;

// A report as the runtime reads it.
struct TimingReport {
    // The call: module_start and module_end on the module host's clock (both unset for a call
    // whose module function was not called), services, events (instants on the module host's
    // clock) and dropped; never estimated, without a process id.
    CallTiming call;
    // What the module used of its services between its calls, by key, sorted by key.
    std::vector<std::pair<std::string, ServiceTimings>> between;
};

// The payload of the timing frame of `call` (module_start and module_end on this process's clock,
// or unset when no function of the module was called) and of `between`, of at most `limit` bytes:
// the events that would not fit are left out and counted among the dropped ones, and a count
// beyond kMaxCount is written as kMaxCount. Empty when even the report without any event does not
// fit. Text that is not UTF-8 (a service's name as a module looked it up) is written with U+FFFD
// in its place. Throws std::bad_alloc.
std::string encode_timing_report(const CallTiming& call,
                                 const std::map<std::string, ServiceTimings>& between,
                                 std::size_t limit);

// Reads and checks the payload of a timing frame: nullopt, with the reason in `problem`, when it is
// not a report as encode_timing_report() writes it: not a JSON object of the five members (and no
// other) of the right types; an instant or a time that is negative or beyond 2^63 - 1, or a count
// (calls, lookups, dropped) beyond kMaxCount (2^53 - 1, the largest count of a status snapshot);
// a module span or an event that ends before it starts; a service key that is not `<name>@<major>`
// (a name of 1 to 3 * kMaxLookupNameBytes bytes, U+FFFD in place of a byte that was not UTF-8, and
// a decimal major that fits in 32 bits), or calls of a service that is not timed; more than
// kTimedServices + kMaxLookupKeys keys in `services` or in `between`; more than
// kMaxTimedEventsPerCall events; or an event that is not [name, service, start, end, other_thread,
// provided], with a name of 1 to kMaxTimedEventNameBytes bytes, kLookupEvent or the function of a
// timed service. These bound one report; the step's caps across its reports are applied after it
// (admit_reported_keys(), instance/service_timing.hpp), and its amounts are added up with
// saturating sums (core/saturating.hpp). Throws std::bad_alloc.
std::optional<TimingReport> decode_timing_report(std::string_view payload, std::string& problem);

// Places the instants of `call`, a report's call, on this process's clock, given the call's window
// as the runtime saw it, from just before it sent the call until it had the report: as they are
// when the module span lies within the window (the steady clock of macOS and Linux is the same
// in every process of the system); otherwise, keeping its duration, shifted so that the module
// span ends at `window_end`, its events shifted with it (saturating at the clock's limits), and
// `estimated` set. False, leaving `call` as it was, when the module span is longer than the
// window, which no module host's clock can give. Nothing (true) for a call without a module span.
bool place_timing_report(CallTiming& call, Clock::time_point window_start,
                         Clock::time_point window_end) noexcept;

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_ISOLATION_TIMING_REPORT_HPP
