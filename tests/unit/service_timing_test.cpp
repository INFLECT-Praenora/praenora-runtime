// The forwarding tables of the public runtime services and the timing state of an instance
// (instance/service_timing.hpp): every function forwarded with its arguments and results as they
// are and its handles unwrapped, the providers' tables handed out when their header is another
// build's, the kernel left as the provider's, which instance a call is charged to, the cap on a
// call's events, and handles and calls that outlive their instance's call or the instance itself.
// The providers are fakes that count their calls and keep what they were given; each test has
// tables of its own, since a forwarding table lives for the process.
#include "instance/service_timing.hpp"

#include "text_sink.hpp"

#include <praenora/sdk/array_store.h>
#include <praenora/sdk/model_conversion.h>
#include <praenora/sdk/python.h>
#include <praenora/sdk/sim_core.h>
#include <praenora/sdk/simulation.h>
#include <praenora/sdk/status.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using praenora::ServiceTimings;
using praenora::detail::admit_reported_keys;
using praenora::detail::CallTiming;
using praenora::detail::CurrentCall;
using praenora::detail::forget_timing_state;
using praenora::detail::kMaxLookupKeys;
using praenora::detail::kMaxLookupNameBytes;
using praenora::detail::kMaxTimedEventsPerCall;
using praenora::detail::leave_out_of_open_call;
using praenora::detail::register_timing_state;
using praenora::detail::reported_name_bytes;
using praenora::detail::timed_service_table;
using praenora::detail::TimedEvent;
using praenora::detail::timing_state_of;
using praenora::detail::TimingState;
using praenora::test::TextSink;

namespace {

thread_local bool t_no_memory = false;

// While it lives, `new (std::nothrow)`, with which the forwarding tables make their handles, gives
// nullptr on this thread. Every other allocation goes on.
struct NoMemory {
    NoMemory() { t_no_memory = true; }
    ~NoMemory() { t_no_memory = false; }
    NoMemory(const NoMemory&) = delete;
    NoMemory& operator=(const NoMemory&) = delete;
};

} // namespace

// This program's `new (std::nothrow)`: the library's but for NoMemory.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return t_no_memory ? nullptr : ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}

namespace {

// Each function of a fake returns a status of its own (kStatus + its number), which the forwarding
// table must return as it is.
constexpr praenora_status kStatus = PRAENORA_STATUS_MODULE_BASE;

praenora_bytes bytes(const std::string& text) { return praenora_bytes{text.data(), text.size()}; }

// A provider handle of a fake: its address is the handle, `owner` the fake.
template <class Fake> struct FakeHandle {
    Fake* owner;
};

// A fake simulation provider: its table, how often each function was called and what it was
// called with last, and the handles it hands out. `sleep`: how long simulate() takes.
struct FakeSimulation {
    FakeSimulation() {
        table.header.abi_major = PRAENORA_SIMULATION_SERVICE_MAJOR;
        table.header.abi_minor = PRAENORA_SIMULATION_SERVICE_MINOR;
        table.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_simulation_v0));
        table.header.reserved = 0;
        table.context = this;
        table.describe = &describe;
        table.open_session = &open_session;
        table.describe_model = &describe_model;
        table.simulate = &simulate;
        table.prepare = &prepare;
        table.run = &run;
        table.run_batch = &run_batch;
        table.open_kernel = &open_kernel;
        table.close_kernel = &close_kernel;
        table.close_plan = &close_plan;
        table.close_session = &close_session;
    }
    FakeSimulation(const FakeSimulation&) = delete;
    FakeSimulation& operator=(const FakeSimulation&) = delete;

    praenora_simulation_session* session_handle() {
        return reinterpret_cast<praenora_simulation_session*>(&session);
    }
    praenora_simulation_plan* plan_handle() {
        return reinterpret_cast<praenora_simulation_plan*>(&plan);
    }
    static FakeSimulation* of(void* context) { return static_cast<FakeSimulation*>(context); }
    static FakeSimulation* of(praenora_simulation_session* handle) {
        return reinterpret_cast<FakeHandle<FakeSimulation>*>(handle)->owner;
    }
    static FakeSimulation* of(praenora_simulation_plan* handle) {
        return reinterpret_cast<FakeHandle<FakeSimulation>*>(handle)->owner;
    }

    static praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out_json) {
        FakeSimulation* fake = of(context);
        ++fake->calls.describe;
        fake->sink = out_json;
        return kStatus + 1;
    }
    static praenora_status PRAENORA_CALL open_session(void* context, const praenora_host_api* host,
                                                      praenora_bytes model, praenora_bytes options,
                                                      praenora_simulation_session** out_session,
                                                      praenora_sink* error_json) {
        FakeSimulation* fake = of(context);
        ++fake->calls.open_session;
        fake->host = host;
        fake->data = model.data;
        fake->data2 = options.data;
        fake->error = error_json;
        *out_session = fake->session_handle();
        return PRAENORA_STATUS_OK;
    }
    static praenora_status PRAENORA_CALL describe_model(praenora_simulation_session* session,
                                                        const praenora_host_api* host,
                                                        praenora_sink* out_json,
                                                        praenora_sink* error_json) {
        FakeSimulation* fake = of(session);
        ++fake->calls.describe_model;
        if (!fake->quiet) {
            fake->handle = session;
            fake->host = host;
            fake->sink = out_json;
            fake->error = error_json;
        }
        return kStatus + 3;
    }
    static praenora_status PRAENORA_CALL simulate(praenora_simulation_session* session,
                                                  const praenora_host_api* host,
                                                  praenora_bytes request, praenora_sink* result,
                                                  praenora_sink* error_json) {
        FakeSimulation* fake = of(session);
        ++fake->calls.simulate;
        if (!fake->quiet) {
            fake->handle = session;
            fake->host = host;
            fake->data = request.data;
            fake->sink = result;
            fake->error = error_json;
        }
        if (fake->sleep.count() > 0) {
            std::this_thread::sleep_for(fake->sleep);
        }
        return kStatus + 4;
    }
    static praenora_status PRAENORA_CALL prepare(praenora_simulation_session* session,
                                                 const praenora_host_api* host,
                                                 praenora_bytes plan_json,
                                                 praenora_simulation_plan** out_plan,
                                                 praenora_sink* info_json,
                                                 praenora_sink* error_json) {
        FakeSimulation* fake = of(session);
        ++fake->calls.prepare;
        fake->handle = session;
        fake->host = host;
        fake->data = plan_json.data;
        fake->sink = info_json;
        fake->error = error_json;
        *out_plan = fake->plan_handle();
        return PRAENORA_STATUS_OK;
    }
    static praenora_status PRAENORA_CALL run(praenora_simulation_plan* plan,
                                             const praenora_host_api* host, const double* values,
                                             std::uint64_t value_count, double* out,
                                             std::uint64_t out_count, std::int32_t* outcome,
                                             praenora_sink* failure_json,
                                             praenora_sink* error_json) {
        FakeSimulation* fake = of(plan);
        ++fake->calls.run;
        fake->handle = plan;
        fake->host = host;
        fake->values = values;
        fake->counts = {value_count, out_count};
        fake->sink = failure_json;
        fake->error = error_json;
        out[0] = values[0] * 2;
        *outcome = PRAENORA_SIMULATION_RUN_FAILED;
        return kStatus + 6;
    }
    static praenora_status PRAENORA_CALL run_batch(praenora_simulation_plan* plan,
                                                   const praenora_host_api* host,
                                                   const double* values, std::uint64_t value_count,
                                                   std::uint64_t set_count, double* out,
                                                   std::uint64_t out_count, std::int32_t* outcomes,
                                                   praenora_sink* error_json) {
        FakeSimulation* fake = of(plan);
        ++fake->calls.run_batch;
        fake->handle = plan;
        fake->host = host;
        fake->values = values;
        fake->counts = {value_count, set_count, out_count};
        fake->error = error_json;
        out[0] = values[0] * 3;
        outcomes[0] = PRAENORA_SIMULATION_RUN_OK;
        return kStatus + 7;
    }
    static praenora_status PRAENORA_CALL rhs(void*, double, const double*, double*) {
        return PRAENORA_STATUS_OK;
    }
    static praenora_status PRAENORA_CALL open_kernel(praenora_simulation_session* session,
                                                     const praenora_host_api* host,
                                                     praenora_bytes options,
                                                     praenora_simulation_kernel* out_kernel,
                                                     praenora_sink* error_json) {
        FakeSimulation* fake = of(session);
        ++fake->calls.open_kernel;
        fake->handle = session;
        fake->host = host;
        fake->data = options.data;
        fake->error = error_json;
        out_kernel->model = &fake->kernel_model;
        out_kernel->state_count = 2;
        out_kernel->rhs = &rhs;
        return kStatus + 8;
    }
    static void PRAENORA_CALL close_kernel(praenora_simulation_kernel* kernel) {
        ++static_cast<FakeHandle<FakeSimulation>*>(kernel->model)->owner->calls.close_kernel;
    }
    static void PRAENORA_CALL close_plan(praenora_simulation_plan* plan) {
        FakeSimulation* fake = of(plan);
        ++fake->calls.close_plan;
        fake->handle = plan;
    }
    static void PRAENORA_CALL close_session(praenora_simulation_session* session) {
        FakeSimulation* fake = of(session);
        ++fake->calls.close_session;
        fake->handle = session;
    }

    praenora_simulation_v0 table{};
    FakeHandle<FakeSimulation> session{this}, plan{this}, kernel_model{this};
    struct Calls {
        std::atomic<int> describe{0}, open_session{0}, describe_model{0}, simulate{0},
            prepare{0}, run{0}, run_batch{0}, open_kernel{0}, close_kernel{0}, close_plan{0},
            close_session{0};
    } calls;
    // What the last call was given, unless `quiet` (a test that calls from several threads).
    bool quiet = false;
    const void* handle = nullptr;
    const praenora_host_api* host = nullptr;
    const char* data = nullptr;
    const char* data2 = nullptr;
    praenora_sink* sink = nullptr;
    praenora_sink* error = nullptr;
    const double* values = nullptr;
    std::vector<std::uint64_t> counts;
    std::chrono::nanoseconds sleep{0};
};

// A fake model conversion provider, as FakeSimulation.
struct FakeConversion {
    FakeConversion() {
        table.header.abi_major = PRAENORA_MODEL_CONVERSION_SERVICE_MAJOR;
        table.header.abi_minor = PRAENORA_MODEL_CONVERSION_SERVICE_MINOR;
        table.header.struct_size =
            static_cast<std::uint32_t>(sizeof(praenora_model_conversion_v0));
        table.header.reserved = 0;
        table.context = this;
        table.describe = &describe;
        table.convert = &convert;
    }
    FakeConversion(const FakeConversion&) = delete;
    FakeConversion& operator=(const FakeConversion&) = delete;

    static praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out_json) {
        auto* fake = static_cast<FakeConversion*>(context);
        ++fake->describes;
        fake->sinks = {out_json};
        return kStatus + 1;
    }
    static praenora_status PRAENORA_CALL convert(void* context, const praenora_host_api* host,
                                                 praenora_bytes options, praenora_bytes source,
                                                 praenora_sink* out_text,
                                                 praenora_sink* report_json,
                                                 praenora_sink* error_json) {
        auto* fake = static_cast<FakeConversion*>(context);
        ++fake->converts;
        fake->host = host;
        fake->data = {options.data, source.data};
        fake->sinks = {out_text, report_json, error_json};
        return kStatus + 2;
    }

    praenora_model_conversion_v0 table{};
    int describes = 0, converts = 0;
    const praenora_host_api* host = nullptr;
    std::vector<const char*> data;
    std::vector<praenora_sink*> sinks;
};

