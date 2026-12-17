// praenora.sdk._native (native_module.hpp). Its functions find their host in a per-thread stack of
// call targets, and call it, and the service tables it returns, with the interpreter's lock
// released, so that a host or a provider that blocks (a module host writing to its channel, a
// simulation) never holds up other Python threads, and a provider implemented in Python takes the
// lock on the same thread without a deadlock.
#include "native_module.hpp"

#include "documents.hpp"

#include <praenora/sdk/abi.h>
#include <praenora/sdk/model_conversion.h>
#include <praenora/sdk/sim_core.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace praenora::detail::python {

namespace {

thread_local const ScopedCallTarget* t_innermost = nullptr;
std::atomic<const praenora_provider_host*> g_default_provider{nullptr};

CallTarget current_target() noexcept {
    if (t_innermost != nullptr) {
        return t_innermost->target();
    }
    return CallTarget{nullptr, g_default_provider.load(std::memory_order_acquire)};
}

void write_record(const CallTarget& target, std::int32_t level,
                  const std::string& message) noexcept {
    if (target.host != nullptr && target.host->log != nullptr) {
        target.host->log(target.host->context, level, message.data(), message.size());
    } else if (target.host == nullptr) {
        log_to_provider(target.provider, level, message);
    }
}

bool record_enabled(const CallTarget& target, std::int32_t level) noexcept {
    if (target.host != nullptr) {
        return target.host->log_enabled == nullptr ||
               target.host->log_enabled(target.host->context, level) != 0;
    }
    if (target.provider != nullptr) {
        return target.provider->log_enabled == nullptr ||
               target.provider->log_enabled(target.provider->context, level) != 0;
    }
    return false;
}

bool cancel_flag(const CallTarget& target) noexcept {
    return target.host != nullptr && target.host->cancel_requested != nullptr &&
           target.host->cancel_requested(target.host->context) != 0;
}

bool valid_level(int level) {
    if (level < PRAENORA_LOG_TRACE || level > PRAENORA_LOG_CRITICAL) {
        PyErr_Format(PyExc_ValueError, "%d is not a log level (0 to 5)", level);
        return false;
    }
    return true;
}

PyObject* native_log(PyObject*, PyObject* args) {
    int level = 0;
    PyObject* message = nullptr;
    if (!PyArg_ParseTuple(args, "iU:log", &level, &message) || !valid_level(level)) {
        return nullptr;
    }
    std::string text;
    try {
        text = utf8_of(message);
    } catch (const std::exception&) {
        return PyErr_NoMemory();
    }
    const CallTarget target = current_target();
    PyThreadState* saved = PyEval_SaveThread();
    write_record(target, level, text);
    PyEval_RestoreThread(saved);
    Py_RETURN_NONE;
}

PyObject* native_log_enabled(PyObject*, PyObject* args) {
    int level = 0;
    if (!PyArg_ParseTuple(args, "i:log_enabled", &level) || !valid_level(level)) {
        return nullptr;
    }
    const CallTarget target = current_target();
    PyThreadState* saved = PyEval_SaveThread();
    const bool enabled = record_enabled(target, level);
    PyEval_RestoreThread(saved);
    return PyBool_FromLong(enabled ? 1 : 0);
}

PyObject* native_cancel_requested(PyObject*, PyObject*) {
    const CallTarget target = current_target();
    PyThreadState* saved = PyEval_SaveThread();
    const bool requested = cancel_flag(target);
    PyEval_RestoreThread(saved);
    return PyBool_FromLong(requested ? 1 : 0);
}

// Services -------------------------------------------------------------------------------------
//
// get_service() reports what the host of the call on the calling thread has for a service, as
// (kind, value); the functions of each service take the capsule it returned and bytes, call the
// table with the lock released and return the status and the bytes the sinks collected. The Python
// layer (praenora.sdk._services) does every check of its own arguments and every raise.

// What get_service() reports.
enum ServiceKind : int {
    kNoCall = 0,   // no call runs on the thread: there is no host to ask
    kNoTable = 1,  // the host returned NULL
    kUnusable = 2, // the table fails a check; the value is the reason
    kTable = 3,    // the value is a capsule of the table
};

// The services the native module reads; a capsule's context points to its service's.
struct Service {
    const char* name;
    std::uint32_t major;
    std::size_t base_size;
};

const Service kSimCore{PRAENORA_SIM_CORE_SERVICE, PRAENORA_SIM_CORE_SERVICE_MAJOR,
                       PRAENORA_SIM_CORE_V0_BASE_SIZE};
const Service kModelConversion{PRAENORA_MODEL_CONVERSION_SERVICE,
                               PRAENORA_MODEL_CONVERSION_SERVICE_MAJOR,
                               PRAENORA_MODEL_CONVERSION_V0_BASE_SIZE};

// The name of the capsules of tables. A capsule holds the table, which lasts as long as the
// process, so it needs no destructor; its context is the Service it is a table of.
constexpr const char* kCapsuleName = "praenora.sdk._native.service";

// A sink that collects what it is given. A write that cannot be kept (out of memory) is refused
// with RESOURCE_EXHAUSTED.
class StringSink {
public:
    StringSink() noexcept : sink_{this, &StringSink::write} {}
    StringSink(const StringSink&) = delete;
    StringSink& operator=(const StringSink&) = delete;

