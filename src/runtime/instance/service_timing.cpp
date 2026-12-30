#include "instance/service_timing.hpp"

#include <praenora/sdk/array_store.h>
#include <praenora/sdk/model_conversion.h>
#include <praenora/sdk/python.h>
#include <praenora/sdk/sim_core.h>
#include <praenora/sdk/simulation.h>
#include <praenora/sdk/status.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <new>
#include <optional>
#include <string>
#include <utility>

namespace praenora::detail {

namespace {

constexpr std::size_t index_of(TimedService service) noexcept {
    return static_cast<std::size_t>(service);
}

constexpr std::array<const char*, kTimedServices> kKeys = {
    "praenora.simulation@0", "praenora.model-conversion@0", "praenora.python@0",
    "praenora.sim-core@0", "praenora.array-store@0"};

// Whether `key` is the key of a timed service.
bool is_timed_key(std::string_view key) noexcept {
    return std::any_of(kKeys.begin(), kKeys.end(),
                       [key](const char* timed) { return key == timed; });
}

std::int64_t nanoseconds_between(Clock::time_point start, Clock::time_point end) noexcept {
    return std::max<std::int64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count(), 0);
}

thread_local TimingState* current_state = nullptr;

// The timing states that timing_state_of() names, by host API. Never destroyed (reachable from a
// static pointer): module threads may look one up while the process exits.
struct TimingStates {
    std::mutex mutex;
    std::map<const praenora_host_api*, std::weak_ptr<TimingState>> states;
};

TimingStates& timing_states() {
    static auto* const states = new TimingStates;
    return *states;
}

class Charge;

// The calling thread's innermost Charge whose provider's function is running, or nullptr: the
// enclosing call of a forwarded call made inside it on the same thread.
thread_local Charge* open_charge = nullptr;

// Who one call through a forwarding table is charged to, found as it starts (the rules of
// service_timing.hpp), and when the provider's function was entered. Charges nest on a thread:
// one made while another's provider function runs is inside it, and its whole span is left out of
// the time charged for the enclosing one (service_timing.hpp). Not copyable.
class Charge {
public:
    // `host`: the function's host argument, if it has one; `creator`: the timing state the handle
    // it works on was charged to, if it works on one.
    Charge(const praenora_host_api* host, TimingState* creator) noexcept
        : state_(CurrentCall::current()), enclosing_(open_charge) {
        if (state_ == nullptr) {
            other_thread_ = true;
            if (host != nullptr) {
                named_ = timing_state_of(host);
            }
            state_ = named_ != nullptr ? named_.get() : creator;
        }
        open_charge = this;
        start_ = Clock::now();
    }
    // Unlinks the charge if done() never ran, so that the thread's link never names a charge gone.
    ~Charge() {
        if (open_) {
            open_charge = enclosing_;
        }
    }
    Charge(const Charge&) = delete;
    Charge& operator=(const Charge&) = delete;

    // The provider's function has returned: the call is charged its span less the spans of the
    // calls made inside it on this thread (never below 0), and its whole span is left out of the
    // enclosing call's; its event keeps the whole span.
    void done(TimedService service, const char* function) noexcept {
        const Clock::time_point end = Clock::now();
        open_ = false;
        open_charge = enclosing_;
        const std::int64_t span = nanoseconds_between(start_, end);
        if (enclosing_ != nullptr) {
            enclosing_->nested_ns_ += span;
        }
        if (state_ != nullptr) {
            state_->add_call(service, function, start_, end,
                             std::max<std::int64_t>(span - nested_ns_, 0), other_thread_);
        }
    }

    // Leaves `ns` more out of the time charged for this call: a lookup made inside it.
    void leave_out(std::int64_t ns) noexcept { nested_ns_ += ns; }