// A fake simulation core provider, as FakeSimulation. `sleep`: how long simulate() takes.
struct FakeSimCore {
    FakeSimCore() {
        table.header.abi_major = PRAENORA_SIM_CORE_SERVICE_MAJOR;
        table.header.abi_minor = PRAENORA_SIM_CORE_SERVICE_MINOR;
        table.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_sim_core_v0));
        table.header.reserved = 0;
        table.context = this;
        table.describe = &describe;
        table.simulate = &simulate;
    }
    FakeSimCore(const FakeSimCore&) = delete;
    FakeSimCore& operator=(const FakeSimCore&) = delete;

    static praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out_json) {
        auto* fake = static_cast<FakeSimCore*>(context);
        ++fake->describes;
        fake->sinks = {out_json};
        return kStatus + 1;
    }
    static praenora_status PRAENORA_CALL simulate(void* context, const praenora_host_api* host,
                                                  praenora_bytes request, praenora_bytes model,
                                                  praenora_sink* result_json,
                                                  praenora_sink* error_json) {
        auto* fake = static_cast<FakeSimCore*>(context);
        ++fake->simulates;
        fake->host = host;
        fake->data = {request.data, model.data};
        fake->sinks = {result_json, error_json};
        if (fake->sleep.count() > 0) {
            std::this_thread::sleep_for(fake->sleep);
        }
        return kStatus + 2;
    }

    praenora_sim_core_v0 table{};
    int describes = 0, simulates = 0;
    const praenora_host_api* host = nullptr;
    std::vector<const char*> data;
    std::vector<praenora_sink*> sinks;
    std::chrono::nanoseconds sleep{0};
};

// A fake Python provider, as FakeSimulation. `during_call`: what call() does besides, if set.
struct FakePython {
    FakePython() {
        table.header.abi_major = PRAENORA_PYTHON_SERVICE_MAJOR;
        table.header.abi_minor = PRAENORA_PYTHON_SERVICE_MINOR;
        table.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_python_v0));
        table.header.reserved = 0;
        table.context = this;
        table.describe = &describe;
        table.create_object = &create_object;
        table.call = &call;
        table.release_object = &release_object;
    }
    FakePython(const FakePython&) = delete;
    FakePython& operator=(const FakePython&) = delete;

    praenora_python_object* object_handle() {
        return reinterpret_cast<praenora_python_object*>(&object);
    }
    static FakePython* of(praenora_python_object* handle) {
        return reinterpret_cast<FakeHandle<FakePython>*>(handle)->owner;
    }

    static praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out_json) {
        auto* fake = static_cast<FakePython*>(context);
        ++fake->describes;
        fake->sinks = {out_json};
        return kStatus + 1;
    }
    static praenora_status PRAENORA_CALL create_object(void* context,
                                                       const praenora_host_api* host,
                                                       praenora_bytes path, praenora_bytes digest,
                                                       praenora_bytes name, praenora_bytes args,
                                                       praenora_python_object** out_object,
                                                       praenora_sink* error_json) {
        auto* fake = static_cast<FakePython*>(context);
        ++fake->creates;
        fake->host = host;
        fake->data = {path.data, digest.data, name.data, args.data};
        fake->sinks = {error_json};
        *out_object = fake->object_handle();
        return PRAENORA_STATUS_OK;
    }
    static praenora_status PRAENORA_CALL call(praenora_python_object* object,
                                              praenora_bytes method, praenora_bytes args,
                                              praenora_sink* result_json,
                                              praenora_sink* error_json) {
        FakePython* fake = of(object);
        ++fake->calls;
        fake->handle = object;
        fake->data = {method.data, args.data};
        fake->sinks = {result_json, error_json};
        if (fake->during_call) {
            fake->during_call();
        }
        return kStatus + 3;
    }
    static void PRAENORA_CALL release_object(praenora_python_object* object) {
        FakePython* fake = of(object);
        ++fake->releases;
        fake->handle = object;
    }

    praenora_python_v0 table{};
    FakeHandle<FakePython> object{this};
    int describes = 0, creates = 0, calls = 0, releases = 0;
    const void* handle = nullptr;
    const praenora_host_api* host = nullptr;
    std::vector<const char*> data;
    std::vector<praenora_sink*> sinks;
    std::function<void()> during_call;
};

// A fake array store provider, as FakeSimulation. `failing`: a function that would make a handle
// makes none and returns a status of its own. `sleep`: how long every function takes.
struct FakeArrayStore {
    FakeArrayStore() {
        table.header.abi_major = PRAENORA_ARRAY_STORE_SERVICE_MAJOR;
        table.header.abi_minor = PRAENORA_ARRAY_STORE_SERVICE_MINOR;
        table.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_array_store_v0));
        table.header.reserved = 0;
        table.context = this;
        table.describe = &describe;
        table.open_session = &open_session;
        table.open_store = &open_store;
        table.open_path = &open_path;
        table.read = &read;
        table.release = &release;
        table.close_reader = &close_reader;
        table.create_store = &create_store;
        table.create_array = &create_array;
        table.write = &write;
        table.commit = &commit;
        table.close_writer = &close_writer;
        table.close_session = &close_session;
    }
    FakeArrayStore(const FakeArrayStore&) = delete;
    FakeArrayStore& operator=(const FakeArrayStore&) = delete;

    template <class Handle> static FakeArrayStore* of(Handle* handle) {
        return reinterpret_cast<FakeHandle<FakeArrayStore>*>(handle)->owner;
    }
    template <class Handle> static Handle* as(FakeHandle<FakeArrayStore>& handle) {
        return reinterpret_cast<Handle*>(&handle);
    }

    // What a function was given.
    struct Given {
        std::string function;
        const void* handle = nullptr;
        const praenora_host_api* host = nullptr;
        std::vector<const char*> data{};
        std::vector<praenora_sink*> sinks{};
        const praenora_array_view* view = nullptr;
        bool operator==(const Given& other) const {
            return function == other.function && handle == other.handle && host == other.host &&
                   data == other.data && sinks == other.sinks && view == other.view;
        }
    };
    // Keeps `given` and makes `made`, unless failing.
    template <class Handle>
    praenora_status makes(Given given, Handle** out, FakeHandle<FakeArrayStore>& made) {
        keeps(std::move(given), 0);
        if (out == nullptr || failing) {
            return kStatus + 9;
        }
        *out = as<Handle>(made);
        return PRAENORA_STATUS_OK;
    }
    praenora_status keeps(Given given, int status) {
        last = std::move(given);
        ++calls;
        if (sleep.count() > 0) {
            std::this_thread::sleep_for(sleep);
        }
        return kStatus + status;
    }

    static praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out_json) {
        return static_cast<FakeArrayStore*>(context)->keeps(
            {"describe", nullptr, nullptr, {}, {out_json}}, 1);
    }
    static praenora_status PRAENORA_CALL open_session(void* context, const praenora_host_api* host,
                                                      praenora_bytes create, praenora_bytes options,
                                                      praenora_array_store_session** out_session,
                                                      praenora_sink* error) {
        auto* fake = static_cast<FakeArrayStore*>(context);
        return fake->makes({"open_session", nullptr, host, {create.data, options.data}, {error}},
                           out_session, fake->session);
    }
    static praenora_status PRAENORA_CALL open_store(praenora_array_store_session* session,
                                                    const praenora_host_api* host,
                                                    praenora_bytes reference,
                                                    praenora_array_store_reader** out_reader,
                                                    praenora_sink* info, praenora_sink* error) {
        return of(session)->makes({"open_store", session, host, {reference.data}, {info, error}},
                                  out_reader, of(session)->reader);
    }
    static praenora_status PRAENORA_CALL open_path(praenora_array_store_session* session,
                                                   const praenora_host_api* host,
                                                   praenora_bytes path,
                                                   praenora_array_store_reader** out_reader,
                                                   praenora_sink* info, praenora_sink* error) {
        return of(session)->makes({"open_path", session, host, {path.data}, {info, error}},
                                  out_reader, of(session)->reader);
    }
    static praenora_status PRAENORA_CALL read(praenora_array_store_reader* reader,
                                              const praenora_host_api* host,
                                              praenora_bytes request,
                                              praenora_array_store_buffer** out_buffer,
                                              praenora_array_view* out_view,
                                              praenora_sink* error) {
        return of(reader)->makes({"read", reader, host, {request.data}, {error}, out_view},
                                 out_buffer, of(reader)->buffer);
    }
    static void PRAENORA_CALL release(praenora_array_store_buffer* buffer) {
        of(buffer)->keeps({"release", buffer}, 0);
    }
    static void PRAENORA_CALL close_reader(praenora_array_store_reader* reader) {
        of(reader)->keeps({"close_reader", reader}, 0);
    }
    static praenora_status PRAENORA_CALL create_store(praenora_array_store_session* session,
                                                      const praenora_host_api* host,
                                                      praenora_bytes store,
                                                      praenora_array_store_writer** out_writer,
                                                      praenora_sink* error) {
        return of(session)->makes({"create_store", session, host, {store.data}, {error}},
                                  out_writer, of(session)->writer);
    }
    static praenora_status PRAENORA_CALL create_array(praenora_array_store_writer* writer,
                                                      const praenora_host_api* host,
                                                      praenora_bytes array, praenora_sink* error) {
        return of(writer)->keeps({"create_array", writer, host, {array.data}, {error}}, 2);
    }
    static praenora_status PRAENORA_CALL write(praenora_array_store_writer* writer,
                                               const praenora_host_api* host,
                                               praenora_bytes request,
                                               const praenora_array_view* view,
                                               praenora_sink* error) {
        return of(writer)->keeps({"write", writer, host, {request.data}, {error}, view}, 3);
    }
    static praenora_status PRAENORA_CALL commit(praenora_array_store_writer* writer,
                                                const praenora_host_api* host,
                                                praenora_sink* reference, praenora_sink* error) {
        return of(writer)->keeps({"commit", writer, host, {}, {reference, error}}, 4);
    }
    static void PRAENORA_CALL close_writer(praenora_array_store_writer* writer) {
        of(writer)->keeps({"close_writer", writer}, 0);
    }
    static void PRAENORA_CALL close_session(praenora_array_store_session* session) {
        of(session)->keeps({"close_session", session}, 0);
    }

    praenora_array_store_v0 table{};
    FakeHandle<FakeArrayStore> session{this}, reader{this}, writer{this}, buffer{this};
    bool failing = false;
    std::chrono::nanoseconds sleep{0};
    int calls = 0;
    Given last;
};

const praenora_array_store_v0* array_store_table(FakeArrayStore& fake) {
    return static_cast<const praenora_array_store_v0*>(
        timed_service_table(PRAENORA_ARRAY_STORE_SERVICE, 0, &fake.table));
}

const praenora_simulation_v0* simulation_table(FakeSimulation& fake) {
    return static_cast<const praenora_simulation_v0*>(
        timed_service_table(PRAENORA_SIMULATION_SERVICE, 0, &fake.table));
}

