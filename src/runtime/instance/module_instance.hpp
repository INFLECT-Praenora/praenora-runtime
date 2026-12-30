// One live instance of a module, bound to one workflow step: the lifecycle state machine, the
// host API the module sees, and the deadlines of its calls.
//
// Threading. Every call into the module (create through destroy, diagnostics and self_test
// included) runs on the instance's own worker thread (instance/worker.hpp), named
// praenora:<step>, never two at a time. One controlling thread makes the public calls, which block
// until the module returns or its time is up; request_cancel() and state() may be called from any
// thread. A control call made while another one is in progress is refused: create, initialize,
// invoke, finalize and self_test throw praenora::Error(INVALID_STATE), destroy() does nothing but
// log a warning, and diagnostics() returns nothing.
//
// The library. Before it is posted, every call takes a lease on its library's gate
// (loader/library_gate.hpp), shared by every load of the library in the process, and the module
// gives it back when it returns: an exclusive lease unless the manifest declares independent
// instances (features.concurrency "instance"), and always for self_test. So a call into a
// library that allows no concurrent calls waits while another run or contract-check session is
// calling it. The wait is not part of the call's deadline; the caller's stop flag ends it for a
// create, initialize or invoke (outcome cancelled, the module not called). A call that would have
// to wait for an abandoned call, which may still be running in the library, is refused instead
// (outcome refused, naming that call; logged as library.refused): the module is not called and
// the state stays as it was. An instance whose finalize or destroy is refused when it goes away
// is kept (logged as instance.kept): never destroyed or freed, its library pinned and its host
// API valid for the rest of the process, without runtime services.
//
// Cancellation is per call. The host API's cancel_requested() is nonzero only while the call in
// flight has passed its deadline or had a stop requested (request_cancel()) while it ran; every
// call starts with it clear, so the calls that follow a stop (finalize, destroy, diagnostics) run
// normally. Stopping before the next call is the caller's job; a caller's stop flag
// (InstanceOptions::stop_flag) also stops a create, initialize or invoke that starts while it is
// set, which closes the gap between the caller's last look at the flag and the call's start.
//
// Deadlines. A call gets `invoke_timeout` (invoke) or `lifecycle_timeout` (all others); a timeout
// of 0 or less means no deadline. When the deadline passes, cancel_requested() starts returning
// nonzero for that call and the caller waits `cancel_grace` more (no limit when it is 0 or less):
//   - the call returns within that time: outcome timed_out (whatever status it returned);
//   - it does not: outcome unresponsive. The instance is abandoned for good: its thread is
//     detached and keeps running the call, its library is pinned, and its host API stays valid
//     for the rest of the process, without runtime services. It is never finalized or destroyed.
//     Its lease is marked abandoned: the library refuses the calls that would wait for it until
//     the call returns, if ever.
//
// Service lookups. With InstanceOptions::record_lookups, the instance records the runtime-service
// lookups made while each of its calls is in flight, on any thread of the module: one
// ServiceLookup per service (name, major and whether provided) and call, in the order of each
// one's first lookup in that call, with the number of lookups and, for an invoke, its tick. A
// call's lookups are kept once the call returns or is abandoned (then those made before), until
// take_lookups(). Lookups made between calls are not recorded.
//
// Service time. The instance keeps what its module uses of its services
// (instance/service_timing.hpp): every lookup through get_service(), timed, and, with
// InstanceOptions::time_services, every call through the forwarding tables that get_service() then
// hands out for praenora.simulation@0, praenora.model-conversion@0, praenora.python@0,
// praenora.sim-core@0 and praenora.array-store@0. The worker thread names the instance's call as
// the calling thread's around each of the module's functions. What a call used, from any thread of
// the module, until the call returned (or was abandoned) is in its CallResult::timing; what was
// used at any other time is kept until take_services_between_calls(). Once the instance is gone,
// nothing is charged to it any more, also through the handles it made.
//
// States (praenora::StepState): loaded -> created -> ready -> finalized -> destroyed, `busy` while
// a call runs. A failed, timed-out or cancelled create, initialize or finalize leaves `failed`;
// invoke returns to `ready` whatever its outcome, so an initialized instance is always finalized
// at the end. Calls made in a state that does not allow them throw praenora::Error(INVALID_STATE).
//
// A module in a module host (LoadedModule::runs_in_child(), docs/specs/process-isolation.md).
// Every call goes through the module's code (loader/module_code.hpp) to the module host; the
// state machine, deadlines, stop flags, logging and lookup recording above are the same. What
// differs:
//   - unresponsive: the module host is killed and waited for, so the call returns; nothing is
//     detached, pinned, kept or marked abandoned (CallResult::details_json {"terminated": true}),
//     and the library can be loaded again at once;
//   - crashed: when the module host ends (a signal, an exit) or breaks its channel's protocol
//     during a call, or before it, the outcome is crashed and the state becomes `crashed`, for
//     good: no later call (finalize, destroy, diagnostics) reaches the module host;
//   - a successful destroy is followed by the module host's exit, which is waited for during the
//     lifecycle timeout before the module host is killed;
//   - a module host that the runtime killed for a stop before it had taken a call takes the
//     module's instance with it: release_terminated() then marks the instance destroyed without a
//     call, and the destructor finalizes and destroys nothing;
//   - self_test() is refused (UNSUPPORTED): the contract checks run modules in this process.
#ifndef PRAENORA_RUNTIME_INSTANCE_MODULE_INSTANCE_HPP
#define PRAENORA_RUNTIME_INSTANCE_MODULE_INSTANCE_HPP