    // The timing state charged, for a handle the call made; none when it is charged nowhere.
    std::shared_ptr<TimingState> charged() const noexcept {
        if (named_ != nullptr) {
            return named_;
        }
        return state_ != nullptr ? state_->weak_from_this().lock() : nullptr;
    }

private:
    TimingState* state_;
    std::shared_ptr<TimingState> named_; // held while the call runs
    bool other_thread_ = false;
    Charge* enclosing_;          // the thread's open charge when this one was made
    bool open_ = true;           // until done()
    std::int64_t nested_ns_ = 0; // the spans of the calls made inside this one on its thread
    Clock::time_point start_;
};

// A call that the forwarding table ends itself, without calling the provider: writes the error
// document {"code", "details": {"service"}, "message"} to `error_json`, when there is one, and
// returns `status`. Used for a NULL handle (INVALID_ARGUMENT) and a handle that cannot be made, out
// of memory (RESOURCE_EXHAUSTED). The document is canonical JSON, its keys sorted, as the services
// require of their error documents; `service` and `message` are literals that need no escaping.
praenora_status ended_here(praenora_sink* error_json, praenora_status status, const char* service,
                           const char* message) noexcept {
    if (error_json != nullptr && error_json->write != nullptr) {
        try {
            const std::string document = "{\"code\":" + std::to_string(status) +
                                         ",\"details\":{\"service\":\"" + service +
                                         "\"},\"message\":\"" + message + "\"}";
            static_cast<void>(
                error_json->write(error_json->context, document.data(), document.size()));
        } catch (...) {
            // Out of memory: the status says it all.
        }
    }
    return status;
}

// The simulation service. The forwarding table's context is its Simulation; the handles it returns
// are Session and Plan objects, each with the provider's handle and table.

struct Simulation {
    praenora_simulation_v0 table{};
    const praenora_simulation_v0* provider = nullptr;
};

struct Session {
    const praenora_simulation_v0* provider;
    praenora_simulation_session* session;
    std::shared_ptr<TimingState> charged;
};

struct Plan {
    const praenora_simulation_v0* provider;
    praenora_simulation_plan* plan;
    std::shared_ptr<TimingState> charged;
};

constexpr const char* kSimulationName = PRAENORA_SIMULATION_SERVICE;

Session* session_of(praenora_simulation_session* handle) noexcept {
    return reinterpret_cast<Session*>(handle);
}
praenora_simulation_session* handle_of(Session* session) noexcept {
    return reinterpret_cast<praenora_simulation_session*>(session);
}
Plan* plan_of(praenora_simulation_plan* handle) noexcept {
    return reinterpret_cast<Plan*>(handle);
}
praenora_simulation_plan* handle_of(Plan* plan) noexcept {
    return reinterpret_cast<praenora_simulation_plan*>(plan);
}

praenora_status PRAENORA_CALL simulation_describe(void* context,
                                                  praenora_sink* out_json) noexcept {
    const praenora_simulation_v0* provider = static_cast<Simulation*>(context)->provider;
    Charge charge(nullptr, nullptr);
    const praenora_status status = provider->describe(provider->context, out_json);
    charge.done(TimedService::simulation, "praenora.simulation.describe");
    return status;
}

praenora_status PRAENORA_CALL simulation_open_session(void* context,
                                                      const praenora_host_api* host,
                                                      praenora_bytes model,
                                                      praenora_bytes options_json,
                                                      praenora_simulation_session** out_session,
                                                      praenora_sink* error_json) noexcept {
    const praenora_simulation_v0* provider = static_cast<Simulation*>(context)->provider;
    if (out_session == nullptr) {
        // The provider refuses it; nothing is made.
        Charge charge(host, nullptr);
        const praenora_status status = provider->open_session(provider->context, host, model,
                                                              options_json, nullptr, error_json);
        charge.done(TimedService::simulation, "praenora.simulation.open_session");
        return status;
    }
    *out_session = nullptr;
    Session* const session = new (std::nothrow) Session{provider, nullptr, nullptr};
    if (session == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_RESOURCE_EXHAUSTED, kSimulationName,
                          "open_session: out of memory");
    }
    Charge charge(host, nullptr);
    const praenora_status status = provider->open_session(provider->context, host, model,
                                                          options_json, &session->session,
                                                          error_json);
    charge.done(TimedService::simulation, "praenora.simulation.open_session");
    if (session->session == nullptr) {
        delete session;
        return status;
    }
    session->charged = charge.charged();
    *out_session = handle_of(session);
    return status;
}

praenora_status PRAENORA_CALL simulation_describe_model(praenora_simulation_session* handle,
                                                        const praenora_host_api* host,
                                                        praenora_sink* out_json,
                                                        praenora_sink* error_json) noexcept {
    Session* const session = session_of(handle);
    if (session == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kSimulationName,
                          "describe_model: the session is NULL");
    }
    Charge charge(host, session->charged.get());
    const praenora_status status =
        session->provider->describe_model(session->session, host, out_json, error_json);
    charge.done(TimedService::simulation, "praenora.simulation.describe_model");
    return status;
}

praenora_status PRAENORA_CALL simulation_simulate(praenora_simulation_session* handle,
                                                  const praenora_host_api* host,
                                                  praenora_bytes request_json,
                                                  praenora_sink* result_json,
                                                  praenora_sink* error_json) noexcept {
    Session* const session = session_of(handle);
    if (session == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kSimulationName,
                          "simulate: the session is NULL");
    }
    Charge charge(host, session->charged.get());
    const praenora_status status = session->provider->simulate(session->session, host,
                                                               request_json, result_json,
                                                               error_json);
    charge.done(TimedService::simulation, "praenora.simulation.simulate");
    return status;
}

praenora_status PRAENORA_CALL simulation_prepare(praenora_simulation_session* handle,
                                                 const praenora_host_api* host,
                                                 praenora_bytes plan_json,
                                                 praenora_simulation_plan** out_plan,
                                                 praenora_sink* info_json,
                                                 praenora_sink* error_json) noexcept {
    Session* const session = session_of(handle);
    if (session == nullptr) {
        if (out_plan != nullptr) {
            *out_plan = nullptr;
        }
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kSimulationName,
                          "prepare: the session is NULL");
    }
    if (out_plan == nullptr) {
        Charge charge(host, session->charged.get());
        const praenora_status status = session->provider->prepare(
            session->session, host, plan_json, nullptr, info_json, error_json);
        charge.done(TimedService::simulation, "praenora.simulation.prepare");
        return status;
    }
    *out_plan = nullptr;
    Plan* const plan = new (std::nothrow) Plan{session->provider, nullptr, nullptr};
    if (plan == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_RESOURCE_EXHAUSTED, kSimulationName,
                          "prepare: out of memory");
    }
    Charge charge(host, session->charged.get());
    const praenora_status status = session->provider->prepare(session->session, host, plan_json,
                                                              &plan->plan, info_json, error_json);
    charge.done(TimedService::simulation, "praenora.simulation.prepare");
    if (plan->plan == nullptr) {
        delete plan;
        return status;
    }
    plan->charged = charge.charged();
    *out_plan = handle_of(plan);
    return status;
}

praenora_status PRAENORA_CALL simulation_run(praenora_simulation_plan* handle,
                                             const praenora_host_api* host, const double* values,
                                             std::uint64_t value_count, double* out,
                                             std::uint64_t out_count, std::int32_t* outcome,
                                             praenora_sink* failure_json,
                                             praenora_sink* error_json) noexcept {
    Plan* const plan = plan_of(handle);
    if (plan == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kSimulationName,
                          "run: the plan is NULL");
    }
    Charge charge(host, plan->charged.get());
    const praenora_status status =
        plan->provider->run(plan->plan, host, values, value_count, out, out_count, outcome,
                            failure_json, error_json);
    charge.done(TimedService::simulation, "praenora.simulation.run");
    return status;
}