// What `timing` holds of the service `key`; zeros when it holds nothing.
ServiceTimings services_of(const CallTiming& timing, const std::string& key) {
    for (const auto& [name, service] : timing.services) {
        if (name == key) {
            return service;
        }
    }
    return ServiceTimings{};
}

// The names of the events of `timing`, in order.
std::vector<std::string> event_names(const CallTiming& timing) {
    std::vector<std::string> names;
    for (const auto& event : timing.events) {
        names.push_back(event.name);
    }
    return names;
}

constexpr const char* kSimulation = "praenora.simulation@0";
constexpr const char* kArrayStore = "praenora.array-store@0";

} // namespace

TEST(ServiceTiming, ForwardsEveryFunction) {
    static FakeSimulation fake;
    const praenora_simulation_v0* table = simulation_table(fake);
    ASSERT_NE(table, nullptr);
    ASSERT_NE(table, &fake.table);
    EXPECT_EQ(table->header.abi_major, PRAENORA_SIMULATION_SERVICE_MAJOR);
    EXPECT_EQ(table->header.abi_minor, PRAENORA_SIMULATION_SERVICE_MINOR);
    EXPECT_EQ(table->header.struct_size, sizeof(praenora_simulation_v0));
    EXPECT_EQ(table->header.reserved, 0u);
    EXPECT_NE(table->context, fake.table.context);
    // One forwarding table per provider table and process.
    EXPECT_EQ(simulation_table(fake), table);

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    TextSink out, error;
    const std::string model = "model", options = "{}", request = "{\"request\":1}";
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->describe(table->context, out.get()), kStatus + 1);
        EXPECT_EQ(fake.sink, out.get());

        praenora_simulation_session* session = nullptr;
        ASSERT_EQ(table->open_session(table->context, &host, bytes(model), bytes(options),
                                      &session, error.get()),
                  PRAENORA_STATUS_OK);
        ASSERT_NE(session, nullptr);
        EXPECT_NE(session, fake.session_handle()); // the runtime's handle
        EXPECT_EQ(fake.host, &host);
        EXPECT_EQ(fake.data, model.data());
        EXPECT_EQ(fake.data2, options.data());
        EXPECT_EQ(fake.error, error.get());

        EXPECT_EQ(table->describe_model(session, &host, out.get(), error.get()), kStatus + 3);
        EXPECT_EQ(fake.handle, fake.session_handle()); // unwrapped
        EXPECT_EQ(fake.host, &host);
        EXPECT_EQ(fake.sink, out.get());

        EXPECT_EQ(table->simulate(session, &host, bytes(request), out.get(), error.get()),
                  kStatus + 4);
        EXPECT_EQ(fake.handle, fake.session_handle());
        EXPECT_EQ(fake.data, request.data());
        EXPECT_EQ(fake.sink, out.get());

        praenora_simulation_plan* plan = nullptr;
        ASSERT_EQ(table->prepare(session, &host, bytes(request), &plan, out.get(), error.get()),
                  PRAENORA_STATUS_OK);
        ASSERT_NE(plan, nullptr);
        EXPECT_NE(plan, fake.plan_handle());
        EXPECT_EQ(fake.handle, fake.session_handle());

        double values[2] = {1.5, 2.5}, results[4] = {0, 0, 0, 0};
        std::int32_t outcome = PRAENORA_SIMULATION_RUN_OK;
        TextSink failure;
        EXPECT_EQ(table->run(plan, &host, values, 2, results, 4, &outcome, failure.get(),
                             error.get()),
                  kStatus + 6);
        EXPECT_EQ(fake.handle, fake.plan_handle());
        EXPECT_EQ(fake.values, values);
        EXPECT_EQ(fake.counts, (std::vector<std::uint64_t>{2, 4}));
        EXPECT_EQ(fake.sink, failure.get());
        EXPECT_EQ(results[0], 3.0);
        EXPECT_EQ(outcome, PRAENORA_SIMULATION_RUN_FAILED);

        std::int32_t outcomes[1] = {PRAENORA_SIMULATION_RUN_FAILED};
        EXPECT_EQ(table->run_batch(plan, &host, values, 2, 1, results, 4, outcomes, error.get()),
                  kStatus + 7);
        EXPECT_EQ(fake.handle, fake.plan_handle());
        EXPECT_EQ(fake.counts, (std::vector<std::uint64_t>{2, 1, 4}));
        EXPECT_EQ(results[0], 4.5);
        EXPECT_EQ(outcomes[0], PRAENORA_SIMULATION_RUN_OK);

        praenora_simulation_kernel kernel{};
        kernel.struct_size = static_cast<std::uint32_t>(sizeof kernel);
        EXPECT_EQ(table->open_kernel(session, &host, bytes(options), &kernel, error.get()),
                  kStatus + 8);
        EXPECT_EQ(fake.handle, fake.session_handle());
        table->close_kernel(&kernel);

        table->close_plan(plan);
        EXPECT_EQ(fake.handle, fake.plan_handle());
        table->close_session(session);
        EXPECT_EQ(fake.handle, fake.session_handle());
    }
    EXPECT_EQ(fake.calls.describe.load(), 1);
    EXPECT_EQ(fake.calls.open_session.load(), 1);
    EXPECT_EQ(fake.calls.describe_model.load(), 1);
    EXPECT_EQ(fake.calls.simulate.load(), 1);
    EXPECT_EQ(fake.calls.prepare.load(), 1);
    EXPECT_EQ(fake.calls.run.load(), 1);
    EXPECT_EQ(fake.calls.run_batch.load(), 1);
    EXPECT_EQ(fake.calls.open_kernel.load(), 1);
    EXPECT_EQ(fake.calls.close_kernel.load(), 1);
    EXPECT_EQ(fake.calls.close_plan.load(), 1);
    EXPECT_EQ(fake.calls.close_session.load(), 1);

    // Each function but close_kernel, the provider's own, is timed, with an event of its own.
    const CallTiming timing = state->end_call();
    ASSERT_EQ(timing.services.size(), 1u);
    EXPECT_EQ(timing.services.front().first, kSimulation);
    EXPECT_EQ(timing.services.front().second.calls, 10u);
    EXPECT_EQ(timing.services.front().second.lookups, 0u);
    EXPECT_EQ(event_names(timing),
              (std::vector<std::string>{
                  "praenora.simulation.describe", "praenora.simulation.open_session",
                  "praenora.simulation.describe_model", "praenora.simulation.simulate",
                  "praenora.simulation.prepare", "praenora.simulation.run",
                  "praenora.simulation.run_batch", "praenora.simulation.open_kernel",
                  "praenora.simulation.close_plan", "praenora.simulation.close_session"}));
    for (const auto& event : timing.events) {
        EXPECT_EQ(event.service, kSimulation);
        EXPECT_FALSE(event.other_thread) << event.name;
        EXPECT_LE(event.start, event.end) << event.name;
    }
    EXPECT_EQ(timing.dropped, 0u);
}

TEST(ServiceTiming, ForwardsEveryModelConversionFunction) {
    static FakeConversion fake;
    const auto* table = static_cast<const praenora_model_conversion_v0*>(
        timed_service_table(PRAENORA_MODEL_CONVERSION_SERVICE, 0, &fake.table));
    ASSERT_NE(table, nullptr);
    ASSERT_NE(table, &fake.table);
    EXPECT_EQ(table->header.struct_size, sizeof(praenora_model_conversion_v0));
    EXPECT_EQ(table->header.abi_minor, PRAENORA_MODEL_CONVERSION_SERVICE_MINOR);

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    TextSink text, report, error;
    const std::string options = "{}", source = "source";
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->describe(table->context, text.get()), kStatus + 1);
        EXPECT_EQ(fake.sinks, (std::vector<praenora_sink*>{text.get()}));
        EXPECT_EQ(table->convert(table->context, &host, bytes(options), bytes(source), text.get(),
                                 report.get(), error.get()),
                  kStatus + 2);
        EXPECT_EQ(fake.host, &host);
        EXPECT_EQ(fake.data, (std::vector<const char*>{options.data(), source.data()}));
        EXPECT_EQ(fake.sinks,
                  (std::vector<praenora_sink*>{text.get(), report.get(), error.get()}));
    }
    EXPECT_EQ(fake.describes, 1);
    EXPECT_EQ(fake.converts, 1);
    const CallTiming timing = state->end_call();
    EXPECT_EQ(services_of(timing, "praenora.model-conversion@0").calls, 2u);
    EXPECT_EQ(event_names(timing),
              (std::vector<std::string>{"praenora.model-conversion.describe",
                                        "praenora.model-conversion.convert"}));
}

TEST(ServiceTiming, SimCoreCallsAreForwardedAndTimed) {
    // Both functions reach the provider with the arguments they were given and return its
    // statuses; the header is the provider's; each call is charged to the instance whose call is
    // in flight, as an event named after the function.
    static FakeSimCore fake;
    const auto* table = static_cast<const praenora_sim_core_v0*>(
        timed_service_table(PRAENORA_SIM_CORE_SERVICE, 0, &fake.table));
    ASSERT_NE(table, nullptr);
    ASSERT_NE(table, &fake.table);
    EXPECT_EQ(table->header.abi_major, PRAENORA_SIM_CORE_SERVICE_MAJOR);
    EXPECT_EQ(table->header.abi_minor, PRAENORA_SIM_CORE_SERVICE_MINOR);
    EXPECT_EQ(table->header.struct_size, sizeof(praenora_sim_core_v0));
    EXPECT_EQ(table->header.reserved, 0u);
    // One forwarding table per provider table.
    EXPECT_EQ(timed_service_table(PRAENORA_SIM_CORE_SERVICE, 0, &fake.table), table);

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    TextSink result, error;
    const std::string request = "{\"model\":{\"kind\":\"sbml\"}}", model = "<sbml/>";
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->describe(table->context, result.get()), kStatus + 1);
        EXPECT_EQ(fake.sinks, (std::vector<praenora_sink*>{result.get()}));
        EXPECT_EQ(table->simulate(table->context, &host, bytes(request), bytes(model),
                                  result.get(), error.get()),
                  kStatus + 2);
        EXPECT_EQ(fake.host, &host);
        EXPECT_EQ(fake.data, (std::vector<const char*>{request.data(), model.data()}));
        EXPECT_EQ(fake.sinks, (std::vector<praenora_sink*>{result.get(), error.get()}));
    }
    EXPECT_EQ(fake.describes, 1);
    EXPECT_EQ(fake.simulates, 1);
    const CallTiming timing = state->end_call();
    EXPECT_EQ(services_of(timing, "praenora.sim-core@0").calls, 2u);
    EXPECT_EQ(event_names(timing), (std::vector<std::string>{"praenora.sim-core.describe",
                                                             "praenora.sim-core.simulate"}));
    for (const auto& event : timing.events) {
        EXPECT_EQ(event.service, "praenora.sim-core@0");
        EXPECT_FALSE(event.other_thread) << event.name;
    }
    EXPECT_EQ(timing.dropped, 0u);
}