#include "instance/call_timing.hpp"
#include "instance/services.hpp"
#include "loader/library_gate.hpp"
#include "loader/loaded_module.hpp"

#include <praenora/runtime/options.hpp>
#include <praenora/runtime/status.hpp>
#include <praenora/sdk/abi.h>

#include <spdlog/logger.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace praenora::detail {

class InstanceWorker;
struct HostContext;

enum class CallOutcome { succeeded, failed, timed_out, cancelled, unresponsive, refused, crashed };

// "succeeded", "failed", "timed_out", "cancelled", "unresponsive", "refused" or "crashed".
std::string to_string(CallOutcome outcome);

// What one call into the module came to.
// - outcome: succeeded (status OK); cancelled (status CANCELLED, with a stop requested during that
//   call, or while it waited for the library, when the module was not called); failed (any other
//   status, or OK from a create that produced no instance, reported as INTERNAL); timed_out;
//   unresponsive (status is then PRAENORA_STATUS_TIMEOUT: the call never returned); refused (the
//   module was not called: an abandoned call that it would have to wait for may still be running
//   in the library; status INVALID_STATE, error_json a host error saying so, refused_by that
//   call); crashed (the module's module host ended or broke its channel: the call never
//   returned; status INTERNAL, output and error_json empty).
// - output: what the module wrote to the call's output sink (result, diagnostics);
//   error_json: what it wrote to its error sink (normally {"code","message","details"}).
// - duration: from the call being posted, once it had its lease, until the module returned (or,
//   when unresponsive, until the instance was abandoned); 0 when the module was not called.
// - called: whether the call reached the module.
// - library_wait: how long the caller spent at the library's gate (LibraryGate::acquire()), next to
//   nothing when the gate was free; also for a call that the gate refused or that a stop ended
//   while it waited.
// - waited: the instant the caller left the library's gate, on the caller's clock: the end of
//   library_wait, which began at waited - library_wait; the clock's epoch for a call that never
//   came to the gate.
// - posted, returned: the instants that `duration` runs between, on the caller's clock: when the
//   call was posted to the worker thread, and when the module returned (or the instance was
//   abandoned); both the clock's epoch when the module was not called.
// - timing: where the call's time went, as the module's code measured it (CodeStatus::timing), with
//   what the module used of its services during the call (its lookups and, with
//   InstanceOptions::time_services, its calls through the forwarding tables; their events with
//   InstanceOptions::timing_events). Its module instants are unset when the module's own time is
//   unknown: always for an unresponsive or crashed call, and for code that measured nothing (a
//   module host's, in this version).
struct CallResult {
    CallOutcome outcome = CallOutcome::succeeded;
    praenora_status status = PRAENORA_STATUS_OK;
    std::string output, error_json;
    std::chrono::nanoseconds duration{0};
    std::optional<LibraryCall> refused_by;
    bool called = false; // whether the call reached the module: false when refused, or stopped
                         // while it waited for its library
    // The runtime's details of how a call into a module host ended, a JSON object's text, or
    // empty: {"terminated": true} when it was unresponsive; for crashed {"phase", "signal",
    // "signal_name"}, {"phase", "exit_code"} or {"phase", "reason": "protocol"}.
    std::string details_json;
    std::chrono::nanoseconds library_wait{0};
    Clock::time_point waited{}, posted{}, returned{};
    CallTiming timing{};
};

