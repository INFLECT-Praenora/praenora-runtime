// The provider sim-core: offers praenora.sim-core@0.0 (include/praenora/sdk/sim_core.h;
// normative: docs/specs/sim-core-service.md) with the Python environment's library
// inflect-sim-core. Its table is implemented in Python, by the class praenora_sim_core:Service of
// its Python sources (python/praenora_sim_core/), through the shared glue of the providers that run
// Python (src/providers/python/common/service_glue.hpp).
//
// start() starts the process's Python core and creates the class's one object, which imports the
// library (PythonProviderObject::start()), then calls the object's describe once and keeps the
// table's describe document: the service, its version, the manifest's engine object and what the
// object describes (the model kinds and engines of the installed library). simulate() does steps 1
// to 5 of the service's order of work itself, with the checks that every provider of the service
// shares (src/providers/common/sim_core_request.hpp), and hands the request it checked and the
// model's text to the object's simulate, with the calling module's host API, so that the object's
// records and its one poll of cancellation are that module's; the object does the rest. The glue
// never polls cancellation itself. It writes the object's error documents with details.service,
// and its result as canonical JSON, at most 16 MiB (sim_core_documents.hpp). Built with
// praenora_add_python_provider() (src/providers/sim-core/CMakeLists.txt): it links the provider
// interface and the support library of the providers that run Python only, and no Python. No
// exception leaves a function of the provider.
#include "provider_abi.h"
#include "service_glue.hpp"
#include "sim_core_documents.hpp"
#include "sim_core_request.hpp"

#include <praenora/sdk/abi.h>
#include <praenora/sdk/sim_core.h>
#include <praenora/sdk/status.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <variant>