TEST(ServiceTiming, SimCoreKeyAndLookup) {
    using praenora::detail::is_timed_service;
    using praenora::detail::timed_service_key;
    using praenora::detail::timed_service_of;
    using praenora::detail::TimedService;
    EXPECT_STREQ(timed_service_key(TimedService::sim_core), "praenora.sim-core@0");
    EXPECT_EQ(timed_service_of("praenora.sim-core", 0), TimedService::sim_core);
    EXPECT_TRUE(is_timed_service("praenora.sim-core", 0));
    EXPECT_FALSE(is_timed_service("praenora.sim-core", 1));
    EXPECT_FALSE(is_timed_service("praenora.sim", 0));
    // A provider table of another build's header is handed out as it is: untimed.
    praenora_sim_core_v0 other{};
    other.header.abi_major = PRAENORA_SIM_CORE_SERVICE_MAJOR;
    other.header.abi_minor = PRAENORA_SIM_CORE_SERVICE_MINOR + 1;
    other.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_sim_core_v0));
    EXPECT_EQ(timed_service_table(PRAENORA_SIM_CORE_SERVICE, 0, &other), &other);
}

TEST(ServiceTiming, ForwardsEveryPythonFunction) {
    static FakePython fake;
    const auto* table = static_cast<const praenora_python_v0*>(
        timed_service_table(PRAENORA_PYTHON_SERVICE, 0, &fake.table));
    ASSERT_NE(table, nullptr);
    ASSERT_NE(table, &fake.table);
    EXPECT_EQ(table->header.struct_size, sizeof(praenora_python_v0));

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    TextSink out, error;
    const std::string path = "/p", digest = "d", name = "m:C", args = "{}", method = "go";
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->describe(table->context, out.get()), kStatus + 1);
        EXPECT_EQ(fake.sinks, (std::vector<praenora_sink*>{out.get()}));

        praenora_python_object* object = nullptr;
        ASSERT_EQ(table->create_object(table->context, &host, bytes(path), bytes(digest),
                                       bytes(name), bytes(args), &object, error.get()),
                  PRAENORA_STATUS_OK);
        ASSERT_NE(object, nullptr);
        EXPECT_NE(object, fake.object_handle());
        EXPECT_EQ(fake.host, &host);
        EXPECT_EQ(fake.data,
                  (std::vector<const char*>{path.data(), digest.data(), name.data(), args.data()}));
        EXPECT_EQ(fake.sinks, (std::vector<praenora_sink*>{error.get()}));

        EXPECT_EQ(table->call(object, bytes(method), bytes(args), out.get(), error.get()),
                  kStatus + 3);
        EXPECT_EQ(fake.handle, fake.object_handle());
        EXPECT_EQ(fake.data, (std::vector<const char*>{method.data(), args.data()}));
        EXPECT_EQ(fake.sinks, (std::vector<praenora_sink*>{out.get(), error.get()}));

        table->release_object(object);
        EXPECT_EQ(fake.handle, fake.object_handle());
        table->release_object(nullptr); // does nothing
    }
    EXPECT_EQ(fake.describes, 1);
    EXPECT_EQ(fake.creates, 1);
    EXPECT_EQ(fake.calls, 1);
    EXPECT_EQ(fake.releases, 1);
    const CallTiming timing = state->end_call();
    EXPECT_EQ(services_of(timing, "praenora.python@0").calls, 4u);
    EXPECT_EQ(event_names(timing),
              (std::vector<std::string>{"praenora.python.describe", "praenora.python.create_object",
                                        "praenora.python.call", "praenora.python.release_object"}));
}

TEST(ServiceTiming, ForwardsEveryArrayStoreFunction) {
    static FakeArrayStore fake;
    fake.sleep = std::chrono::milliseconds(2);
    const praenora_array_store_v0* table = array_store_table(fake);
    ASSERT_NE(table, nullptr);
    ASSERT_NE(table, &fake.table);
    EXPECT_EQ(table->header.abi_major, PRAENORA_ARRAY_STORE_SERVICE_MAJOR);
    EXPECT_EQ(table->header.abi_minor, PRAENORA_ARRAY_STORE_SERVICE_MINOR);
    EXPECT_EQ(table->header.struct_size, sizeof(praenora_array_store_v0));
    EXPECT_EQ(table->header.reserved, 0u);
    EXPECT_EQ(array_store_table(fake), table);

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    TextSink out_sink, error_sink;
    praenora_sink* const out = out_sink.get();
    praenora_sink* const error = error_sink.get();
    const std::string first = "{\"a\":1}", second = "{}";
    const char* const text = first.data();
    // The provider's handles, which are not those of the forwarding table but for the buffer.
    const void* const session_given = &fake.session;
    const void* const reader_given = &fake.reader;
    const void* const writer_given = &fake.writer;
    const void* const buffer_given = &fake.buffer;
    using Given = FakeArrayStore::Given;
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->describe(table->context, out), kStatus + 1);
        EXPECT_EQ(fake.last, (Given{"describe", nullptr, nullptr, {}, {out}}));

        praenora_array_store_session* session = nullptr;
        ASSERT_EQ(table->open_session(table->context, &host, bytes(first), bytes(second), &session,
                                      error),
                  PRAENORA_STATUS_OK);
        EXPECT_EQ(fake.last,
                  (Given{"open_session", nullptr, &host, {text, second.data()}, {error}}));
        EXPECT_NE(static_cast<const void*>(session), session_given);

        praenora_array_store_reader *reader = nullptr, *by_path = nullptr;
        ASSERT_EQ(table->open_store(session, &host, bytes(first), &reader, out, error),
                  PRAENORA_STATUS_OK);
        EXPECT_EQ(fake.last, (Given{"open_store", session_given, &host, {text}, {out, error}}));
        EXPECT_NE(static_cast<const void*>(reader), reader_given);
        ASSERT_EQ(table->open_path(session, &host, bytes(first), &by_path, out, error),
                  PRAENORA_STATUS_OK);
        EXPECT_EQ(fake.last, (Given{"open_path", session_given, &host, {text}, {out, error}}));

        praenora_array_store_buffer* buffer = nullptr;
        praenora_array_view view{};
        ASSERT_EQ(table->read(reader, &host, bytes(first), &buffer, &view, error),
                  PRAENORA_STATUS_OK);
        EXPECT_EQ(fake.last, (Given{"read", reader_given, &host, {text}, {error}, &view}));

        praenora_array_store_writer* writer = nullptr;
        ASSERT_EQ(table->create_store(session, &host, bytes(first), &writer, error),
                  PRAENORA_STATUS_OK);
        EXPECT_EQ(fake.last, (Given{"create_store", session_given, &host, {text}, {error}}));
        EXPECT_NE(static_cast<const void*>(writer), writer_given);
        EXPECT_EQ(table->create_array(writer, &host, bytes(first), error), kStatus + 2);
        EXPECT_EQ(fake.last, (Given{"create_array", writer_given, &host, {text}, {error}}));
        EXPECT_EQ(table->write(writer, &host, bytes(first), &view, error), kStatus + 3);
        EXPECT_EQ(fake.last, (Given{"write", writer_given, &host, {text}, {error}, &view}));
        EXPECT_EQ(table->commit(writer, &host, out, error), kStatus + 4);
        EXPECT_EQ(fake.last, (Given{"commit", writer_given, &host, {}, {out, error}}));

        // In any order: a reader and a writer outlive their session, a buffer everything.
        table->close_session(session);
        EXPECT_EQ(fake.last, (Given{"close_session", session_given}));
        table->close_reader(reader);
        EXPECT_EQ(fake.last, (Given{"close_reader", reader_given}));
        table->close_reader(by_path);
        table->close_writer(writer);
        EXPECT_EQ(fake.last, (Given{"close_writer", writer_given}));
        table->release(buffer);
        EXPECT_EQ(fake.last, (Given{"release", buffer_given}));
    }
    EXPECT_EQ(fake.calls, 14);
    const CallTiming timing = state->end_call();
    EXPECT_EQ(services_of(timing, kArrayStore).calls, 13u); // all but the release
    EXPECT_EQ(event_names(timing),
              (std::vector<std::string>{
                  "praenora.array-store.describe", "praenora.array-store.open_session",
                  "praenora.array-store.open_store", "praenora.array-store.open_path",
                  "praenora.array-store.read", "praenora.array-store.create_store",
                  "praenora.array-store.create_array", "praenora.array-store.write",
                  "praenora.array-store.commit", "praenora.array-store.close_session",
                  "praenora.array-store.close_reader", "praenora.array-store.close_reader",
                  "praenora.array-store.close_writer"}));
    // Each event spans the provider's function, and so does what is charged.
    for (const auto& event : timing.events) {
        EXPECT_GE(event.end - event.start, fake.sleep) << event.name;
    }
    EXPECT_GE(services_of(timing, kArrayStore).total_ns, 13 * fake.sleep.count());
}

TEST(ServiceTiming, ArrayStoreKeyAndLookup) {
    using praenora::detail::is_timed_service;
    using praenora::detail::kTimedServices;
    using praenora::detail::timed_service_key;
    using praenora::detail::timed_service_of;
    using praenora::detail::TimedService;
    EXPECT_EQ(kTimedServices, 5u);
    EXPECT_STREQ(timed_service_key(TimedService::array_store), kArrayStore);
    EXPECT_EQ(timed_service_of("praenora.array-store", 0), TimedService::array_store);
    EXPECT_TRUE(is_timed_service("praenora.array-store", 0));
    EXPECT_FALSE(is_timed_service("praenora.array-store", 1));
    EXPECT_FALSE(is_timed_service("praenora.array", 0));
    // A provider table of another build's header is handed out as it is: untimed.
    praenora_array_store_v0 other{};
    other.header.abi_major = PRAENORA_ARRAY_STORE_SERVICE_MAJOR;
    other.header.abi_minor = PRAENORA_ARRAY_STORE_SERVICE_MINOR + 1;
    other.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_array_store_v0));
    EXPECT_EQ(timed_service_table(PRAENORA_ARRAY_STORE_SERVICE, 0, &other), &other);
    praenora_array_store_v0 larger{};
    larger.header.abi_major = PRAENORA_ARRAY_STORE_SERVICE_MAJOR;
    larger.header.abi_minor = PRAENORA_ARRAY_STORE_SERVICE_MINOR;
    larger.header.struct_size = static_cast<std::uint32_t>(sizeof(praenora_array_store_v0)) + 8;
    EXPECT_EQ(timed_service_table(PRAENORA_ARRAY_STORE_SERVICE, 0, &larger), &larger);
}

TEST(ServiceTiming, ArrayStoreBuffersAreNotWrapped) {
    // A module may release a buffer long after its instance is gone, on any thread: the buffer is
    // the provider's and so is the function that releases it.
    static FakeArrayStore fake;
    const praenora_array_store_v0* table = array_store_table(fake);
    EXPECT_EQ(table->release, fake.table.release);
    TextSink error;
    praenora_array_store_session* session = nullptr;
    praenora_array_store_reader* reader = nullptr;
    praenora_array_store_buffer* buffer = nullptr;
    praenora_array_view view{};
    ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                  error.get()),
              PRAENORA_STATUS_OK);
    ASSERT_EQ(table->open_store(session, nullptr, bytes(""), &reader, error.get(), error.get()),
              PRAENORA_STATUS_OK);
    ASSERT_EQ(table->read(reader, nullptr, bytes(""), &buffer, &view, error.get()),
              PRAENORA_STATUS_OK);
    EXPECT_EQ(static_cast<void*>(buffer), static_cast<void*>(&fake.buffer));
    table->close_reader(reader);
    table->close_session(session);
}

