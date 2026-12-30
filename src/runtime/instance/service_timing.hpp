// Timing the calls a module makes to the public runtime services praenora.simulation@0,
// praenora.model-conversion@0, praenora.python@0, praenora.sim-core@0 and praenora.array-store@0
// (docs/specs/runtime-services.md#timing): the forwarding tables a module is served in place of
// its providers' tables, whose functions read the clock before and after they call the provider's
// and charge the time to a module instance; and each instance's TimingState, which keeps what was
// charged to it, for its calls (CallTiming::services and CallTiming::events) and between them.
//
// Which instance a call through a forwarding table is charged to, in this order:
//   1. the instance whose call into the module is in flight on the calling thread: CurrentCall,
//      which the instance's worker thread (or a module host's call thread) sets around each of the
//      module's functions;
//   2. otherwise the instance that the function's host argument names (timing_state_of()), else
//      the one that the handle it works on (a session, a plan, a Python object, a reader or a
//      writer) was charged to when it was made; the call goes to that instance's call in flight if
//      it has one, else to its between-calls totals;
//   3. otherwise none: the call is forwarded and not counted (describe() from a thread of the
//      module's own, or a handle whose instance is gone).
// So a handle that one instance made and another instance's call uses on its worker thread is
// charged to the instance that called it.
//
// A forwarded call's time leaves out the forwarded calls made inside it on the same thread (a
// Python module's praenora.python.call whose provider runs the module's code, which calls
// praenora.sim-core.simulate): the forwarding table's functions keep a per-thread link to the
// call whose provider's function is running, each call charges its span less the whole spans of
// the calls made inside it (never below 0), and each is counted. So each service's totals hold
// its own time, and the totals of the calls made on one thread are not above the outermost of
// them (the module's other threads' calls add theirs, which can pass the call's window); the
// events keep their whole spans, nested in time. A lookup through get_service made inside a
// forwarded call is left out of that call's time too (leave_out_of_open_call()), so that it stays
// in the module's own time.
//
// Lifetimes keep the services' contract: a table lives until the process ends. One forwarding
// table is made per provider table and process, on first use, and never freed. The handles a
// forwarding table returns are the runtime's: each holds the provider's handle, the provider's
// table and the TimingState it was charged to, which it keeps alive (so a handle used after its
// instance is gone reaches no freed memory, and counts nowhere); it is freed by the matching close
// or release function, and a handle never closed stays, as the provider's own does. The kernel
// that open_kernel() fills is the provider's, its functions are not timed, and close_kernel is the
// provider's own function. The buffers of the array store service, which a module may keep when its
// instance is gone, are the provider's too, and so is release. A handle is used only with the table
// that returned it.
//
// Cost: two reads of the steady clock and a few atomic additions per forwarded call; with timed
// events on (TimingState::begin_call()), one event appended under a short lock. No lock is held
// while a provider's function runs.
#ifndef PRAENORA_RUNTIME_INSTANCE_SERVICE_TIMING_HPP
#define PRAENORA_RUNTIME_INSTANCE_SERVICE_TIMING_HPP

#include "instance/call_timing.hpp"

#include <praenora/runtime/status.hpp>
#include <praenora/sdk/abi.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace praenora::detail {

// The most timed events (service calls and lookups together) one call keeps; more are counted in
// CallTiming::dropped. The totals are never capped.
constexpr std::size_t kMaxTimedEventsPerCall = 4096;

// The lookups an instance's timing state counts: of a name at most this long, and of at most this
// many keys besides those of the timed services (instance/service_timing.hpp, add_lookup()).
constexpr std::size_t kMaxLookupNameBytes = 256;
constexpr std::size_t kMaxLookupKeys = 64;

// The services whose provider tables are forwarded and timed.
enum class TimedService : std::size_t {
    simulation,
    model_conversion,
    python,
    sim_core,
    array_store
};
constexpr std::size_t kTimedServices = 5;

// The key of `service`: "praenora.simulation@0", "praenora.model-conversion@0",
// "praenora.python@0", "praenora.sim-core@0" or "praenora.array-store@0".
const char* timed_service_key(TimedService service) noexcept;