praenora_status PRAENORA_CALL simulation_run_batch(praenora_simulation_plan* handle,
                                                   const praenora_host_api* host,
                                                   const double* values, std::uint64_t value_count,
                                                   std::uint64_t set_count, double* out,
                                                   std::uint64_t out_count, std::int32_t* outcomes,
                                                   praenora_sink* error_json) noexcept {
    Plan* const plan = plan_of(handle);
    if (plan == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kSimulationName,
                          "run_batch: the plan is NULL");
    }
    Charge charge(host, plan->charged.get());
    const praenora_status status =
        plan->provider->run_batch(plan->plan, host, values, value_count, set_count, out,
                                  out_count, outcomes, error_json);
    charge.done(TimedService::simulation, "praenora.simulation.run_batch");
    return status;
}

praenora_status PRAENORA_CALL simulation_open_kernel(praenora_simulation_session* handle,
                                                     const praenora_host_api* host,
                                                     praenora_bytes options_json,
                                                     praenora_simulation_kernel* out_kernel,
                                                     praenora_sink* error_json) noexcept {
    Session* const session = session_of(handle);
    if (session == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kSimulationName,
                          "open_kernel: the session is NULL");
    }
    // The kernel is the provider's, as it fills it: its functions are not timed.
    Charge charge(host, session->charged.get());
    const praenora_status status = session->provider->open_kernel(
        session->session, host, options_json, out_kernel, error_json);
    charge.done(TimedService::simulation, "praenora.simulation.open_kernel");
    return status;
}

void PRAENORA_CALL simulation_close_plan(praenora_simulation_plan* handle) noexcept {
    Plan* const plan = plan_of(handle);
    if (plan == nullptr) {
        return;
    }
    {
        Charge charge(nullptr, plan->charged.get());
        plan->provider->close_plan(plan->plan);
        charge.done(TimedService::simulation, "praenora.simulation.close_plan");
    }
    delete plan;
}

void PRAENORA_CALL simulation_close_session(praenora_simulation_session* handle) noexcept {
    Session* const session = session_of(handle);
    if (session == nullptr) {
        return;
    }
    {
        Charge charge(nullptr, session->charged.get());
        session->provider->close_session(session->session);
        charge.done(TimedService::simulation, "praenora.simulation.close_session");
    }
    delete session;
}

const void* make_simulation(const void* provider_table) {
    const auto* provider = static_cast<const praenora_simulation_v0*>(provider_table);
    auto* forward = new Simulation;
    praenora_simulation_v0& table = forward->table;
    table.header = provider->header;
    table.context = forward;
    table.describe = &simulation_describe;
    table.open_session = &simulation_open_session;
    table.describe_model = &simulation_describe_model;
    table.simulate = &simulation_simulate;
    table.prepare = &simulation_prepare;
    table.run = &simulation_run;
    table.run_batch = &simulation_run_batch;
    table.open_kernel = &simulation_open_kernel;
    table.close_kernel = provider->close_kernel; // the kernel is the provider's
    table.close_plan = &simulation_close_plan;
    table.close_session = &simulation_close_session;
    forward->provider = provider;
    return &forward->table;
}

// The model conversion service: no handles.

struct Conversion {
    praenora_model_conversion_v0 table{};
    const praenora_model_conversion_v0* provider = nullptr;
};

praenora_status PRAENORA_CALL conversion_describe(void* context,
                                                  praenora_sink* out_json) noexcept {
    const praenora_model_conversion_v0* provider = static_cast<Conversion*>(context)->provider;
    Charge charge(nullptr, nullptr);
    const praenora_status status = provider->describe(provider->context, out_json);
    charge.done(TimedService::model_conversion, "praenora.model-conversion.describe");
    return status;
}

praenora_status PRAENORA_CALL conversion_convert(void* context, const praenora_host_api* host,
                                                 praenora_bytes options_json,
                                                 praenora_bytes source, praenora_sink* out_text,
                                                 praenora_sink* report_json,
                                                 praenora_sink* error_json) noexcept {
    const praenora_model_conversion_v0* provider = static_cast<Conversion*>(context)->provider;
    Charge charge(host, nullptr);
    const praenora_status status = provider->convert(provider->context, host, options_json,
                                                     source, out_text, report_json, error_json);
    charge.done(TimedService::model_conversion, "praenora.model-conversion.convert");
    return status;
}

const void* make_conversion(const void* provider_table) {
    const auto* provider = static_cast<const praenora_model_conversion_v0*>(provider_table);
    auto* forward = new Conversion;
    praenora_model_conversion_v0& table = forward->table;
    table.header = provider->header;
    table.context = forward;
    table.describe = &conversion_describe;
    table.convert = &conversion_convert;
    forward->provider = provider;
    return &forward->table;
}

// The simulation core service: no handles.

struct SimCore {
    praenora_sim_core_v0 table{};
    const praenora_sim_core_v0* provider = nullptr;
};

praenora_status PRAENORA_CALL sim_core_describe(void* context, praenora_sink* out_json) noexcept {
    const praenora_sim_core_v0* provider = static_cast<SimCore*>(context)->provider;
    Charge charge(nullptr, nullptr);
    const praenora_status status = provider->describe(provider->context, out_json);
    charge.done(TimedService::sim_core, "praenora.sim-core.describe");
    return status;
}

praenora_status PRAENORA_CALL sim_core_simulate(void* context, const praenora_host_api* host,
                                                praenora_bytes request_json,
                                                praenora_bytes model, praenora_sink* result_json,
                                                praenora_sink* error_json) noexcept {
    const praenora_sim_core_v0* provider = static_cast<SimCore*>(context)->provider;
    Charge charge(host, nullptr);
    const praenora_status status = provider->simulate(provider->context, host, request_json,
                                                      model, result_json, error_json);
    charge.done(TimedService::sim_core, "praenora.sim-core.simulate");
    return status;
}