TEST(ServiceTiming, ArrayStoreCallsThatMakeNoHandle) {
    // They are counted as the others are: here for the instance that the host argument names.
    static FakeArrayStore fake;
    const praenora_array_store_v0* table = array_store_table(fake);
    const auto state = std::make_shared<TimingState>();
    const praenora_host_api host{};
    register_timing_state(&host, state);
    TextSink out, error;
    praenora_array_store_session* session = nullptr;
    ASSERT_EQ(table->open_session(table->context, &host, bytes(""), bytes(""), &session,
                                  error.get()),
              PRAENORA_STATUS_OK);
    praenora_array_store_reader* reader = nullptr;
    ASSERT_EQ(table->open_store(session, &host, bytes(""), &reader, out.get(), error.get()),
              PRAENORA_STATUS_OK);
    // A failure leaves NULL where the handle would be.
    fake.failing = true;
    int none = 0; // whose address no handle has
    auto* no_session = reinterpret_cast<praenora_array_store_session*>(&none);
    auto* no_reader = reinterpret_cast<praenora_array_store_reader*>(&none);
    auto* no_writer = reinterpret_cast<praenora_array_store_writer*>(&none);
    EXPECT_EQ(table->open_session(table->context, &host, bytes(""), bytes(""), &no_session,
                                  error.get()),
              kStatus + 9);
    EXPECT_EQ(no_session, nullptr);
    EXPECT_EQ(table->open_store(session, &host, bytes(""), &no_reader, out.get(), error.get()),
              kStatus + 9);
    EXPECT_EQ(no_reader, nullptr);
    no_reader = reinterpret_cast<praenora_array_store_reader*>(&none);
    EXPECT_EQ(table->open_path(session, &host, bytes(""), &no_reader, out.get(), error.get()),
              kStatus + 9);
    EXPECT_EQ(no_reader, nullptr);
    EXPECT_EQ(table->create_store(session, &host, bytes(""), &no_writer, error.get()), kStatus + 9);
    EXPECT_EQ(no_writer, nullptr);
    EXPECT_EQ(state->take_between_calls().at(kArrayStore).calls, 6u);
    // Without a place for the handle, it is the provider that refuses the call.
    fake.failing = false;
    const int before = fake.calls;
    EXPECT_EQ(table->open_session(table->context, &host, bytes(""), bytes(""), nullptr,
                                  error.get()),
              kStatus + 9);
    EXPECT_EQ(table->open_store(session, &host, bytes(""), nullptr, out.get(), error.get()),
              kStatus + 9);
    EXPECT_EQ(table->open_path(session, &host, bytes(""), nullptr, out.get(), error.get()),
              kStatus + 9);
    EXPECT_EQ(table->create_store(session, &host, bytes(""), nullptr, error.get()), kStatus + 9);
    EXPECT_EQ(table->read(reader, &host, bytes(""), nullptr, nullptr, error.get()), kStatus + 9);
    EXPECT_EQ(fake.calls, before + 5);
    EXPECT_EQ(state->take_between_calls().at(kArrayStore).calls, 5u);
    forget_timing_state(&host);
    // Without that instance, by the session's.
    table->open_store(session, &host, bytes(""), nullptr, out.get(), error.get());
    table->open_path(session, &host, bytes(""), nullptr, out.get(), error.get());
    table->create_store(session, &host, bytes(""), nullptr, error.get());
    EXPECT_EQ(state->take_between_calls().at(kArrayStore).calls, 3u);
    table->close_reader(reader);
    table->close_session(session);
}

TEST(ServiceTiming, ArrayStoreHandlesThatCannotBeKept) {
    // Without the memory for the forwarding table's own handle, the provider is not called.
    static FakeArrayStore fake;
    const praenora_array_store_v0* table = array_store_table(fake);
    const praenora_host_api host{};
    TextSink out, unused;
    praenora_array_store_session* session = nullptr;
    ASSERT_EQ(table->open_session(table->context, &host, bytes(""), bytes(""), &session,
                                  unused.get()),
              PRAENORA_STATUS_OK);
    const int before = fake.calls;
    int none = 0; // whose address no handle has
    const auto exhausted = [&](const std::string& function, auto* handle, auto&& call) {
        TextSink error;
        handle = reinterpret_cast<decltype(handle)>(&none);
        praenora_status status = PRAENORA_STATUS_OK;
        {
            const NoMemory no_memory;
            status = call(&handle, error.get());
        }
        EXPECT_EQ(status, PRAENORA_STATUS_RESOURCE_EXHAUSTED) << function;
        EXPECT_EQ(handle, nullptr) << function;
        EXPECT_EQ(error.text(), "{\"code\":6,\"details\":{\"service\":\"praenora.array-store\"},"
                                "\"message\":\"" +
                                    function + ": out of memory\"}");
    };
    praenora_array_store_session* const no_session = nullptr;
    praenora_array_store_reader* const no_reader = nullptr;
    praenora_array_store_writer* const no_writer = nullptr;
    exhausted("open_session", no_session, [&](auto** handle, praenora_sink* error) {
        return table->open_session(table->context, &host, bytes(""), bytes(""), handle, error);
    });
    exhausted("open_store", no_reader, [&](auto** handle, praenora_sink* error) {
        return table->open_store(session, &host, bytes(""), handle, out.get(), error);
    });
    exhausted("open_path", no_reader, [&](auto** handle, praenora_sink* error) {
        return table->open_path(session, &host, bytes(""), handle, out.get(), error);
    });
    exhausted("create_store", no_writer, [&](auto** handle, praenora_sink* error) {
        return table->create_store(session, &host, bytes(""), handle, error);
    });
    EXPECT_EQ(fake.calls, before);
    table->close_session(session);
}

TEST(ServiceTiming, NullArrayStoreHandlesAreRefusedWithoutTheProvider) {
    // The context of the table is one of them.
    static FakeArrayStore fake;
    const praenora_array_store_v0* table = array_store_table(fake);
    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    const praenora_array_view view{};
    praenora_array_view out_view{};
    TextSink out;
    int none = 0;
    auto* session = reinterpret_cast<praenora_array_store_session*>(&none);
    auto* reader = reinterpret_cast<praenora_array_store_reader*>(&none);
    auto* writer = reinterpret_cast<praenora_array_store_writer*>(&none);
    auto* buffer = reinterpret_cast<praenora_array_store_buffer*>(&none);
    const auto refused = [&](const std::string& message, auto&& call) {
        TextSink error;
        EXPECT_EQ(call(error.get()), PRAENORA_STATUS_INVALID_ARGUMENT) << message;
        EXPECT_EQ(error.text(), "{\"code\":2,\"details\":{\"service\":\"praenora.array-store\"},"
                                "\"message\":\"" +
                                    message + " is NULL\"}");
    };
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->describe(nullptr, out.get()), PRAENORA_STATUS_INVALID_ARGUMENT);
        refused("open_session: the context", [&](praenora_sink* error) {
            return table->open_session(nullptr, &host, bytes("{}"), bytes("{}"), &session, error);
        });
        EXPECT_EQ(session, nullptr);
        refused("open_store: the session", [&](praenora_sink* error) {
            return table->open_store(nullptr, &host, bytes("{}"), &reader, out.get(), error);
        });
        EXPECT_EQ(reader, nullptr);
        reader = reinterpret_cast<praenora_array_store_reader*>(&none);
        refused("open_path: the session", [&](praenora_sink* error) {
            return table->open_path(nullptr, &host, bytes("{}"), &reader, out.get(), error);
        });
        EXPECT_EQ(reader, nullptr);
        refused("create_store: the session", [&](praenora_sink* error) {
            return table->create_store(nullptr, &host, bytes("{}"), &writer, error);
        });
        EXPECT_EQ(writer, nullptr);
        refused("read: the reader", [&](praenora_sink* error) {
            return table->read(nullptr, &host, bytes("{}"), &buffer, &out_view, error);
        });
        EXPECT_EQ(buffer, nullptr);
        refused("create_array: the writer", [&](praenora_sink* error) {
            return table->create_array(nullptr, &host, bytes("{}"), error);
        });
        refused("write: the writer", [&](praenora_sink* error) {
            return table->write(nullptr, &host, bytes("{}"), &view, error);
        });
        refused("commit: the writer", [&](praenora_sink* error) {
            return table->commit(nullptr, &host, out.get(), error);
        });
        // Without a place for the handle either.
        refused("open_session: the context", [&](praenora_sink* error) {
            return table->open_session(nullptr, &host, bytes("{}"), bytes("{}"), nullptr, error);
        });
        refused("open_store: the session", [&](praenora_sink* error) {
            return table->open_store(nullptr, &host, bytes("{}"), nullptr, out.get(), error);
        });
        refused("open_path: the session", [&](praenora_sink* error) {
            return table->open_path(nullptr, &host, bytes("{}"), nullptr, out.get(), error);
        });
        refused("create_store: the session", [&](praenora_sink* error) {
            return table->create_store(nullptr, &host, bytes("{}"), nullptr, error);
        });
        refused("read: the reader", [&](praenora_sink* error) {
            return table->read(nullptr, &host, bytes("{}"), nullptr, nullptr, error);
        });
        table->close_session(nullptr);
        table->close_reader(nullptr);
        table->close_writer(nullptr);
    }
    EXPECT_EQ(fake.calls, 0);
    EXPECT_TRUE(out.text().empty());
    const CallTiming timing = state->end_call();
    EXPECT_EQ(services_of(timing, kArrayStore).calls, 0u);
    EXPECT_TRUE(timing.events.empty());
}

TEST(ServiceTiming, ArrayStoreHandlesAreChargedToTheirMaker) {
    // On a thread without a call of its own, each handle is charged to the instance whose call
    // made it, or made the session it came from.
    static FakeArrayStore fake;
    const praenora_array_store_v0* table = array_store_table(fake);
    const auto maker = std::make_shared<TimingState>();
    const auto named = std::make_shared<TimingState>();
    TextSink sink;
    praenora_array_store_session* session = nullptr;
    {
        const CurrentCall current(*maker);
        ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                      sink.get()),
                  PRAENORA_STATUS_OK);
    }
    maker->take_between_calls();
    praenora_array_store_reader* reader = nullptr;
    praenora_array_store_writer* writer = nullptr;
    praenora_array_store_buffer* buffer = nullptr;
    praenora_array_view view{};
    ASSERT_EQ(table->open_store(session, nullptr, bytes(""), &reader, sink.get(), sink.get()),
              PRAENORA_STATUS_OK);
    ASSERT_EQ(table->create_store(session, nullptr, bytes(""), &writer, sink.get()),
              PRAENORA_STATUS_OK);
    praenora_array_store_reader* by_path = nullptr;
    ASSERT_EQ(table->open_path(session, nullptr, bytes(""), &by_path, sink.get(), sink.get()),
              PRAENORA_STATUS_OK);
    table->read(reader, nullptr, bytes(""), &buffer, &view, sink.get());
    table->create_array(writer, nullptr, bytes(""), sink.get());
    table->write(writer, nullptr, bytes(""), &view, sink.get());
    table->commit(writer, nullptr, sink.get(), sink.get());
    EXPECT_EQ(maker->take_between_calls().at(kArrayStore).calls, 7u);
    // The host argument names another instance.
    const praenora_host_api host{};
    register_timing_state(&host, named);
    table->read(reader, &host, bytes(""), &buffer, &view, sink.get());
    table->create_array(writer, &host, bytes(""), sink.get());
    table->write(writer, &host, bytes(""), &view, sink.get());
    table->commit(writer, &host, sink.get(), sink.get());
    praenora_array_store_reader* named_reader = nullptr;
    ASSERT_EQ(table->open_path(session, &host, bytes(""), &named_reader, sink.get(), sink.get()),
              PRAENORA_STATUS_OK);
    forget_timing_state(&host);
    EXPECT_EQ(named->take_between_calls().at(kArrayStore).calls, 5u);
    EXPECT_TRUE(maker->take_between_calls().empty());
    table->close_reader(named_reader);
    EXPECT_EQ(named->take_between_calls().at(kArrayStore).calls, 1u);
    table->close_session(session);
    table->close_reader(reader);
    table->close_reader(by_path);
    table->close_writer(writer);
    EXPECT_EQ(maker->take_between_calls().at(kArrayStore).calls, 4u);
}