// The timed service that `name` at `major` is, if it is one.
std::optional<TimedService> timed_service_of(std::string_view name, std::uint32_t major) noexcept;
// Whether `name` at `major` is one of the timed services.
bool is_timed_service(std::string_view name, std::uint32_t major) noexcept;

// What one module instance used of its services, through the forwarding tables and its host API's
// get_service, as it is charged to the instance (see above): per service key, the calls and their
// time and the lookups and theirs, for the call in flight and between calls, and, during a call
// with timed events, each service call and lookup with its instants.
//
// Owned by std::shared_ptr: by the instance's host context and by the handles charged to it. The
// totals of a call run from begin_call() to end_call(), which the instance makes on its controlling
// thread around each call (once the call returned or was abandoned); what is charged at any other
// time, from any thread, goes to the between-calls totals, never into a call that ended.
// Thread-safe.
class TimingState : public std::enable_shared_from_this<TimingState> {
public:
    TimingState() = default;
    TimingState(const TimingState&) = delete;
    TimingState& operator=(const TimingState&) = delete;

    // A call into the module begins: what is charged from now on is the call's, until end_call().
    // With `events`, each service call and lookup charged to it is also kept as a timed event (at
    // most kMaxTimedEventsPerCall; the rest are counted as dropped).
    void begin_call(bool events) noexcept;
    // The call has ended: what was charged to it (CallTiming::services, sorted by key; its events
    // in the order they ended, and how many were dropped). What is charged from now on goes to the
    // between-calls totals. Out of memory, what could not be kept is lost.
    CallTiming end_call() noexcept;
    // What was charged between calls since the last take, by service key, with what
    // add_between_calls() added; during a call, only what was charged before it began. Throws
    // std::bad_alloc (and then keeps what it holds).
    std::map<std::string, ServiceTimings> take_between_calls();
    // Adds the services of `timing`, a call whose result nobody reports (diagnostics, for
    // example), to the between-calls totals. Out of memory, they are lost.
    void add_between_calls(const CallTiming& timing) noexcept;

    // One call of the forwarding table's function `function` (its name, such as
    // "praenora.simulation.simulate", a string that lives for the process) of `service`, from
    // `start` to `end`, whose own time is `charged_ns` (its span less the forwarded calls made
    // inside it on its thread, see above): the service's totals gain `charged_ns` (never below 0),
    // its event keeps `start` and `end`; `other_thread`: made on another thread than the call's
    // (the instance was charged by rule 2). Nothing once retired.
    void add_call(TimedService service, const char* function, Clock::time_point start,
                  Clock::time_point end, std::int64_t charged_ns, bool other_thread) noexcept;
    // One lookup through the host API's get_service of the service `name` at `major` (key
    // `<name>@<major>`), from `start` to `end`, and whether a table was provided; `other_thread`
    // as for add_call(). Counted under its key, unless the name is longer than
    // kMaxLookupNameBytes, or the instance has looked up kMaxLookupKeys other keys than those of
    // the timed services before. Nothing once retired. Out of memory, the lookup is lost.
    void add_lookup(std::string_view name, std::uint32_t major, Clock::time_point start,
                    Clock::time_point end, bool provided, bool other_thread) noexcept;
    // Whether what a module host reported of the service key `key` (`<name>@<major>`) is counted,
    // under the caps of add_lookup(), which this instance's lookups and every report of it share:
    // the key of a timed service always; another key when its name is at most kMaxLookupNameBytes
    // long, each U+FFFD in it counted as the one byte it stands for (reported_name_bytes()), and it
    // is one of the kMaxLookupKeys other keys counted so far, or one more fits (it is then
    // counted from now on). False once retired, and out of memory for a key not counted yet.
    bool admit_reported_key(std::string_view key) noexcept;

    // The instance is gone: nothing is charged to it from now on. Its handles still work.
    void retire() noexcept;

private:
    struct Totals {
        std::atomic<std::uint64_t> calls{0};
        std::atomic<std::int64_t> ns{0};
    };
    struct Count {
        std::uint64_t calls = 0;
        std::int64_t ns = 0;
    };