const void* make_sim_core(const void* provider_table) {
    const auto* provider = static_cast<const praenora_sim_core_v0*>(provider_table);
    auto* forward = new SimCore;
    praenora_sim_core_v0& table = forward->table;
    table.header = provider->header;
    table.context = forward;
    table.describe = &sim_core_describe;
    table.simulate = &sim_core_simulate;
    forward->provider = provider;
    return &forward->table;
}

// The Python service. The handles are Object objects.

struct Python {
    praenora_python_v0 table{};
    const praenora_python_v0* provider = nullptr;
};

struct Object {
    const praenora_python_v0* provider;
    praenora_python_object* object;
    std::shared_ptr<TimingState> charged;
};

constexpr const char* kPythonName = PRAENORA_PYTHON_SERVICE;

Object* object_of(praenora_python_object* handle) noexcept {
    return reinterpret_cast<Object*>(handle);
}
praenora_python_object* handle_of(Object* object) noexcept {
    return reinterpret_cast<praenora_python_object*>(object);
}

praenora_status PRAENORA_CALL python_describe(void* context, praenora_sink* out_json) noexcept {
    const praenora_python_v0* provider = static_cast<Python*>(context)->provider;
    Charge charge(nullptr, nullptr);
    const praenora_status status = provider->describe(provider->context, out_json);
    charge.done(TimedService::python, "praenora.python.describe");
    return status;
}

praenora_status PRAENORA_CALL python_create_object(void* context, const praenora_host_api* host,
                                                   praenora_bytes path, praenora_bytes path_sha256,
                                                   praenora_bytes name, praenora_bytes args_json,
                                                   praenora_python_object** out_object,
                                                   praenora_sink* error_json) noexcept {
    const praenora_python_v0* provider = static_cast<Python*>(context)->provider;
    if (out_object == nullptr) {
        Charge charge(host, nullptr);
        const praenora_status status = provider->create_object(
            provider->context, host, path, path_sha256, name, args_json, nullptr, error_json);
        charge.done(TimedService::python, "praenora.python.create_object");
        return status;
    }
    *out_object = nullptr;
    Object* const object = new (std::nothrow) Object{provider, nullptr, nullptr};
    if (object == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_RESOURCE_EXHAUSTED, kPythonName,
                          "create_object: out of memory");
    }
    Charge charge(host, nullptr);
    const praenora_status status =
        provider->create_object(provider->context, host, path, path_sha256, name, args_json,
                                &object->object, error_json);
    charge.done(TimedService::python, "praenora.python.create_object");
    if (object->object == nullptr) {
        delete object;
        return status;
    }
    object->charged = charge.charged();
    *out_object = handle_of(object);
    return status;
}

praenora_status PRAENORA_CALL python_call(praenora_python_object* handle, praenora_bytes method,
                                          praenora_bytes args_json, praenora_sink* result_json,
                                          praenora_sink* error_json) noexcept {
    Object* const object = object_of(handle);
    if (object == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kPythonName,
                          "call: the object is NULL");
    }
    Charge charge(nullptr, object->charged.get());
    const praenora_status status =
        object->provider->call(object->object, method, args_json, result_json, error_json);
    charge.done(TimedService::python, "praenora.python.call");
    return status;
}

void PRAENORA_CALL python_release_object(praenora_python_object* handle) noexcept {
    Object* const object = object_of(handle);
    if (object == nullptr) {
        return;
    }
    {
        Charge charge(nullptr, object->charged.get());
        object->provider->release_object(object->object);
        charge.done(TimedService::python, "praenora.python.release_object");
    }
    delete object;
}

const void* make_python(const void* provider_table) {
    const auto* provider = static_cast<const praenora_python_v0*>(provider_table);
    auto* forward = new Python;
    praenora_python_v0& table = forward->table;
    table.header = provider->header;
    table.context = forward;
    table.describe = &python_describe;
    table.create_object = &python_create_object;
    table.call = &python_call;
    table.release_object = &python_release_object;
    forward->provider = provider;
    return &forward->table;
}

// The array store service. The handles of its sessions, readers and writers are ArrayHandle
// objects. The buffers are the provider's and so is the function that releases them, which is not
// timed: a module may release a buffer when its instance is long gone.

struct ArrayStore {
    praenora_array_store_v0 table{};
    const praenora_array_store_v0* provider = nullptr;
};

// `Handle`: praenora_array_store_session, praenora_array_store_reader or
// praenora_array_store_writer.
template <class Handle> struct ArrayHandle {
    const praenora_array_store_v0* provider;
    Handle* handle;
    std::shared_ptr<TimingState> charged;

    static ArrayHandle* of(Handle* given) noexcept { return reinterpret_cast<ArrayHandle*>(given); }
};

constexpr const char* kArrayStoreName = PRAENORA_ARRAY_STORE_SERVICE;

// Calls a function of `provider` that makes a `Handle` and gives the module one of the forwarding
// table's in its place: `call(out)` calls it with the place for the handle, nullptr when the
// module gave none, which is the provider's to refuse. Charged as Charge(host, handle_state).
template <class Handle, class Call>
praenora_status make_array_handle(const praenora_array_store_v0* provider,
                                  const praenora_host_api* host, TimingState* handle_state,
                                  Handle** out, praenora_sink* error_json, const char* function,
                                  const char* out_of_memory, const Call& call) noexcept {
    if (out == nullptr) {
        Charge charge(host, handle_state);
        const praenora_status status = call(nullptr);
        charge.done(TimedService::array_store, function);
        return status;
    }
    *out = nullptr;
    auto* const made = new (std::nothrow) ArrayHandle<Handle>{provider, nullptr, nullptr};
    if (made == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_RESOURCE_EXHAUSTED, kArrayStoreName,
                          out_of_memory);
    }
    Charge charge(host, handle_state);
    const praenora_status status = call(&made->handle);
    charge.done(TimedService::array_store, function);
    if (made->handle == nullptr) {
        delete made;
        return status;
    }
    made->charged = charge.charged();
    *out = reinterpret_cast<Handle*>(made);
    return status;
}