TEST(ServiceTiming, NestedCallCountsOnce) {
    // A forwarded call made inside another on the same thread (a Python module's
    // praenora.python.call that calls praenora.sim-core.simulate): each service's total holds its
    // own time, the inner call's left out of the outer one's, so that the totals together are not
    // above the outer call; both calls are counted, and both events keep their whole spans, the
    // inner one's inside the outer one's.
    using praenora::detail::Clock;
    static FakeSimCore sim_core;
    static FakePython python;
    const auto* sim_core_table = static_cast<const praenora_sim_core_v0*>(
        timed_service_table(PRAENORA_SIM_CORE_SERVICE, 0, &sim_core.table));
    const auto* python_table = static_cast<const praenora_python_v0*>(
        timed_service_table(PRAENORA_PYTHON_SERVICE, 0, &python.table));
    ASSERT_NE(sim_core_table, &sim_core.table);
    ASSERT_NE(python_table, &python.table);
    sim_core.sleep = std::chrono::milliseconds(20);
    python.during_call = [sim_core_table] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        TextSink result, error;
        const std::string request = "{}", model = "<sbml/>";
        EXPECT_EQ(sim_core_table->simulate(sim_core_table->context, nullptr, bytes(request),
                                           bytes(model), result.get(), error.get()),
                  kStatus + 2);
    };

    // The object is made outside every instance's call: charged nowhere.
    const std::string path = "/p", digest = "d", name = "m:C", args = "{}", method = "go";
    TextSink out, error;
    praenora_python_object* object = nullptr;
    ASSERT_EQ(python_table->create_object(python_table->context, nullptr, bytes(path),
                                          bytes(digest), bytes(name), bytes(args), &object,
                                          error.get()),
              PRAENORA_STATUS_OK);

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    Clock::time_point before, after;
    {
        const CurrentCall current(*state);
        before = Clock::now();
        EXPECT_EQ(python_table->call(object, bytes(method), bytes(args), out.get(), error.get()),
                  kStatus + 3);
        after = Clock::now();
    }
    const CallTiming timing = state->end_call();
    python_table->release_object(object);
    python.during_call = nullptr;
    EXPECT_EQ(sim_core.simulates, 1);

    const ServiceTimings python_used = services_of(timing, "praenora.python@0");
    const ServiceTimings sim_core_used = services_of(timing, "praenora.sim-core@0");
    EXPECT_EQ(python_used.calls, 1u);
    EXPECT_EQ(sim_core_used.calls, 1u);
    // Only lower bounds on the sleeps' times: a loaded machine can oversleep either one.
    EXPECT_GE(sim_core_used.total_ns,
              std::chrono::nanoseconds(std::chrono::milliseconds(20)).count());
    EXPECT_LE(python_used.total_ns + sim_core_used.total_ns,
              std::chrono::duration_cast<std::chrono::nanoseconds>(after - before).count());

    // The events in the order they ended, the inner one first, with their whole spans.
    ASSERT_EQ(event_names(timing),
              (std::vector<std::string>{"praenora.sim-core.simulate", "praenora.python.call"}));
    const auto& inner = timing.events[0];
    const auto& outer = timing.events[1];
    EXPECT_LE(outer.start, inner.start);
    EXPECT_LE(inner.end, outer.end);
    const auto span = [](const TimedEvent& event) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(event.end - event.start)
            .count();
    };
    EXPECT_EQ(sim_core_used.total_ns, span(inner));
    EXPECT_EQ(python_used.total_ns, span(outer) - span(inner));
    EXPECT_GE(python_used.total_ns, std::chrono::nanoseconds(std::chrono::milliseconds(5)).count());
}

TEST(ServiceTiming, LookupInsideACallIsLeftOut) {
    // A lookup through get_service made inside a forwarded call on the same thread (a Python
    // module's code, inside praenora.python.call), timed as the host APIs time it: left out of the
    // call's time, so that it stays in the module's own; still counted as a lookup, with its time.
    using praenora::detail::Clock;
    static FakePython python;
    const auto* table = static_cast<const praenora_python_v0*>(
        timed_service_table(PRAENORA_PYTHON_SERVICE, 0, &python.table));
    ASSERT_NE(table, &python.table);
    const std::string path = "/p", digest = "d", name = "m:C", args = "{}", method = "go";
    TextSink out, error;
    praenora_python_object* object = nullptr;
    ASSERT_EQ(table->create_object(table->context, nullptr, bytes(path), bytes(digest), bytes(name),
                                   bytes(args), &object, error.get()),
              PRAENORA_STATUS_OK);

    const auto state = std::make_shared<TimingState>();
    Clock::time_point lookup_start, lookup_end;
    python.during_call = [&state, &lookup_start, &lookup_end] {
        lookup_start = Clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        lookup_end = Clock::now();
        leave_out_of_open_call(lookup_start, lookup_end);
        state->add_lookup("praenora.sim-core", 0, lookup_start, lookup_end, true, false);
    };
    state->begin_call(true);
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->call(object, bytes(method), bytes(args), out.get(), error.get()),
                  kStatus + 3);
    }
    const CallTiming timing = state->end_call();
    python.during_call = nullptr;
    table->release_object(object);
    // Outside every forwarded call, a lookup leaves out nothing (and changes nothing).
    leave_out_of_open_call(lookup_start, lookup_end);

    const auto lookup_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(lookup_end - lookup_start).count();
    const ServiceTimings python_used = services_of(timing, "praenora.python@0");
    const ServiceTimings sim_core_used = services_of(timing, "praenora.sim-core@0");
    EXPECT_EQ(python_used.calls, 1u);
    EXPECT_EQ(python_used.lookups, 0u);
    EXPECT_EQ(sim_core_used.calls, 0u);
    EXPECT_EQ(sim_core_used.lookups, 1u);
    EXPECT_EQ(sim_core_used.lookup_ns, lookup_ns);
    EXPECT_GE(lookup_ns, std::chrono::nanoseconds(std::chrono::milliseconds(20)).count());

    // The lookup's event and the call's, whose span keeps the lookup's time.
    ASSERT_EQ(event_names(timing),
              (std::vector<std::string>{"service.lookup", "praenora.python.call"}));
    const auto& call = timing.events[1];
    EXPECT_LE(call.start, lookup_start);
    EXPECT_LE(lookup_end, call.end);
    EXPECT_EQ(python_used.total_ns,
              std::chrono::duration_cast<std::chrono::nanoseconds>(call.end - call.start).count() -
                  lookup_ns);
}

// A NULL handle is refused by the forwarding table itself, without calling the provider and
// without counting a call: INVALID_ARGUMENT, with a canonical error document (its keys sorted)
// that names the service.
TEST(ServiceTiming, NullHandleIsRefusedWithoutTheProvider) {
    static FakeSimulation simulation;
    static FakePython python;
    const praenora_simulation_v0* table = simulation_table(simulation);
    const auto* python_table = static_cast<const praenora_python_v0*>(
        timed_service_table(PRAENORA_PYTHON_SERVICE, 0, &python.table));
    ASSERT_NE(table, nullptr);
    ASSERT_NE(python_table, nullptr);

    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    const praenora_host_api host{};
    const std::string request = "{}", method = "go";
    TextSink out, simulate_error, call_error;
    {
        const CurrentCall current(*state);
        EXPECT_EQ(table->simulate(nullptr, &host, bytes(request), out.get(), simulate_error.get()),
                  PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(
            python_table->call(nullptr, bytes(method), bytes(request), out.get(), call_error.get()),
            PRAENORA_STATUS_INVALID_ARGUMENT);
    }
    EXPECT_EQ(simulate_error.text(),
              "{\"code\":2,\"details\":{\"service\":\"praenora.simulation\"},"
              "\"message\":\"simulate: the session is NULL\"}");
    EXPECT_EQ(call_error.text(), "{\"code\":2,\"details\":{\"service\":\"praenora.python\"},"
                                 "\"message\":\"call: the object is NULL\"}");
    EXPECT_TRUE(out.text().empty());
    EXPECT_EQ(simulation.calls.simulate, 0);
    EXPECT_EQ(python.calls, 0);
    const CallTiming timing = state->end_call();
    EXPECT_EQ(services_of(timing, kSimulation).calls, 0u);
    EXPECT_EQ(services_of(timing, "praenora.python@0").calls, 0u);
    EXPECT_TRUE(timing.events.empty());
}

TEST(ServiceTiming, HeaderMismatchHandsOutTheProviderTable) {
    // Any other minor, size or reserved field than this build's header describes: the provider's
    // table as it is. So is a table of a service that is not timed, or of another major.
    static FakeSimulation newer_minor, larger, reserved, other_major, untimed, timed;
    newer_minor.table.header.abi_minor = PRAENORA_SIMULATION_SERVICE_MINOR + 1;
    larger.table.header.struct_size += 8;
    reserved.table.header.reserved = 1;
    other_major.table.header.abi_major = 1;
    for (FakeSimulation* fake : {&newer_minor, &larger, &reserved, &other_major}) {
        EXPECT_EQ(timed_service_table(PRAENORA_SIMULATION_SERVICE, 0, &fake->table),
                  &fake->table);
    }
    EXPECT_EQ(timed_service_table(PRAENORA_SIMULATION_SERVICE, 1, &other_major.table),
              &other_major.table);
    EXPECT_EQ(timed_service_table("test.echo", 0, &untimed.table), &untimed.table);
    EXPECT_EQ(timed_service_table(PRAENORA_SIMULATION_SERVICE, 0, nullptr), nullptr);
    EXPECT_NE(timed_service_table(PRAENORA_SIMULATION_SERVICE, 0, &timed.table), &timed.table);
}

TEST(ServiceTiming, KernelIsNotWrapped) {
    // open_kernel() fills the kernel as the provider does; its functions are the provider's, and
    // so is the table's close_kernel.
    static FakeSimulation fake;
    const praenora_simulation_v0* table = simulation_table(fake);
    EXPECT_EQ(table->close_kernel, fake.table.close_kernel);
    praenora_simulation_session* session = nullptr;
    TextSink error;
    ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                  error.get()),
              PRAENORA_STATUS_OK);
    praenora_simulation_kernel kernel{};
    kernel.struct_size = static_cast<std::uint32_t>(sizeof kernel);
    EXPECT_EQ(table->open_kernel(session, nullptr, bytes("{}"), &kernel, error.get()),
              kStatus + 8);
    EXPECT_EQ(kernel.model, &fake.kernel_model);
    EXPECT_EQ(kernel.rhs, &FakeSimulation::rhs);
    EXPECT_EQ(kernel.state_count, 2u);
    table->close_kernel(&kernel);
    EXPECT_EQ(fake.calls.close_kernel.load(), 1);
    table->close_session(session);
}