    // What the totals gained since they were last handed out, per timed service; the caller holds
    // `mutex_`.
    std::array<Count, kTimedServices> gained() const noexcept;
    // Hands out `gained` (what gained() returned); the caller holds `mutex_`.
    void hand_out(const std::array<Count, kTimedServices>& gained) noexcept;
    // Keeps `event` among the call's events, or counts it as dropped beyond the cap; the caller
    // holds `mutex_`, during a call that keeps events.
    void keep_event(TimedEvent&& event) noexcept;

    std::atomic<bool> retired_{false};
    std::atomic<bool> events_{false};           // whether the call in flight keeps events
    std::array<Totals, kTimedServices> totals_; // every call charged, since the beginning

    std::mutex mutex_; // guards the members below
    std::array<Count, kTimedServices> handed_{};  // the totals as last handed out
    std::array<Count, kTimedServices> between_{}; // what the timed services gained between calls
    std::map<std::string, ServiceTimings, std::less<>> between_lookups_; // by key
    std::set<std::string, std::less<>> lookup_keys_; // the other keys counted so far
    bool in_call_ = false;                           // between begin_call() and end_call()
    CallTiming call_; // the call in flight's lookups and events
};

// The length of a service's name in a module host's report as the module host measured it, before
// it wrote each byte that is not UTF-8 as U+FFFD: its bytes, each U+FFFD counted as one.
std::size_t reported_name_bytes(std::string_view name) noexcept;

// Lets in the service keys of a module host's report of a call, `call` (its services and timed
// events) and `between` (what its module used between calls), through `state`'s caps
// (TimingState::admit_reported_key(), keys of `call` first); without a state, only the keys of
// the timed services. What a key left out holds is removed: its entries, and the lookup events of
// `call` whose key is not among its services then (as a lookup of such a key is not counted in
// the runtime's process either). Allocates nothing.
void admit_reported_keys(TimingState* state, CallTiming& call,
                         std::vector<std::pair<std::string, ServiceTimings>>& between) noexcept;

// Leaves the time from `start` to `end`, a lookup through the host API's get_service made on the
// calling thread, out of the forwarded call whose provider's function is running on it, if one is
// (see above); the lookup itself is counted by TimingState::add_lookup().
void leave_out_of_open_call(Clock::time_point start, Clock::time_point end) noexcept;

// Names the timing state of the module instance whose call is in flight on the calling thread,
// for as long as it exists: rule 1 above. `state` must outlive it. Not copyable; nests.
class CurrentCall {
public:
    explicit CurrentCall(TimingState& state) noexcept;
    ~CurrentCall();
    CurrentCall(const CurrentCall&) = delete;
    CurrentCall& operator=(const CurrentCall&) = delete;

    // The calling thread's, or nullptr outside every CurrentCall.
    static TimingState* current() noexcept;

private:
    TimingState* previous_;
};

// Names `state` as the timing state of the instance whose host API is `host`, for
// timing_state_of(), until forget_timing_state(host); a later registration of `host` replaces it.
// The runtime's process registers each module instance's host API; a module host registers its
// own. Throws std::bad_alloc.
void register_timing_state(const praenora_host_api* host,
                           const std::shared_ptr<TimingState>& state);
void forget_timing_state(const praenora_host_api* host) noexcept;
// The timing state registered for `host`, or none (also for NULL, and once the state is gone).
std::shared_ptr<TimingState> timing_state_of(const praenora_host_api* host) noexcept;

// The table to serve for service `name` at `major`, which the provider's `provider_table` offers:
// this process's forwarding table of it, for each TimedService when the table's header is exactly
// the one this build's header describes (abi_major the service's major, abi_minor this build's
// minor, struct_size this build's size, reserved 0); otherwise, and when it cannot be made (out
// of memory), `provider_table` itself, so that the provider's time counts as the module's.
const void* timed_service_table(std::string_view name, std::uint32_t major,
                                const void* provider_table) noexcept;

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_INSTANCE_SERVICE_TIMING_HPP