namespace {

namespace sim_core = praenora::detail::sim_core;
namespace documents = praenora::sim_core_provider;
using praenora::detail::python::log_to;
using praenora::detail::python::PythonProviderObject;
using praenora::detail::python::TextSink;
using praenora::detail::python::usable;

// The class of the provider's Python object.
constexpr const char* kCallable = "praenora_sim_core:Service";

// The provider's Python object and the table's describe document, once start() made both.
std::atomic<const PythonProviderObject*> the_object{nullptr};
std::atomic<const std::string*> the_description{nullptr};

// Writes the error document of `refusal` to error_json, which is usable; returns its status. An
// error document that error_json refuses leaves the status as it is.
praenora_status refuse(praenora_sink* error_json, const sim_core::Refusal& refusal) noexcept {
    try {
        const std::string text = sim_core::error_document(refusal);
        static_cast<void>(error_json->write(error_json->context, text.data(), text.size()));
    } catch (...) {
        // Out of memory: the status alone reports the failure.
    }
    return refusal.code;
}

praenora_status refuse(praenora_sink* error_json, praenora_status code,
                       const std::string& message) noexcept {
    try {
        return refuse(error_json, sim_core::Refusal{code, PRAENORA_SIM_CORE_SERVICE ": " + message,
                                                    nlohmann::json::object()});
    } catch (...) {
        return code;
    }
}

// Whether `host` covers the member of `size` bytes at `offset`.
bool covers(const praenora_host_api& host, std::size_t offset, std::size_t size) noexcept {
    return host.struct_size >= offset + size;
}

// A module's host API as the Python core takes it, which is one of ABI v0 at least
// PRAENORA_HOST_API_V0_BASE_SIZE long: `host` itself, or, when its struct_size ends before a
// callback, a copy in `copy` of what it covers, the callbacks it does not cover NULL, so that they
// are never called (the core calls no NULL callback). NULL stays NULL.
const praenora_host_api* host_for_python(const praenora_host_api* host,
                                         praenora_host_api& copy) noexcept {
    if (host == nullptr || host->struct_size >= PRAENORA_HOST_API_V0_BASE_SIZE) {
        return host;
    }
    copy = praenora_host_api{};
    copy.struct_size = static_cast<std::uint32_t>(sizeof(praenora_host_api));
    copy.abi_major = host->abi_major;
    copy.abi_minor = host->abi_minor;
    if (covers(*host, offsetof(praenora_host_api, context), sizeof host->context)) {
        copy.context = host->context;
    }
    if (covers(*host, offsetof(praenora_host_api, log), sizeof host->log)) {
        copy.log = host->log;
    }
    if (covers(*host, offsetof(praenora_host_api, log_enabled), sizeof host->log_enabled)) {
        copy.log_enabled = host->log_enabled;
    }
    if (covers(*host, offsetof(praenora_host_api, cancel_requested),
               sizeof host->cancel_requested)) {
        copy.cancel_requested = host->cancel_requested;
    }
    return &copy;
}

// ---------------------------------------------------------------------------------------------
// The service's functions.

praenora_status PRAENORA_CALL describe(void*, praenora_sink* out_json) noexcept {
    if (!usable(out_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    const std::string* description = the_description.load();
    if (description == nullptr) {
        return PRAENORA_STATUS_INVALID_STATE;
    }
    return out_json->write(out_json->context, description->data(), description->size());
}

praenora_status PRAENORA_CALL simulate(void*, const praenora_host_api* host,
                                       praenora_bytes request_json, praenora_bytes model,
                                       praenora_sink* result_json,
                                       praenora_sink* error_json) noexcept {
    if (!usable(error_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    try {
        // 1 to 5: the arguments, the sizes, the request, the model's bytes and the grid.
        if (!usable(result_json)) {
            return refuse(error_json, PRAENORA_STATUS_INVALID_ARGUMENT,
                          "simulate: result_json is NULL or has no write function");
        }
        const std::variant<sim_core::Request, sim_core::Refusal> checked =
            sim_core::check_request(request_json, model);
        if (const auto* refusal = std::get_if<sim_core::Refusal>(&checked)) {
            return refuse(error_json, *refusal);
        }
        const sim_core::Request& request = std::get<sim_core::Request>(checked);
        const PythonProviderObject* object = the_object.load();
        if (object == nullptr) {
            return refuse(error_json, PRAENORA_STATUS_INVALID_STATE,
                          "the provider sim-core is not started");
        }

        // 6 to 10 in Python: what the library offers, the poll of cancellation, the check of an
        // SBML document with libsbml, the rule for engines that cannot share a process and the
        // simulation.
        const std::string_view text =
            model.size == 0 ? std::string_view() : std::string_view(model.data, model.size);
        const std::string arguments = documents::simulate_arguments(request, text);
        if (const auto refusal = documents::arguments_refusal(arguments.size())) {
            return refuse(error_json, *refusal);
        }
        TextSink result;
        TextSink error;
        praenora_host_api copy{};
        const praenora_status status = object->call(host_for_python(host, copy), "simulate",
                                                    arguments, result.get(), error.get());
        if (status != PRAENORA_STATUS_OK) {
            const std::string document = documents::python_error(status, error.text());
            static_cast<void>(
                error_json->write(error_json->context, document.data(), document.size()));
            return status;
        }

        // The result, canonical and within its limit, then 11: result_json.
        std::variant<std::string, sim_core::Refusal> written =
            documents::result_document(result.text());
        if (const auto* refusal = std::get_if<sim_core::Refusal>(&written)) {
            return refuse(error_json, *refusal);
        }
        const std::string& document = std::get<std::string>(written);
        const praenora_status accepted =
            result_json->write(result_json->context, document.data(), document.size());
        if (accepted != PRAENORA_STATUS_OK) {
            refuse(error_json, accepted, "the sink refused the result");
        }
        return accepted;
    } catch (const std::bad_alloc&) {
        return refuse(error_json, PRAENORA_STATUS_RESOURCE_EXHAUSTED, "out of memory");
    } catch (const std::exception& failure) {
        return refuse(error_json, PRAENORA_STATUS_INTERNAL, failure.what());
    } catch (...) {
        return refuse(error_json, PRAENORA_STATUS_INTERNAL, "an unknown exception");
    }
}

const praenora_sim_core_v0 sim_core_table = {
    {PRAENORA_SIM_CORE_SERVICE_MAJOR, PRAENORA_SIM_CORE_SERVICE_MINOR,
     static_cast<std::uint32_t>(sizeof(praenora_sim_core_v0)), 0u},
    nullptr,
    &describe,
    &simulate,
};

// ---------------------------------------------------------------------------------------------
// The provider.

const char kDescription[] =
    "{\"name\":\"" PRAENORA_PROVIDER_NAME "\",\"version\":\"" PRAENORA_PROVIDER_VERSION
    "\",\"services\":" PRAENORA_PROVIDER_SERVICES ",\"engine\":" PRAENORA_PROVIDER_ENGINE "}";

praenora_status PRAENORA_CALL provider_describe(praenora_sink* out_json) noexcept {
    if (!usable(out_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    return out_json->write(out_json->context, kDescription, std::strlen(kDescription));
}

// Starts the core and creates the object, which imports the library, then calls the object's
// describe and keeps the table's describe document. The status; on failure error_json holds the
// error document of the loader, the core, the object's creation or its describe.
praenora_status start_once(const praenora_provider_host* host, praenora_sink* error_json) {
    praenora_status status = PRAENORA_STATUS_INTERNAL;
    const PythonProviderObject& object =
        PythonProviderObject::start(host, kCallable, error_json, &status);
    if (status != PRAENORA_STATUS_OK) {
        return status;
    }
    TextSink described;
    TextSink error;
    status = object.call(nullptr, "describe", "null", described.get(), error.get());
    if (status != PRAENORA_STATUS_OK) {
        if (usable(error_json)) {
            const std::string document = documents::python_error(status, error.text());
            static_cast<void>(
                error_json->write(error_json->context, document.data(), document.size()));
        }
        return status;
    }
    // Kept for the rest of the process, as the object is: a provider is never unloaded.
    static std::string description;
    description = documents::describe_document(PRAENORA_PROVIDER_ENGINE, described.text(),
                                               PRAENORA_SIM_CORE_SERVICE_MINOR);
    the_object.store(&object);
    the_description.store(&description);
    log_to(host, PRAENORA_LOG_INFO, "sim-core started: " + description);
    return PRAENORA_STATUS_OK;
}

praenora_status PRAENORA_CALL start(const praenora_provider_host* host,
                                    praenora_sink* error_json) noexcept {
    static std::mutex mutex;
    try {
        const std::lock_guard<std::mutex> lock(mutex);
        if (the_description.load() != nullptr) {
            return PRAENORA_STATUS_OK;
        }
        return start_once(host, error_json);
    } catch (const std::bad_alloc&) {
        praenora::detail::python::write_error(error_json, PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                                              "sim-core ran out of memory at its start");
        return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
    } catch (const std::exception& failure) {
        praenora::detail::python::write_error(error_json, PRAENORA_STATUS_INTERNAL,
                                              std::string("sim-core could not start: ") +
                                                  failure.what());
        return PRAENORA_STATUS_INTERNAL;
    } catch (...) {
        praenora::detail::python::write_error(error_json, PRAENORA_STATUS_INTERNAL,
                                              "sim-core could not start");
        return PRAENORA_STATUS_INTERNAL;
    }
}

const void* PRAENORA_CALL get_service(const char* name, std::size_t name_size,
                                      std::uint32_t major) noexcept {
    const std::size_t length = std::strlen(PRAENORA_SIM_CORE_SERVICE);
    if (major == PRAENORA_SIM_CORE_SERVICE_MAJOR && name != nullptr && name_size == length &&
        std::memcmp(name, PRAENORA_SIM_CORE_SERVICE, length) == 0) {
        return &sim_core_table;
    }
    return nullptr;
}

const praenora_provider_api_v0 provider_table = {
    {PRAENORA_PROVIDER_ABI_MAJOR, PRAENORA_PROVIDER_ABI_MINOR,
     static_cast<std::uint32_t>(sizeof(praenora_provider_api_v0)), 0u},
    &provider_describe,
    &start,
    &get_service,
};

} // namespace

const praenora_provider_api_v0* PRAENORA_CALL praenora_provider_get_api(void) {
    return &provider_table;
}