struct InstanceOptions {
    std::string step; // the step id, used in logs and the worker's name
    // Who makes the calls, as a refusal names them to others: for example "step 'a' of workflow
    // test.chain@0.1.0" or "the contract checks". Empty: "step '<step>'".
    std::string caller;
    std::chrono::nanoseconds lifecycle_timeout{std::chrono::seconds(60)},
        invoke_timeout{std::chrono::seconds(300)}, cancel_grace{std::chrono::seconds(5)};
    // Receives the module's log messages, with the attributes praenora.run.fingerprint (when
    // set), praenora.tick (during an invocation), praenora.step and praenora.module
    // (name@version). Usually the logger module.<step>.
    // Without one, messages are dropped and log_enabled() reports 0.
    std::shared_ptr<spdlog::logger> logger;
    // The runtime's built-in services, served through get_service() to every module whatever its
    // manifest declares; NULL offers none. Must outlive the instance, or at least its abandonment
    // or withdraw_services(). A module in a module host is not offered them: it is served there.
    const ServiceRegistry* services = nullptr;
    // The provider services this instance's module may use: those its manifest declares that
    // resolved for the run (docs/specs/runtime-services.md). get_service() looks here first, then
    // in `services`. Provider tables live until the process ends; the instance keeps a copy. For a
    // module in a module host, empty: its providers are loaded there (ChildSettings::providers).
    ServiceRegistry provider_services;
    // Each of a call's sinks refuses writes beyond this many bytes with
    // PRAENORA_STATUS_RESOURCE_EXHAUSTED.
    std::size_t max_output_bytes = 256u << 20;
    // The run's fingerprint; when set, the module's log messages also carry the attribute
    // praenora.run.fingerprint.
    std::string run_fingerprint;
    // The caller's stop flag, or NULL; the engine passes the workflow's. A create, initialize or
    // invoke that starts while it is set is stopped at once, as if request_cancel() had come
    // during the call. finalize, destroy and diagnostics always start clear. Must outlive the
    // instance.
    const std::atomic<bool>* stop_flag = nullptr;
    // Whether to record the runtime-service lookups of each call, for take_lookups() (the engine
    // sets it when the run writes a message trace).
    bool record_lookups = false;
    // Whether get_service() hands out this process's forwarding tables of praenora.simulation@0,
    // praenora.model-conversion@0, praenora.python@0, praenora.sim-core@0 and
    // praenora.array-store@0, which time the calls through them (instance/service_timing.hpp), in
    // place of the providers' tables. The engine sets it; the contract checks hand out the
    // providers' tables.
    bool time_services = false;
    // Whether each call keeps the timed events of its service calls and lookups
    // (CallTiming::events; the engine sets it when the run writes a timing profile). Their totals
    // are kept either way.
    bool timing_events = false;
};