// Ends a call whose handle, or whose table's context, is NULL; `out` is where the handle it makes
// would go, if it makes one.
template <class Made>
praenora_status null_array_handle(Made** out, praenora_sink* error_json,
                                  const char* message) noexcept {
    if (out != nullptr) {
        *out = nullptr;
    }
    return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kArrayStoreName, message);
}

// Closes a handle with the provider's `close`, a member of its table, and frees the forwarding
// table's.
template <class Handle> using CloseFunction = void(PRAENORA_CALL*)(Handle*);
template <class Handle>
void close_array_handle(Handle* given, CloseFunction<Handle> praenora_array_store_v0::*close,
                        const char* function) noexcept {
    auto* const closed = ArrayHandle<Handle>::of(given);
    if (closed == nullptr) {
        return;
    }
    {
        Charge charge(nullptr, closed->charged.get());
        (closed->provider->*close)(closed->handle);
        charge.done(TimedService::array_store, function);
    }
    delete closed;
}

praenora_status PRAENORA_CALL array_store_describe(void* context,
                                                   praenora_sink* out_json) noexcept {
    if (context == nullptr) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    const praenora_array_store_v0* provider = static_cast<ArrayStore*>(context)->provider;
    Charge charge(nullptr, nullptr);
    const praenora_status status = provider->describe(provider->context, out_json);
    charge.done(TimedService::array_store, "praenora.array-store.describe");
    return status;
}

praenora_status PRAENORA_CALL array_store_open_session(void* context,
                                                       const praenora_host_api* host,
                                                       praenora_bytes create_json,
                                                       praenora_bytes options_json,
                                                       praenora_array_store_session** out_session,
                                                       praenora_sink* error_json) noexcept {
    if (context == nullptr) {
        return null_array_handle(out_session, error_json, "open_session: the context is NULL");
    }
    const praenora_array_store_v0* provider = static_cast<ArrayStore*>(context)->provider;
    return make_array_handle(provider, host, nullptr, out_session, error_json,
                             "praenora.array-store.open_session", "open_session: out of memory",
                             [&](praenora_array_store_session** out) {
                                 return provider->open_session(provider->context, host, create_json,
                                                               options_json, out, error_json);
                             });
}

praenora_status PRAENORA_CALL array_store_open_store(praenora_array_store_session* handle,
                                                     const praenora_host_api* host,
                                                     praenora_bytes reference_json,
                                                     praenora_array_store_reader** out_reader,
                                                     praenora_sink* info_json,
                                                     praenora_sink* error_json) noexcept {
    const auto* const session = ArrayHandle<praenora_array_store_session>::of(handle);
    if (session == nullptr) {
        return null_array_handle(out_reader, error_json, "open_store: the session is NULL");
    }
    return make_array_handle(session->provider, host, session->charged.get(), out_reader,
                             error_json, "praenora.array-store.open_store",
                             "open_store: out of memory", [&](praenora_array_store_reader** out) {
                                 return session->provider->open_store(session->handle, host,
                                                                      reference_json, out,
                                                                      info_json, error_json);
                             });
}

praenora_status PRAENORA_CALL array_store_open_path(praenora_array_store_session* handle,
                                                    const praenora_host_api* host,
                                                    praenora_bytes path_json,
                                                    praenora_array_store_reader** out_reader,
                                                    praenora_sink* info_json,
                                                    praenora_sink* error_json) noexcept {
    const auto* const session = ArrayHandle<praenora_array_store_session>::of(handle);
    if (session == nullptr) {
        return null_array_handle(out_reader, error_json, "open_path: the session is NULL");
    }
    return make_array_handle(session->provider, host, session->charged.get(), out_reader,
                             error_json, "praenora.array-store.open_path",
                             "open_path: out of memory", [&](praenora_array_store_reader** out) {
                                 return session->provider->open_path(session->handle, host,
                                                                     path_json, out, info_json,
                                                                     error_json);
                             });
}

praenora_status PRAENORA_CALL array_store_read(praenora_array_store_reader* handle,
                                               const praenora_host_api* host,
                                               praenora_bytes request_json,
                                               praenora_array_store_buffer** out_buffer,
                                               praenora_array_view* out_view,
                                               praenora_sink* error_json) noexcept {
    const auto* const reader = ArrayHandle<praenora_array_store_reader>::of(handle);
    if (reader == nullptr) {
        return null_array_handle(out_buffer, error_json, "read: the reader is NULL");
    }
    Charge charge(host, reader->charged.get());
    const praenora_status status = reader->provider->read(reader->handle, host, request_json,
                                                          out_buffer, out_view, error_json);
    charge.done(TimedService::array_store, "praenora.array-store.read");
    return status;
}

void PRAENORA_CALL array_store_close_reader(praenora_array_store_reader* handle) noexcept {
    close_array_handle(handle, &praenora_array_store_v0::close_reader,
                       "praenora.array-store.close_reader");
}

praenora_status PRAENORA_CALL array_store_create_store(praenora_array_store_session* handle,
                                                       const praenora_host_api* host,
                                                       praenora_bytes store_json,
                                                       praenora_array_store_writer** out_writer,
                                                       praenora_sink* error_json) noexcept {
    const auto* const session = ArrayHandle<praenora_array_store_session>::of(handle);
    if (session == nullptr) {
        return null_array_handle(out_writer, error_json, "create_store: the session is NULL");
    }
    return make_array_handle(session->provider, host, session->charged.get(), out_writer,
                             error_json, "praenora.array-store.create_store",
                             "create_store: out of memory",
                             [&](praenora_array_store_writer** out) {
                                 return session->provider->create_store(session->handle, host,
                                                                        store_json, out,
                                                                        error_json);
                             });
}

