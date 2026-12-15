// Where the time of one call into a module went, as the module's code measures it
// (loader/module_code.hpp): the instants the module's function was entered and left, the services
// it used meanwhile, and the timed events of the call. ModuleInstance hands it to the caller in
// CallResult::timing (instance/module_instance.hpp); the engine turns it into the parts of the
// step's invocations and lifecycle calls (engine/engine.hpp).
#ifndef PRAENORA_RUNTIME_INSTANCE_CALL_TIMING_HPP
#define PRAENORA_RUNTIME_INSTANCE_CALL_TIMING_HPP

#include "core/saturating.hpp"

#include <praenora/runtime/status.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace praenora::detail {

using Clock = std::chrono::steady_clock;

// The name of a lookup's timed event.
inline constexpr const char* kLookupEvent = "service.lookup";

// One timed event of a call: a call through a service's function (`name` the function's name), or
// a lookup of the service through the host API's get_service (`name` kLookupEvent), with the
// service's key (`<name>@<major>`), when it started and ended, whether it ran on a thread of the
// module other than the one the call runs on, and, for a lookup, whether a table was provided.
struct TimedEvent {
    std::string name;
    std::string service;
    Clock::time_point start, end;
    bool other_thread = false;
    bool provided = false;
};

// The timing of one call into a module's code. `module_start` and `module_end` are the instants
// the module's function was entered and left, both unset when the module's own time is unknown (a
// call that never returned, a crashed module host, code that measured nothing); `estimated` says
// they come from another clock than this process's (a module host's). `services` holds what the
// module used of each service during the call: one entry per service key, sorted by key (a vector,
// so that a call that uses no service allocates nothing; add_service_timings() keeps the order);
// `events` the call's timed events in the order they ended, and `dropped` how many more there were
// than were kept. `process_id`: the process the module ran in, when not this one.
struct CallTiming {
    std::optional<Clock::time_point> module_start, module_end;
    bool estimated = false;
    std::vector<std::pair<std::string, ServiceTimings>> services;
    std::vector<TimedEvent> events;
    std::uint64_t dropped = 0;
    std::optional<std::int64_t> process_id;
};

// Adds `delta`, field by field, to `total`, each sum stopping at its limit: 2^63 - 1 nanoseconds,
// kMaxCount calls and lookups (a module host's report may hold amounts that large).
inline void add_service_usage(ServiceTimings& total, const ServiceTimings& delta) noexcept {
    total.calls = add_count(total.calls, delta.calls);
    total.total_ns = saturating_add(total.total_ns, delta.total_ns);
    total.lookups = add_count(total.lookups, delta.lookups);
    total.lookup_ns = saturating_add(total.lookup_ns, delta.lookup_ns);
}

// Adds `delta`, field by field, to the entry of the service `key` in `timing.services`, each sum
// stopping at its limit (add_service_usage()); an entry that is not there yet is added in its place
// in the order of the keys.
inline void add_service_timings(CallTiming& timing, std::string_view key,
                                const ServiceTimings& delta) {
    auto& services = timing.services;
    auto entry = std::lower_bound(
        services.begin(), services.end(), key,
        [](const std::pair<std::string, ServiceTimings>& service, std::string_view wanted) {
            return std::string_view(service.first) < wanted;
        });
    if (entry == services.end() || std::string_view(entry->first) != key) {
        entry = services.emplace(entry, std::string(key), ServiceTimings{});
    }
    ServiceTimings& total = entry->second;
    add_service_usage(total, delta);
}

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_INSTANCE_CALL_TIMING_HPP