class ModuleInstance {
public:
    // Starts the worker thread; nothing is called in the module yet (state loaded). Throws
    // praenora::Error(INVALID_ARGUMENT) without a module.
    ModuleInstance(std::shared_ptr<LoadedModule> module, InstanceOptions options);
    // Finalizes the instance if it is ready, destroys it if it exists (each call bounded by the
    // lifecycle timeout and the cancellation grace), then joins the worker thread. An unresponsive
    // instance is left alone, and one whose finalize or destroy is refused is kept. Never throws.
    ~ModuleInstance();
    ModuleInstance(const ModuleInstance&) = delete;
    ModuleInstance& operator=(const ModuleInstance&) = delete;

    // In state loaded. The module's instance exists afterwards if create returned OK with one,
    // even after its deadline; then destroy() frees it later.
    CallResult create(const std::string& create_json);
    // In state created.
    CallResult initialize(const std::string& initialize_json);
    // In state ready. The module's log messages during the call carry `tick`.
    CallResult invoke(const std::string& invocation_json, std::uint64_t tick);
    // In state ready.
    CallResult finalize();
    // Calls the module's destroy() once, if its instance exists, and the state becomes destroyed.
    // Does nothing for an unresponsive or destroyed instance, or when no module instance exists;
    // while another call is in progress it does nothing but log a warning. Returns the call's
    // outcome: succeeded (or timed_out) once the instance is gone, also when there was nothing to
    // destroy; unresponsive; refused, when the module's instance still exists and may not be
    // called; crashed, when its module host ended during the call or before it; failed when it
    // was not called for another reason. `*call`, when given, receives the result of the call
    // when it was made or refused (CallResult::called tells which): its timing, and, when it
    // crashed or became unresponsive, its details_json, the phase and how the module host ended,
    // or {"terminated":true} for a module host killed after the call's deadline and grace (empty
    // in the runtime's process). Nothing is written when no call was made, as for an instance
    // that was unresponsive or crashed already.
    CallOutcome destroy(CallResult* call = nullptr) noexcept;
    // The module's diagnostics document, called between calls with the lifecycle timeout. nullopt
    // when the module has no diagnostics(), when no module instance exists or the instance is
    // busy or unresponsive, or when the call does not succeed; it never throws for a state.
    std::optional<std::string> diagnostics();
    // Calls the module's self_test() with this instance's host API, for the contract checks: in
    // state loaded (before create), with the invoke timeout, and the state is loaded again
    // afterwards (unless the call became unresponsive). The output is the self-test report.
    // Throws praenora::Error: INVALID_STATE in another state, UNSUPPORTED when the module has no
    // self_test().
    CallResult self_test();

    // For an instance in a module host that the runtime killed while the instance existed (a stop
    // came before the module host had taken a call: ModuleCode::terminated()): the module's
    // instance went with that process, so there is nothing left to finalize or destroy, and no
    // call could reach it. The state becomes destroyed without a call, and the state it had
    // (created, ready, finalized or failed) is returned, for the caller to say what was left
    // undone. nullopt, and nothing changes, for any other instance. For the controlling thread;
    // never throws.
    std::optional<StepState> release_terminated() noexcept;

    // Asks the call in flight to stop: cancel_requested() reports nonzero to the module until that
    // call returns, and if it returns CANCELLED its outcome is cancelled. Without a call in
    // flight it does nothing; later calls start with the flag clear (but see stop_flag). Lock-free
    // and async-signal-safe; callable from any thread, also by several threads at once.
    void request_cancel() noexcept;

    // Stops serving runtime services to the module, as an abandoned (unresponsive) instance does:
    // its get_service() returns NULL from now on for every service, provider services included,
    // also on the module's own threads, so the registry (InstanceOptions::services) need not
    // outlive the instance any more once this has returned. For an instance that is kept, never
    // to be called again, while the run it belonged to goes away. Thread-safe; never throws.
    void withdraw_services() noexcept;

    // The runtime-service lookups of the calls that ended since the last take_lookups(), in call
    // order; empty without InstanceOptions::record_lookups. For the controlling thread.
    std::vector<ServiceLookup> take_lookups() noexcept;