praenora_status PRAENORA_CALL array_store_create_array(praenora_array_store_writer* handle,
                                                       const praenora_host_api* host,
                                                       praenora_bytes array_json,
                                                       praenora_sink* error_json) noexcept {
    const auto* const writer = ArrayHandle<praenora_array_store_writer>::of(handle);
    if (writer == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kArrayStoreName,
                          "create_array: the writer is NULL");
    }
    Charge charge(host, writer->charged.get());
    const praenora_status status =
        writer->provider->create_array(writer->handle, host, array_json, error_json);
    charge.done(TimedService::array_store, "praenora.array-store.create_array");
    return status;
}

praenora_status PRAENORA_CALL array_store_write(praenora_array_store_writer* handle,
                                                const praenora_host_api* host,
                                                praenora_bytes request_json,
                                                const praenora_array_view* view,
                                                praenora_sink* error_json) noexcept {
    const auto* const writer = ArrayHandle<praenora_array_store_writer>::of(handle);
    if (writer == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kArrayStoreName,
                          "write: the writer is NULL");
    }
    Charge charge(host, writer->charged.get());
    const praenora_status status =
        writer->provider->write(writer->handle, host, request_json, view, error_json);
    charge.done(TimedService::array_store, "praenora.array-store.write");
    return status;
}

praenora_status PRAENORA_CALL array_store_commit(praenora_array_store_writer* handle,
                                                 const praenora_host_api* host,
                                                 praenora_sink* reference_json,
                                                 praenora_sink* error_json) noexcept {
    const auto* const writer = ArrayHandle<praenora_array_store_writer>::of(handle);
    if (writer == nullptr) {
        return ended_here(error_json, PRAENORA_STATUS_INVALID_ARGUMENT, kArrayStoreName,
                          "commit: the writer is NULL");
    }
    Charge charge(host, writer->charged.get());
    const praenora_status status =
        writer->provider->commit(writer->handle, host, reference_json, error_json);
    charge.done(TimedService::array_store, "praenora.array-store.commit");
    return status;
}

void PRAENORA_CALL array_store_close_writer(praenora_array_store_writer* handle) noexcept {
    close_array_handle(handle, &praenora_array_store_v0::close_writer,
                       "praenora.array-store.close_writer");
}

void PRAENORA_CALL array_store_close_session(praenora_array_store_session* handle) noexcept {
    close_array_handle(handle, &praenora_array_store_v0::close_session,
                       "praenora.array-store.close_session");
}

const void* make_array_store(const void* provider_table) {
    const auto* provider = static_cast<const praenora_array_store_v0*>(provider_table);
    auto* forward = new ArrayStore;
    praenora_array_store_v0& table = forward->table;
    table.header = provider->header;
    table.context = forward;
    table.describe = &array_store_describe;
    table.open_session = &array_store_open_session;
    table.open_store = &array_store_open_store;
    table.open_path = &array_store_open_path;
    table.read = &array_store_read;
    table.release = provider->release; // the buffers are the provider's
    table.close_reader = &array_store_close_reader;
    table.create_store = &array_store_create_store;
    table.create_array = &array_store_create_array;
    table.write = &array_store_write;
    table.commit = &array_store_commit;
    table.close_writer = &array_store_close_writer;
    table.close_session = &array_store_close_session;
    forward->provider = provider;
    return &forward->table;
}

// Whether `header` is exactly the header of `service`'s table as this build describes it.
bool header_is_this_builds(const praenora_api_header& header, TimedService service) noexcept {
    std::uint32_t major = 0, minor = 0;
    std::size_t size = 0;
    switch (service) {
    case TimedService::simulation:
        major = PRAENORA_SIMULATION_SERVICE_MAJOR;
        minor = PRAENORA_SIMULATION_SERVICE_MINOR;
        size = sizeof(praenora_simulation_v0);
        break;
    case TimedService::model_conversion:
        major = PRAENORA_MODEL_CONVERSION_SERVICE_MAJOR;
        minor = PRAENORA_MODEL_CONVERSION_SERVICE_MINOR;
        size = sizeof(praenora_model_conversion_v0);
        break;
    case TimedService::python:
        major = PRAENORA_PYTHON_SERVICE_MAJOR;
        minor = PRAENORA_PYTHON_SERVICE_MINOR;
        size = sizeof(praenora_python_v0);
        break;
    case TimedService::sim_core:
        major = PRAENORA_SIM_CORE_SERVICE_MAJOR;
        minor = PRAENORA_SIM_CORE_SERVICE_MINOR;
        size = sizeof(praenora_sim_core_v0);
        break;
    case TimedService::array_store:
        major = PRAENORA_ARRAY_STORE_SERVICE_MAJOR;
        minor = PRAENORA_ARRAY_STORE_SERVICE_MINOR;
        size = sizeof(praenora_array_store_v0);
        break;
    }
    return header.abi_major == major && header.abi_minor == minor && header.struct_size == size &&
           header.reserved == 0;
}

// The forwarding tables of the process, by provider table and service. Never destroyed, and
// neither are the tables (reachable from a static pointer): modules keep them for the process.
struct ForwardingTables {
    std::mutex mutex;
    std::map<std::pair<const void*, std::size_t>, const void*> tables;
};

ForwardingTables& forwarding_tables() {
    static auto* const tables = new ForwardingTables;
    return *tables;
}

} // namespace

const char* timed_service_key(TimedService service) noexcept { return kKeys[index_of(service)]; }