TEST(ServiceTiming, ChargesTheCallOnTheThread) {
    // The call in flight on the calling thread is charged, before the instance its host argument
    // names: here `named`, whose instance's host API is `host`.
    static FakeConversion fake;
    const auto* table = static_cast<const praenora_model_conversion_v0*>(
        timed_service_table(PRAENORA_MODEL_CONVERSION_SERVICE, 0, &fake.table));
    const praenora_host_api host{};
    const auto named = std::make_shared<TimingState>();
    const auto on_thread = std::make_shared<TimingState>();
    register_timing_state(&host, named);
    named->begin_call(false);
    on_thread->begin_call(false);
    std::thread caller([&] {
        const CurrentCall current(*on_thread);
        TextSink text, report, error;
        table->convert(table->context, &host, bytes("{}"), bytes("x"), text.get(), report.get(),
                       error.get());
    });
    caller.join();
    const CallTiming charged = on_thread->end_call();
    EXPECT_EQ(services_of(charged, "praenora.model-conversion@0").calls, 1u);
    EXPECT_TRUE(charged.events.empty()); // no events asked for
    EXPECT_TRUE(named->end_call().services.empty());
    EXPECT_TRUE(named->take_between_calls().empty());
    forget_timing_state(&host);
    EXPECT_EQ(timing_state_of(&host), nullptr);
}

TEST(ServiceTiming, ChargesTheHandleCreatorFromAnotherThread) {
    // A session made during a call of `creator`, used from a thread without a call of its own and
    // without a host: charged to the creator's call in flight, as made on another thread; once that
    // call has ended, to its between-calls totals, never to the call that ended.
    static FakeSimulation fake;
    fake.sleep = std::chrono::milliseconds(1);
    const praenora_simulation_v0* table = simulation_table(fake);
    const auto creator = std::make_shared<TimingState>();
    creator->begin_call(true);
    praenora_simulation_session* session = nullptr;
    TextSink error;
    {
        const CurrentCall current(*creator);
        ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                      error.get()),
                  PRAENORA_STATUS_OK);
    }
    const auto simulate_elsewhere = [&] {
        std::thread other([&] {
            TextSink result, failure;
            table->simulate(session, nullptr, bytes("{}"), result.get(), failure.get());
        });
        other.join();
    };
    simulate_elsewhere();
    const CallTiming call = creator->end_call();
    const ServiceTimings during = services_of(call, kSimulation);
    EXPECT_EQ(during.calls, 2u);
    EXPECT_GE(during.total_ns, 1'000'000);
    ASSERT_EQ(call.events.size(), 2u);
    EXPECT_FALSE(call.events[0].other_thread);
    EXPECT_EQ(call.events[1].name, "praenora.simulation.simulate");
    EXPECT_TRUE(call.events[1].other_thread);

    simulate_elsewhere();
    const auto between = creator->take_between_calls();
    ASSERT_EQ(between.count(kSimulation), 1u);
    EXPECT_EQ(between.at(kSimulation).calls, 1u);
    EXPECT_GE(between.at(kSimulation).total_ns, 1'000'000);
    EXPECT_TRUE(creator->take_between_calls().empty()); // taken
    // What was charged between calls is not the next call's.
    simulate_elsewhere();
    creator->begin_call(true);
    EXPECT_TRUE(creator->end_call().services.empty());
    EXPECT_EQ(creator->take_between_calls().at(kSimulation).calls, 1u);
    table->close_session(session);
    EXPECT_EQ(creator->take_between_calls().at(kSimulation).calls, 1u); // the close
}

TEST(ServiceTiming, ChargesTheHostArgumentBeforeTheHandleCreator) {
    // From a thread without a call of its own, the instance that the host argument names is
    // charged before the handle's creator.
    static FakeSimulation fake;
    const praenora_simulation_v0* table = simulation_table(fake);
    const auto creator = std::make_shared<TimingState>();
    const auto named = std::make_shared<TimingState>();
    const praenora_host_api host{};
    register_timing_state(&host, named);
    praenora_simulation_session* session = nullptr;
    TextSink error;
    {
        const CurrentCall current(*creator);
        ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                      error.get()),
                  PRAENORA_STATUS_OK);
    }
    std::thread other([&] {
        TextSink out, failure;
        table->describe_model(session, &host, out.get(), failure.get());
    });
    other.join();
    EXPECT_EQ(named->take_between_calls().at(kSimulation).calls, 1u);
    EXPECT_EQ(creator->take_between_calls().at(kSimulation).calls, 1u); // the open_session
    forget_timing_state(&host);
    table->close_session(session);
}

TEST(ServiceTiming, UncountedWithoutAnyInstance) {
    // No call on the thread, no host argument (or one that names no instance) and no handle: the
    // call is forwarded and charged nowhere.
    static FakeConversion fake;
    const auto* table = static_cast<const praenora_model_conversion_v0*>(
        timed_service_table(PRAENORA_MODEL_CONVERSION_SERVICE, 0, &fake.table));
    const auto bystander = std::make_shared<TimingState>();
    bystander->begin_call(true);
    const praenora_host_api unknown{};
    TextSink text, report, error;
    EXPECT_EQ(table->describe(table->context, text.get()), kStatus + 1);
    EXPECT_EQ(table->convert(table->context, nullptr, bytes("{}"), bytes("x"), text.get(),
                             report.get(), error.get()),
              kStatus + 2);
    EXPECT_EQ(table->convert(table->context, &unknown, bytes("{}"), bytes("x"), text.get(),
                             report.get(), error.get()),
              kStatus + 2);
    EXPECT_EQ(fake.describes, 1);
    EXPECT_EQ(fake.converts, 2);
    EXPECT_EQ(timing_state_of(nullptr), nullptr);
    EXPECT_EQ(timing_state_of(&unknown), nullptr);
    const CallTiming timing = bystander->end_call();
    EXPECT_TRUE(timing.services.empty());
    EXPECT_TRUE(timing.events.empty());
    EXPECT_TRUE(bystander->take_between_calls().empty());
}

TEST(ServiceTiming, EventsCapped) {
    // 4097 calls in one call: 4096 events and one dropped; the totals hold all of them.
    static FakeConversion fake;
    const auto* table = static_cast<const praenora_model_conversion_v0*>(
        timed_service_table(PRAENORA_MODEL_CONVERSION_SERVICE, 0, &fake.table));
    ASSERT_EQ(kMaxTimedEventsPerCall, 4096u);
    const auto state = std::make_shared<TimingState>();
    state->begin_call(true);
    {
        const CurrentCall current(*state);
        TextSink out;
        for (std::size_t i = 0; i < kMaxTimedEventsPerCall + 1; ++i) {
            table->describe(table->context, out.get());
        }
    }
    const CallTiming timing = state->end_call();
    EXPECT_EQ(timing.events.size(), kMaxTimedEventsPerCall);
    EXPECT_EQ(timing.dropped, 1u);
    EXPECT_EQ(services_of(timing, "praenora.model-conversion@0").calls, kMaxTimedEventsPerCall + 1);
    // The next call starts with none.
    state->begin_call(true);
    const CallTiming next = state->end_call();
    EXPECT_TRUE(next.events.empty());
    EXPECT_EQ(next.dropped, 0u);
}

TEST(ServiceTiming, LookupsAreCountedByKey) {
    // A lookup during a call is the call's, with an event; between calls, the between-calls
    // totals'. Lookups of services that are not timed are counted under their own keys.
    const auto state = std::make_shared<TimingState>();
    const auto start = praenora::detail::Clock::now();
    state->begin_call(true);
    state->add_lookup("praenora.simulation", 0, start, start + std::chrono::microseconds(3),
                      true, false);
    state->add_lookup("test.absent", 2, start, start + std::chrono::microseconds(1), false, true);
    const CallTiming call = state->end_call();
    ASSERT_EQ(call.services.size(), 2u);
    EXPECT_EQ(call.services[0].first, kSimulation);
    EXPECT_EQ(call.services[0].second.lookups, 1u);
    EXPECT_EQ(call.services[0].second.lookup_ns, 3000);
    EXPECT_EQ(call.services[0].second.calls, 0u);
    EXPECT_EQ(call.services[1].first, "test.absent@2");
    EXPECT_EQ(call.services[1].second.lookups, 1u);
    ASSERT_EQ(call.events.size(), 2u);
    EXPECT_EQ(call.events[0].name, "service.lookup");
    EXPECT_EQ(call.events[0].service, kSimulation);
    EXPECT_TRUE(call.events[0].provided);
    EXPECT_FALSE(call.events[0].other_thread);
    EXPECT_FALSE(call.events[1].provided);
    EXPECT_TRUE(call.events[1].other_thread);

    state->add_lookup("praenora.simulation", 0, start, start + std::chrono::microseconds(2),
                      true, true);
    const auto between = state->take_between_calls();
    ASSERT_EQ(between.size(), 1u);
    EXPECT_EQ(between.at(kSimulation).lookups, 1u);
    EXPECT_EQ(between.at(kSimulation).lookup_ns, 2000);
}

TEST(ServiceTiming, HandleOutlivesItsInstance) {
    // The instance is gone (its state retired and released) while a handle it made is still used
    // and then closed: the calls are forwarded, charged nowhere, and the state goes with the
    // handle.
    static FakeSimulation fake;
    const praenora_simulation_v0* table = simulation_table(fake);
    auto state = std::make_shared<TimingState>();
    const std::weak_ptr<TimingState> watch = state;
    TimingState* const raw = state.get();
    praenora_simulation_session* session = nullptr;
    TextSink error;
    state->begin_call(false);
    {
        const CurrentCall current(*state);
        ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                      error.get()),
                  PRAENORA_STATUS_OK);
    }
    static_cast<void>(state->end_call());
    state->retire();
    state.reset();
    ASSERT_FALSE(watch.expired()); // the handle holds it
    std::thread other([&] {
        TextSink out, failure;
        EXPECT_EQ(table->simulate(session, nullptr, bytes("{}"), out.get(), failure.get()),
                  kStatus + 4);
    });
    other.join();
    EXPECT_EQ(fake.calls.simulate.load(), 1);
    EXPECT_TRUE(raw->take_between_calls().empty());
    table->close_session(session);
    EXPECT_EQ(fake.calls.close_session.load(), 1);
    EXPECT_TRUE(watch.expired());
}