    // What the module used of its services between its calls (from its own threads, or after a
    // call was abandoned) since the last take, and what the calls whose results nobody reports
    // (diagnostics()) used, by service key. Out of memory, empty (and kept for the next take).
    // Thread-safe.
    std::map<std::string, ServiceTimings> take_services_between_calls() noexcept;

    StepState state() const noexcept; // thread-safe
    const LoadedModule& module() const noexcept;
    // The abandoned call that the last refused call was refused for (CallResult::refused_by),
    // if a call was ever refused. For the controlling thread.
    const std::optional<LibraryCall>& last_refusal() const noexcept;

private:
    struct Call;
    class Claim;
    using Body = std::function<CodeStatus(Call&)>;

    // Moves the state from one of `allowed` to busy and returns the state it left; throws
    // praenora::Error(INVALID_STATE) for any other state.
    StepState begin(const char* call, std::initializer_list<StepState> allowed);
    // Whether the caller's stop flag stops a call as it starts.
    enum class StopFlag { applies, ignored };
    // Runs `body` on the worker thread with a copy of `input` as the call's document, and waits
    // for it as the deadlines say. Marks `claim` once the call is posted, so an exception before
    // that restores the state. On unresponsive the instance is abandoned before this returns.
    // When `created` is given, it receives the instance a create() call produced. `tick`: the
    // invocation's, for the lookups an invoke records.
    // `access`: the lease the call takes on the library's gate (LoadedModule::call_access(), or
    // exclusive for self_test).
    CallResult run(Claim& claim, const char* call, std::chrono::nanoseconds timeout,
                   StopFlag stop_flag, LibraryGate::Access access, const std::string& input,
                   Body body, praenora_instance** created = nullptr,
                   std::optional<std::uint64_t> tick = std::nullopt);
    void abandon(const char* call) noexcept;
    // The result of a call that never reached the module: refused (`refused_by`, the abandoned
    // call it would have waited for; logged as library.refused), or else stopped while it waited
    // for the library (cancelled).
    CallResult not_called(const char* call, std::optional<LibraryCall> refused_by);
    // Keeps a module instance that exists but may not be destroyed (its finalize or destroy was
    // refused):
    // its library pinned, its runtime services withdrawn, its host API valid for the rest of the
    // process, never freed (logged as instance.kept).
    void keep() noexcept;
    // Stops serving runtime services, built-in and provider ones alike: what withdraw_services()
    // and an abandonment both do. Takes the lock that get_service() takes.
    void stop_serving() noexcept;
    // With InstanceOptions::record_lookups, starts recording the lookups of call `number`, named
    // `call`, of the invocation of `tick` if any; finish_recording() stops it and moves what was
    // recorded to ended_lookups_, or drops it when `keep` is false (a call that was never
    // posted). Both take the lock that get_service() takes.
    void start_recording(std::uint64_t number, const char* call,
                         std::optional<std::uint64_t> tick) noexcept;
    void finish_recording(bool keep) noexcept;
    // Ends the timing of the call in flight (TimingState::end_call()) and adds what it used of
    // the services, and its events, to `timing`.
    void end_timing(CallTiming& timing) noexcept;
    // Logs an event about the instance; never throws (the message is copied inside).
    void log(LogLevel level, std::string_view message, const char* event) const noexcept;

    std::shared_ptr<LoadedModule> module_;
    InstanceOptions options_;
    std::string identity_; // name@version
    std::string caller_;   // InstanceOptions::caller, or "step '<step>'"
    std::shared_ptr<HostContext> host_;
    std::unique_ptr<InstanceWorker> worker_;
    std::atomic<StepState> state_{StepState::loaded};
    praenora_instance* instance_ = nullptr; // the module's instance, while it exists
    std::uint64_t calls_ = 0;               // calls posted so far; numbers them from 1
    std::optional<LibraryCall> refused_by_; // the abandoned call of the last refusal
    // The lookups of the calls that ended, until take_lookups().
    std::vector<ServiceLookup> ended_lookups_;
};

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_INSTANCE_MODULE_INSTANCE_HPP