std::optional<TimedService> timed_service_of(std::string_view name, std::uint32_t major) noexcept {
    if (name == PRAENORA_SIMULATION_SERVICE && major == PRAENORA_SIMULATION_SERVICE_MAJOR) {
        return TimedService::simulation;
    }
    if (name == PRAENORA_MODEL_CONVERSION_SERVICE &&
        major == PRAENORA_MODEL_CONVERSION_SERVICE_MAJOR) {
        return TimedService::model_conversion;
    }
    if (name == PRAENORA_PYTHON_SERVICE && major == PRAENORA_PYTHON_SERVICE_MAJOR) {
        return TimedService::python;
    }
    if (name == PRAENORA_SIM_CORE_SERVICE && major == PRAENORA_SIM_CORE_SERVICE_MAJOR) {
        return TimedService::sim_core;
    }
    if (name == PRAENORA_ARRAY_STORE_SERVICE && major == PRAENORA_ARRAY_STORE_SERVICE_MAJOR) {
        return TimedService::array_store;
    }
    return std::nullopt;
}

bool is_timed_service(std::string_view name, std::uint32_t major) noexcept {
    return timed_service_of(name, major).has_value();
}

// TimingState

void TimingState::begin_call(bool events) noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    // What came before the call is between calls.
    const auto before = gained();
    hand_out(before);
    for (std::size_t i = 0; i < kTimedServices; ++i) {
        between_[i].calls += before[i].calls;
        between_[i].ns += before[i].ns;
    }
    call_ = CallTiming{};
    in_call_ = true;
    events_.store(events);
}

CallTiming TimingState::end_call() noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    CallTiming ended;
    if (!in_call_) {
        return ended;
    }
    const auto during = gained();
    hand_out(during);
    in_call_ = false;
    events_.store(false);
    ended = std::move(call_);
    call_ = CallTiming{};
    for (std::size_t i = 0; i < kTimedServices; ++i) {
        if (during[i].calls == 0 && during[i].ns == 0) {
            continue;
        }
        ServiceTimings used;
        used.calls = during[i].calls;
        used.total_ns = during[i].ns;
        try {
            add_service_timings(ended, kKeys[i], used);
        } catch (...) {
            // Out of memory: the call's use of the service is lost.
        }
    }
    return ended;
}

std::map<std::string, ServiceTimings> TimingState::take_between_calls() {
    const std::lock_guard<std::mutex> lock(mutex_);
    // Built first, so that nothing is lost when memory runs out.
    std::map<std::string, ServiceTimings> taken(between_lookups_.begin(), between_lookups_.end());
    std::array<Count, kTimedServices> timed = between_;
    std::array<Count, kTimedServices> since{};
    if (!in_call_) {
        since = gained();
        for (std::size_t i = 0; i < kTimedServices; ++i) {
            timed[i].calls += since[i].calls;
            timed[i].ns += since[i].ns;
        }
    }
    for (std::size_t i = 0; i < kTimedServices; ++i) {
        if (timed[i].calls == 0 && timed[i].ns == 0) {
            continue;
        }
        ServiceTimings used;
        used.calls = timed[i].calls;
        used.total_ns = timed[i].ns;
        add_service_usage(taken[kKeys[i]], used); // with what a module host reported
    }
    // Nothing throws from here on.
    hand_out(since);
    between_ = {};
    between_lookups_.clear();
    return taken;
}

void TimingState::add_between_calls(const CallTiming& timing) noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [key, used] : timing.services) {
        try {
            add_service_usage(between_lookups_[key], used);
        } catch (...) {
            // Out of memory: lost.
        }
    }
}

void TimingState::add_call(TimedService service, const char* function, Clock::time_point start,
                           Clock::time_point end, std::int64_t charged_ns,
                           bool other_thread) noexcept {
    if (retired_.load(std::memory_order_relaxed)) {
        return;
    }
    Totals& totals = totals_[index_of(service)];
    totals.calls.fetch_add(1, std::memory_order_relaxed);
    totals.ns.fetch_add(std::max<std::int64_t>(charged_ns, 0), std::memory_order_relaxed);
    if (!events_.load(std::memory_order_relaxed)) {
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!in_call_ || !events_.load(std::memory_order_relaxed)) {
        return;
    }
    if (call_.events.size() >= kMaxTimedEventsPerCall) {
        ++call_.dropped; // without building the event
        return;
    }
    try {
        TimedEvent event;
        event.name = function;
        event.service = kKeys[index_of(service)];
        event.start = start;
        event.end = end;
        event.other_thread = other_thread;
        keep_event(std::move(event));
    } catch (...) {
        ++call_.dropped;
    }
}

void TimingState::add_lookup(std::string_view name, std::uint32_t major, Clock::time_point start,
                             Clock::time_point end, bool provided, bool other_thread) noexcept {
    if (retired_.load(std::memory_order_relaxed) || name.size() > kMaxLookupNameBytes) {
        return;
    }
    try {
        std::string key = std::string(name) + "@" + std::to_string(major);
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!is_timed_service(name, major) && lookup_keys_.count(key) == 0) {
            if (lookup_keys_.size() >= kMaxLookupKeys) {
                return; // one key too many
            }
            lookup_keys_.insert(key);
        }
        ServiceTimings used;
        used.lookups = 1;
        used.lookup_ns = nanoseconds_between(start, end);
        if (!in_call_) {
            add_service_usage(between_lookups_[key], used);
            return;
        }
        add_service_timings(call_, key, used);
        if (events_.load(std::memory_order_relaxed)) {
            if (call_.events.size() >= kMaxTimedEventsPerCall) {
                ++call_.dropped;
                return;
            }
            TimedEvent event;
            event.name = kLookupEvent;
            event.service = std::move(key);
            event.start = start;
            event.end = end;
            event.other_thread = other_thread;
            event.provided = provided;
            keep_event(std::move(event));
        }
    } catch (...) {
        // Out of memory: the lookup is lost.
    }
}