    praenora_sink* sink() noexcept { return &sink_; }
    const std::string& bytes() const noexcept { return bytes_; }

private:
    static praenora_status PRAENORA_CALL write(void* context, const char* data,
                                               std::size_t size) noexcept {
        if (size == 0) {
            return PRAENORA_STATUS_OK;
        }
        if (data == nullptr) {
            return PRAENORA_STATUS_INVALID_ARGUMENT;
        }
        try {
            static_cast<StringSink*>(context)->bytes_.append(data, size);
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
        return PRAENORA_STATUS_OK;
    }

    praenora_sink sink_;
    std::string bytes_;
};

// A buffer that PyArg_ParseTuple's "y*" filled, released when it goes out of scope (the
// interpreter's lock held, as it is at the end of the native functions). Its bytes stay valid
// while the lock is released: the arguments hold their objects.
class Buffer {
public:
    Buffer() noexcept = default;
    ~Buffer() {
        if (view.obj != nullptr) {
            PyBuffer_Release(&view);
        }
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    praenora_bytes bytes() const noexcept {
        return {static_cast<const char*>(view.buf), static_cast<std::size_t>(view.len)};
    }

    Py_buffer view{};
};

// The bytes of `text` as a Python bytes object, or null with a Python exception set.
PyObject* bytes_object(const std::string& text) {
    return PyBytes_FromStringAndSize(text.data(), static_cast<Py_ssize_t>(text.size()));
}

// Why `table`, the host's table of `service`, cannot be used; empty when it can. The header comes
// first: the functions are read only once struct_size covers them.
std::string unusable_reason(const Service& service, const void* table) {
    praenora_api_header header{};
    std::memcpy(&header, table, sizeof header);
    if (header.abi_major != service.major) {
        return "the table reports major " + std::to_string(header.abi_major) + "; " + service.name +
               "@" + std::to_string(service.major) + " needs major " +
               std::to_string(service.major);
    }
    if (header.reserved != 0) {
        return "the table's header.reserved is " + std::to_string(header.reserved) +
               "; it must be 0";
    }
    if (header.struct_size < service.base_size) {
        return "the table's header.struct_size " + std::to_string(header.struct_size) +
               " is below " + std::to_string(service.base_size) + ", the size of the v0.0 table";
    }
    std::vector<const char*> null_functions;
    if (&service == &kSimCore) {
        const auto* sim_core = static_cast<const praenora_sim_core_v0*>(table);
        if (sim_core->describe == nullptr) {
            null_functions.push_back("describe");
        }
        if (sim_core->simulate == nullptr) {
            null_functions.push_back("simulate");
        }
    } else {
        const auto* conversion = static_cast<const praenora_model_conversion_v0*>(table);
        if (conversion->describe == nullptr) {
            null_functions.push_back("describe");
        }
        if (conversion->convert == nullptr) {
            null_functions.push_back("convert");
        }
    }
    if (null_functions.empty()) {
        return {};
    }
    if (null_functions.size() == 1) {
        return std::string("the table's function ") + null_functions.front() + " is NULL";
    }
    return std::string("the table's functions ") + null_functions[0] + " and " + null_functions[1] +
           " are NULL";
}

// get_service(name, major) -> (kind, value): see ServiceKind. Only the two services' names and
// majors are accepted (ValueError otherwise).
PyObject* native_get_service(PyObject*, PyObject* args) {
    PyObject* name_object = nullptr;
    long long major = 0;
    if (!PyArg_ParseTuple(args, "UL:get_service", &name_object, &major)) {
        return nullptr;
    }
    Py_ssize_t name_size = 0;
    const char* name = PyUnicode_AsUTF8AndSize(name_object, &name_size);
    if (name == nullptr) {
        return nullptr;
    }
    const Service* service = nullptr;
    for (const Service* known : {&kSimCore, &kModelConversion}) {
        if (static_cast<std::size_t>(name_size) == std::strlen(known->name) &&
            std::memcmp(name, known->name, static_cast<std::size_t>(name_size)) == 0) {
            service = known;
        }
    }
    if (service == nullptr) {
        PyErr_Format(PyExc_ValueError, "get_service() reads %s and %s, not %R", kSimCore.name,
                     kModelConversion.name, name_object);
        return nullptr;
    }
    if (major != static_cast<long long>(service->major)) {
        PyErr_Format(PyExc_ValueError, "get_service() reads %s@%u, not major %lld", service->name,
                     static_cast<unsigned>(service->major), major);
        return nullptr;
    }
    const CallTarget target = current_target();
    if (target.host == nullptr) {
        return Py_BuildValue("(iO)", static_cast<int>(kNoCall), Py_None);
    }
    if (target.host->get_service == nullptr) {
        return Py_BuildValue("(iO)", static_cast<int>(kNoTable), Py_None);
    }
    PyThreadState* saved = PyEval_SaveThread();
    const void* table = target.host->get_service(target.host->context, service->name,
                                                 std::strlen(service->name), service->major);
    PyEval_RestoreThread(saved);
    if (table == nullptr) {
        return Py_BuildValue("(iO)", static_cast<int>(kNoTable), Py_None);
    }
    std::string reason;
    try {
        reason = unusable_reason(*service, table);
    } catch (const std::exception&) {
        return PyErr_NoMemory();
    }
    if (!reason.empty()) {
        return Py_BuildValue("(is#)", static_cast<int>(kUnusable), reason.data(),
                             static_cast<Py_ssize_t>(reason.size()));
    }
    PyObject* capsule = PyCapsule_New(const_cast<void*>(table), kCapsuleName, nullptr);
    if (capsule == nullptr) {
        return nullptr;
    }
    if (PyCapsule_SetContext(capsule, const_cast<Service*>(service)) != 0) {
        Py_DECREF(capsule);
        return nullptr;
    }
    return Py_BuildValue("(iN)", static_cast<int>(kTable), capsule);
}

// The table of `service` that `capsule` holds, or null with TypeError set when it holds none (a
// table of the other service, or another object).
template <typename Table>
const Table* table_of(PyObject* capsule, const Service& service, const char* function) {
    if (!PyCapsule_IsValid(capsule, kCapsuleName)) {
        PyErr_Format(PyExc_TypeError, "%s() needs a table of %s from get_service(), not %s",
                     function, service.name, Py_TYPE(capsule)->tp_name);
        return nullptr;
    }
    const void* held = PyCapsule_GetContext(capsule);
    if (held != &service) {
        const char* other = held == &kSimCore           ? kSimCore.name
                            : held == &kModelConversion ? kModelConversion.name
                                                        : "another service";
        PyErr_Format(PyExc_TypeError, "%s() needs a table of %s, not one of %s", function,
                     service.name, other);
        return nullptr;
    }
    return static_cast<const Table*>(PyCapsule_GetPointer(capsule, kCapsuleName));
}

// describe() of either service, for the native function `function`: (status, out_bytes).
template <typename Table>
PyObject* describe_service(PyObject* args, const Service& service, const char* function) {
    PyObject* capsule = nullptr;
    if (!PyArg_UnpackTuple(args, function, 1, 1, &capsule)) {
        return nullptr;
    }
    const Table* table = table_of<Table>(capsule, service, function);
    if (table == nullptr) {
        return nullptr;
    }
    StringSink out;
    PyThreadState* saved = PyEval_SaveThread();
    const praenora_status status = table->describe(table->context, out.sink());
    PyEval_RestoreThread(saved);
    return Py_BuildValue("(iN)", static_cast<int>(status), bytes_object(out.bytes()));
}

PyObject* native_sim_core_describe(PyObject*, PyObject* args) {
    return describe_service<praenora_sim_core_v0>(args, kSimCore, "sim_core_describe");
}

PyObject* native_model_conversion_describe(PyObject*, PyObject* args) {
    return describe_service<praenora_model_conversion_v0>(args, kModelConversion,
                                                          "model_conversion_describe");
}

// sim_core_simulate(capsule, request, model) -> (status, result_bytes, error_bytes).
PyObject* native_sim_core_simulate(PyObject*, PyObject* args) {
    PyObject* capsule = nullptr;
    Buffer request;
    Buffer model;
    if (!PyArg_ParseTuple(args, "Oy*y*:sim_core_simulate", &capsule, &request.view, &model.view)) {
        return nullptr;
    }
    const auto* table = table_of<praenora_sim_core_v0>(capsule, kSimCore, "sim_core_simulate");
    if (table == nullptr) {
        return nullptr;
    }
    const CallTarget target = current_target();
    StringSink result;
    StringSink error;
    PyThreadState* saved = PyEval_SaveThread();
    const praenora_status status = table->simulate(table->context, target.host, request.bytes(),
                                                   model.bytes(), result.sink(), error.sink());
    PyEval_RestoreThread(saved);
    return Py_BuildValue("(iNN)", static_cast<int>(status), bytes_object(result.bytes()),
                         bytes_object(error.bytes()));
}

// model_conversion_convert(capsule, options, source) -> (status, text_bytes, report_bytes,
// error_bytes).
PyObject* native_model_conversion_convert(PyObject*, PyObject* args) {
    PyObject* capsule = nullptr;
    Buffer options;
    Buffer source;
    if (!PyArg_ParseTuple(args, "Oy*y*:model_conversion_convert", &capsule, &options.view,
                          &source.view)) {
        return nullptr;
    }
    const auto* table = table_of<praenora_model_conversion_v0>(capsule, kModelConversion,
                                                               "model_conversion_convert");
    if (table == nullptr) {
        return nullptr;
    }
    const CallTarget target = current_target();
    StringSink text;
    StringSink report;
    StringSink error;
    PyThreadState* saved = PyEval_SaveThread();
    const praenora_status status =
        table->convert(table->context, target.host, options.bytes(), source.bytes(), text.sink(),
                       report.sink(), error.sink());
    PyEval_RestoreThread(saved);
    return Py_BuildValue("(iNNN)", static_cast<int>(status), bytes_object(text.bytes()),
                         bytes_object(report.bytes()), bytes_object(error.bytes()));
}

PyMethodDef kMethods[] = {
    {"log", native_log, METH_VARARGS,
     "log(level, message): a log record of the call that runs on this thread, or of the "
     "provider outside calls."},
    {"log_enabled", native_log_enabled, METH_VARARGS,
     "log_enabled(level): whether a record at that level would be kept."},
    {"cancel_requested", native_cancel_requested, METH_NOARGS,
     "cancel_requested(): whether the call that runs on this thread was asked to end."},
    {"get_service", native_get_service, METH_VARARGS,
     "get_service(name, major) -> (kind, value): the table of praenora.sim-core@0 or "
     "praenora.model-conversion@0 that the host of the call on this thread has: (0, None) when "
     "no call runs, (1, None) when the host has none, (2, reason) when it cannot be used, "
     "(3, table) otherwise."},
    {"sim_core_describe", native_sim_core_describe, METH_VARARGS,
     "sim_core_describe(table) -> (status, out_bytes)."},
    {"sim_core_simulate", native_sim_core_simulate, METH_VARARGS,
     "sim_core_simulate(table, request, model) -> (status, result_bytes, error_bytes), for the "
     "call that runs on this thread."},
    {"model_conversion_describe", native_model_conversion_describe, METH_VARARGS,
     "model_conversion_describe(table) -> (status, out_bytes)."},
    {"model_conversion_convert", native_model_conversion_convert, METH_VARARGS,
     "model_conversion_convert(table, options, source) -> (status, text_bytes, report_bytes, "
     "error_bytes), for the call that runs on this thread."},
    {nullptr, nullptr, 0, nullptr}};

PyModuleDef kModule = {PyModuleDef_HEAD_INIT,
                       "praenora.sdk._native",
                       "The runtime's side of praenora.sdk: records, the cancel flag and the "
                       "services of the call that runs on the calling thread.",
                       -1,
                       kMethods,
                       nullptr,
                       nullptr,
                       nullptr,
                       nullptr};

} // namespace

ScopedCallTarget::ScopedCallTarget(CallTarget target) noexcept
    : target_(target), outer_(t_innermost) {
    t_innermost = this;
}

ScopedCallTarget::~ScopedCallTarget() { t_innermost = outer_; }

void set_default_provider(const praenora_provider_host* provider) noexcept {
    const praenora_provider_host* none = nullptr;
    g_default_provider.compare_exchange_strong(none, provider, std::memory_order_acq_rel);
}

void log_to_provider(const praenora_provider_host* provider, std::int32_t level,
                     const std::string& message) noexcept {
    if (provider != nullptr && provider->log != nullptr) {
        provider->log(provider->context, level, message.data(), message.size());
    }
}

PyObject* create_native_module() {
    PyObject* module = PyModule_Create(&kModule);
    if (module == nullptr) {
        return nullptr;
    }
    if (PyDict_SetItemString(PyImport_GetModuleDict(), "praenora.sdk._native", module) < 0) {
        Py_DECREF(module);
        return nullptr;
    }
    return module;
}

} // namespace praenora::detail::python