TEST(ServiceTiming, AbandonedCallKeepsCallingSafely) {
    // Like a module whose call never returns (fx-hang): its thread, and another of its own, keep
    // calling the service while the call is abandoned (ended), its between-calls totals are
    // taken, and the instance is retired and its state released. What was made before the
    // retirement is counted once, nothing is counted afterwards, and nothing races (the sanitizer
    // builds run this too).
    static FakeSimulation fake;
    fake.quiet = true;
    const praenora_simulation_v0* table = simulation_table(fake);
    auto state = std::make_shared<TimingState>();
    TimingState* const raw = state.get();
    state->begin_call(true);
    praenora_simulation_session* session = nullptr;
    TextSink error;
    {
        const CurrentCall current(*state);
        ASSERT_EQ(table->open_session(table->context, nullptr, bytes(""), bytes(""), &session,
                                      error.get()),
                  PRAENORA_STATUS_OK);
    }
    std::atomic<bool> stop{false};
    std::atomic<int> made{0};
    // The task holds the state, as the worker's task holds the instance's host context.
    std::thread worker([state, table, session, &stop, &made] {
        const CurrentCall current(*state);
        while (!stop.load()) {
            TextSink out, failure;
            table->simulate(session, nullptr, bytes("{}"), out.get(), failure.get());
            made.fetch_add(1);
        }
    });
    std::thread helper([table, session, &stop] {
        while (!stop.load()) {
            TextSink out, failure;
            table->describe_model(session, nullptr, out.get(), failure.get());
        }
    });
    while (made.load() < 50) {
        std::this_thread::yield();
    }
    const CallTiming abandoned = state->end_call();
    std::uint64_t counted = services_of(abandoned, kSimulation).calls;
    EXPECT_GE(counted, 51u); // open_session and 50 simulate at least
    EXPECT_LE(abandoned.events.size(), kMaxTimedEventsPerCall);
    const auto take = [&] {
        const auto between = raw->take_between_calls();
        if (between.count(kSimulation) != 0) {
            counted += between.at(kSimulation).calls;
        }
    };
    for (int i = 0; i < 20; ++i) {
        take();
    }
    const int before = made.load();
    state->retire();
    state.reset(); // the worker's task and the session still hold it
    take();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    stop.store(true);
    worker.join();
    helper.join();
    take(); // what began before the retirement
    // Every simulate that ended before the retirement, the open_session included; nothing twice.
    EXPECT_GE(counted, static_cast<std::uint64_t>(before) + 1);
    EXPECT_LE(counted, static_cast<std::uint64_t>(fake.calls.simulate.load() +
                                                  fake.calls.describe_model.load() + 1));
    // From now on nothing is counted: the session's creator is retired.
    TextSink out, failure;
    table->simulate(session, nullptr, bytes("{}"), out.get(), failure.get());
    EXPECT_TRUE(raw->take_between_calls().empty());
    table->close_session(session);
}

namespace {

// The largest amounts a module host's report may hold: a time, and a count, the largest a status
// snapshot holds.
constexpr std::int64_t kLargest = std::numeric_limits<std::int64_t>::max();
constexpr std::uint64_t kLargestCount = praenora::detail::kMaxCount;

// What a module host may report of a service it looked up: every amount at its largest.
ServiceTimings huge() {
    ServiceTimings used;
    used.lookups = kLargestCount;
    used.lookup_ns = kLargest;
    return used;
}

// A report's call with the services `keys` (sorted), each looked up with an event.
CallTiming reported(const std::vector<std::string>& keys) {
    CallTiming call;
    for (const std::string& key : keys) {
        call.services.emplace_back(key, huge());
        TimedEvent event;
        event.name = "service.lookup";
        event.service = key;
        call.events.push_back(std::move(event));
    }
    return call;
}

std::vector<std::string> keys_of(const std::vector<std::pair<std::string, ServiceTimings>>& used) {
    std::vector<std::string> keys;
    for (const auto& entry : used) {
        keys.push_back(entry.first);
    }
    return keys;
}

} // namespace

TEST(ServiceTiming, ReportedKeysShareTheLookupCap) {
    // A module host's reports let in keys under the instance's cap, which its own lookups and every
    // report share: 60 keys looked up here, then 10 fresh ones reported, of which 4 fit; the timed
    // services' keys always come in, and a key counted already comes in again.
    const auto state = std::make_shared<TimingState>();
    const auto start = praenora::detail::Clock::now();
    for (int i = 0; i < 60; ++i) {
        state->add_lookup("test.local" + std::to_string(i), 0, start, start, false, false);
    }
    std::vector<std::string> fresh;
    for (int i = 0; i < 10; ++i) {
        fresh.push_back("test.reported" + std::to_string(i) + "@0");
    }
    std::vector<std::string> keys = fresh;
    keys.push_back(kSimulation);
    std::sort(keys.begin(), keys.end());
    CallTiming call = reported(keys);
    TimedEvent run;
    run.name = "praenora.simulation.run";
    run.service = kSimulation;
    call.events.push_back(run);
    std::vector<std::pair<std::string, ServiceTimings>> between = {{"test.local3@0", huge()},
                                                                   {"test.later@0", huge()}};
    admit_reported_keys(state.get(), call, between);
    // The first four fresh keys in their order, and the timed service's.
    EXPECT_EQ(keys_of(call.services),
              (std::vector<std::string>{kSimulation, "test.reported0@0", "test.reported1@0",
                                        "test.reported2@0", "test.reported3@0"}));
    // The events of the keys left out are gone; the others stay, in their order.
    std::vector<std::string> events;
    for (const TimedEvent& event : call.events) {
        events.push_back(event.service);
    }
    EXPECT_EQ(events,
              (std::vector<std::string>{kSimulation, "test.reported0@0", "test.reported1@0",
                                        "test.reported2@0", "test.reported3@0", kSimulation}));
    EXPECT_EQ(keys_of(between), (std::vector<std::string>{"test.local3@0"}));

    // The cap is the step's for good: a lookup of a new key is not counted any more, nor a later
    // report's new key, while the counted ones still are.
    state->add_lookup("test.local99", 0, start, start, false, false);
    EXPECT_TRUE(state->take_between_calls().count("test.local99@0") == 0);
    CallTiming later = reported({"test.reported0@0", "test.reported9@0"});
    std::vector<std::pair<std::string, ServiceTimings>> none;
    admit_reported_keys(state.get(), later, none);
    EXPECT_EQ(keys_of(later.services), (std::vector<std::string>{"test.reported0@0"}));
    EXPECT_EQ(later.events.size(), 1u);
    EXPECT_EQ(kMaxLookupKeys, 64u);

    // Once the instance is gone, nothing is.
    state->retire();
    CallTiming retired = reported({kSimulation});
    admit_reported_keys(state.get(), retired, none);
    EXPECT_TRUE(retired.services.empty());
    EXPECT_TRUE(retired.events.empty());
}

TEST(ServiceTiming, ReportedNamesAreCappedAsLookups) {
    // A name counts as long as the module host measured it, before it wrote each byte that is not
    // UTF-8 as U+FFFD: so the cap is the one of a lookup in this process.
    const std::string replacement = "\xEF\xBF\xBD";
    EXPECT_EQ(reported_name_bytes(""), 0u);
    EXPECT_EQ(reported_name_bytes("test.a"), 6u);
    EXPECT_EQ(reported_name_bytes("a" + replacement + "b" + replacement), 4u);
    EXPECT_EQ(reported_name_bytes("\xEF\xBF"), 2u); // not a whole U+FFFD
    std::string replaced;
    for (std::size_t i = 0; i < kMaxLookupNameBytes; ++i) {
        replaced += replacement;
    }
    const auto state = std::make_shared<TimingState>();
    for (const std::string& name :
         {std::string(kMaxLookupNameBytes, 'a'), std::string(kMaxLookupNameBytes + 1, 'b'),
          replaced, replaced + "c", replaced.substr(3) + "d"}) {
        SCOPED_TRACE(name.size());
        CallTiming call = reported({name + "@0"});
        std::vector<std::pair<std::string, ServiceTimings>> none;
        admit_reported_keys(state.get(), call, none);
        EXPECT_EQ(call.services.size(), reported_name_bytes(name) <= kMaxLookupNameBytes ? 1u : 0u);
    }
    EXPECT_EQ(state->admit_reported_key("no-major"), false);
}

TEST(ServiceTiming, ReportedKeysWithoutAStateAreTheTimedServicesOnly) {
    // Without the instance's timing state, no cap can be shared: only the timed services' keys,
    // at most five, come in.
    CallTiming call = reported(
        {"praenora.model-conversion@0", "praenora.sim-core@0", kSimulation, "test.other@1"});
    std::vector<std::pair<std::string, ServiceTimings>> between = {{"praenora.python@0", huge()},
                                                                   {"test.other@1", huge()}};
    admit_reported_keys(nullptr, call, between);
    EXPECT_EQ(keys_of(call.services),
              (std::vector<std::string>{"praenora.model-conversion@0", "praenora.sim-core@0",
                                        kSimulation}));
    EXPECT_EQ(call.events.size(), 3u);
    EXPECT_EQ(keys_of(between), (std::vector<std::string>{"praenora.python@0"}));
}

TEST(ServiceTiming, ReportedTotalsSaturate) {
    // Amounts as large as a module host may report them add up to their limit, never past it:
    // 2^63 - 1 nanoseconds, and 2^53 - 1 calls or lookups, the largest count of a status snapshot.
    EXPECT_EQ(kLargestCount, (std::uint64_t{1} << 53) - 1);
    const auto state = std::make_shared<TimingState>();
    ServiceTimings used = huge();
    used.calls = kLargestCount;
    used.total_ns = kLargest;
    CallTiming between;
    between.services = {{kSimulation, used}, {"test.other@1", huge()}};
    for (int i = 0; i < 3; ++i) {
        state->add_between_calls(between);
    }
    const auto start = praenora::detail::Clock::now();
    state->add_lookup("test.other", 1, start, start + std::chrono::microseconds(1), true, false);
    const auto taken = state->take_between_calls();
    const ServiceTimings& simulation = taken.at(kSimulation);
    EXPECT_EQ(simulation.calls, kLargestCount);
    EXPECT_EQ(simulation.total_ns, kLargest);
    EXPECT_EQ(simulation.lookups, kLargestCount);
    EXPECT_EQ(simulation.lookup_ns, kLargest);
    EXPECT_EQ(taken.at("test.other@1").lookup_ns, kLargest);
    EXPECT_EQ(taken.at("test.other@1").lookups, kLargestCount); // one more counted, and capped

    CallTiming call;
    for (int i = 0; i < 3; ++i) {
        praenora::detail::add_service_timings(call, kSimulation, used);
    }
    ASSERT_EQ(call.services.size(), 1u);
    EXPECT_EQ(call.services[0].second.calls, kLargestCount);
    EXPECT_EQ(call.services[0].second.total_ns, kLargest);

    // And the helpers themselves, both ways.
    using praenora::detail::saturating_add;
    EXPECT_EQ(saturating_add(kLargest, std::int64_t{1}), kLargest);
    EXPECT_EQ(saturating_add(std::numeric_limits<std::int64_t>::min(), std::int64_t{-1}),
              std::numeric_limits<std::int64_t>::min());
    EXPECT_EQ(saturating_add(std::int64_t{-5}, std::int64_t{7}), 2);
    using praenora::detail::add_count;
    EXPECT_EQ(add_count(kLargestCount, 1), kLargestCount);
    EXPECT_EQ(add_count(std::numeric_limits<std::uint64_t>::max(), 0), kLargestCount);
    EXPECT_EQ(add_count(1, std::numeric_limits<std::uint64_t>::max()), kLargestCount);
    EXPECT_EQ(add_count(kLargestCount - 1, 1), kLargestCount);
    EXPECT_EQ(add_count(2, 3), 5u);
}