bool TimingState::admit_reported_key(std::string_view key) noexcept {
    if (retired_.load(std::memory_order_relaxed)) {
        return false;
    }
    if (is_timed_key(key)) {
        return true;
    }
    const std::string_view::size_type at = key.rfind('@');
    if (at == std::string_view::npos ||
        reported_name_bytes(key.substr(0, at)) > kMaxLookupNameBytes) {
        return false;
    }
    try {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (lookup_keys_.count(key) > 0) {
            return true;
        }
        if (lookup_keys_.size() >= kMaxLookupKeys) {
            return false; // one key too many
        }
        lookup_keys_.emplace(key);
        return true;
    } catch (...) {
        return false; // out of memory
    }
}

void TimingState::retire() noexcept { retired_.store(true); }

std::array<TimingState::Count, kTimedServices> TimingState::gained() const noexcept {
    std::array<Count, kTimedServices> since{};
    for (std::size_t i = 0; i < kTimedServices; ++i) {
        since[i].calls = totals_[i].calls.load(std::memory_order_relaxed) - handed_[i].calls;
        since[i].ns = totals_[i].ns.load(std::memory_order_relaxed) - handed_[i].ns;
    }
    return since;
}

void TimingState::hand_out(const std::array<Count, kTimedServices>& gained) noexcept {
    for (std::size_t i = 0; i < kTimedServices; ++i) {
        handed_[i].calls += gained[i].calls;
        handed_[i].ns += gained[i].ns;
    }
}

void TimingState::keep_event(TimedEvent&& event) noexcept {
    try {
        call_.events.push_back(std::move(event));
    } catch (...) {
        ++call_.dropped;
    }
}

std::size_t reported_name_bytes(std::string_view name) noexcept {
    constexpr std::string_view replacement = "\xEF\xBF\xBD"; // U+FFFD
    std::size_t replaced = 0;
    for (std::string_view::size_type at = name.find(replacement); at != std::string_view::npos;
         at = name.find(replacement, at + replacement.size())) {
        ++replaced;
    }
    return name.size() - 2 * replaced;
}

void admit_reported_keys(TimingState* state, CallTiming& call,
                         std::vector<std::pair<std::string, ServiceTimings>>& between) noexcept {
    const auto admitted = [state](const std::string& key) {
        if (state != nullptr) {
            return state->admit_reported_key(key);
        }
        return is_timed_key(key);
    };
    const auto left_out = [&admitted](const std::pair<std::string, ServiceTimings>& entry) {
        return !admitted(entry.first);
    };
    call.services.erase(std::remove_if(call.services.begin(), call.services.end(), left_out),
                        call.services.end());
    between.erase(std::remove_if(between.begin(), between.end(), left_out), between.end());
    // A lookup event counts only with its key among the call's services (sorted by key).
    const auto services = &call.services;
    const auto counted = [services](const std::string& key) {
        const auto entry =
            std::lower_bound(services->begin(), services->end(), key,
                             [](const std::pair<std::string, ServiceTimings>& service,
                                const std::string& wanted) { return service.first < wanted; });
        return entry != services->end() && entry->first == key;
    };
    call.events.erase(std::remove_if(call.events.begin(), call.events.end(),
                                     [&counted](const TimedEvent& event) {
                                         return event.name == kLookupEvent &&
                                                !counted(event.service);
                                     }),
                      call.events.end());
}

// CurrentCall

CurrentCall::CurrentCall(TimingState& state) noexcept : previous_(current_state) {
    current_state = &state;
}

CurrentCall::~CurrentCall() { current_state = previous_; }

TimingState* CurrentCall::current() noexcept { return current_state; }

void leave_out_of_open_call(Clock::time_point start, Clock::time_point end) noexcept {
    if (open_charge != nullptr) {
        open_charge->leave_out(nanoseconds_between(start, end));
    }
}

// The registry

void register_timing_state(const praenora_host_api* host,
                           const std::shared_ptr<TimingState>& state) {
    TimingStates& registry = timing_states();
    const std::lock_guard<std::mutex> lock(registry.mutex);
    registry.states[host] = state;
}

void forget_timing_state(const praenora_host_api* host) noexcept {
    TimingStates& registry = timing_states();
    try {
        const std::lock_guard<std::mutex> lock(registry.mutex);
        registry.states.erase(host);
    } catch (...) {
        // A lock that cannot be taken: the entry stays, and finds a state that is gone or retired.
    }
}

std::shared_ptr<TimingState> timing_state_of(const praenora_host_api* host) noexcept {
    if (host == nullptr) {
        return nullptr;
    }
    TimingStates& registry = timing_states();
    try {
        const std::lock_guard<std::mutex> lock(registry.mutex);
        const auto found = registry.states.find(host);
        return found == registry.states.end() ? nullptr : found->second.lock();
    } catch (...) {
        return nullptr;
    }
}

const void* timed_service_table(std::string_view name, std::uint32_t major,
                                const void* provider_table) noexcept {
    const std::optional<TimedService> service = timed_service_of(name, major);
    if (!service || provider_table == nullptr ||
        !header_is_this_builds(*static_cast<const praenora_api_header*>(provider_table),
                               *service)) {
        return provider_table;
    }
    ForwardingTables& registry = forwarding_tables();
    try {
        const std::lock_guard<std::mutex> lock(registry.mutex);
        const auto key = std::make_pair(provider_table, index_of(*service));
        const auto found = registry.tables.find(key);
        if (found != registry.tables.end()) {
            return found->second;
        }
        const void* table = nullptr;
        switch (*service) {
        case TimedService::simulation:
            table = make_simulation(provider_table);
            break;
        case TimedService::model_conversion:
            table = make_conversion(provider_table);
            break;
        case TimedService::python:
            table = make_python(provider_table);
            break;
        case TimedService::sim_core:
            table = make_sim_core(provider_table);
            break;
        case TimedService::array_store:
            table = make_array_store(provider_table);
            break;
        }
        try {
            registry.tables.emplace(key, table);
        } catch (...) {
            // Out of memory: this table is handed out once, and kept (leaked) as it must be.
        }
        return table;
    } catch (...) {
        return provider_table; // out of memory: untimed
    }
}

} // namespace praenora::detail
