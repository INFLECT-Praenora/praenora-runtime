// What the functions of praenora.sdk._native that call runtime services share: the services and
// the checks of their tables, the capsules that hold a table, and the sinks and buffers of a call.
// native_module.cpp has the functions of praenora.sim-core@0 and praenora.model-conversion@0,
// native_array_store.cpp those of praenora.array-store@0.
//
// A function takes the capsule that get_service() returned, or an object that it gave out itself,
// and bytes; it calls the table with the interpreter's lock released and returns the status and the
// bytes that the sinks collected. The Python layer (praenora.sdk._services) checks its own
// arguments and raises every error of a service.
#ifndef PRAENORA_PROVIDERS_PYTHON_CORE_NATIVE_SERVICES_HPP
#define PRAENORA_PROVIDERS_PYTHON_CORE_NATIVE_SERVICES_HPP

#include "python_include.hpp"

#include <praenora/sdk/abi.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace praenora::detail::python {

// A service that the native module reads; a capsule's context points to its service's.
struct Service {
    const char* name;
    std::uint32_t major;
    std::size_t base_size;
    // The names of the functions that are NULL in a table that has the base size.
    std::vector<const char*> (*null_functions)(const void* table);
};

extern const Service kArrayStore; // native_array_store.cpp

// Adds `name` to `names` when `function` is NULL.
template <class Function>
void add_if_null(std::vector<const char*>& names, const char* name, Function* function) {
    if (function == nullptr) {
        names.push_back(name);
    }
}

// The host of the call that runs on the calling thread, or NULL.
const praenora_host_api* current_host() noexcept;

// The table of `service` that `capsule` holds, or null with TypeError set when it holds none (a
// table of another service, or another object).
const void* table_in(PyObject* capsule, const Service& service, const char* function);

template <class Table>
const Table* table_of(PyObject* capsule, const Service& service, const char* function) {
    return static_cast<const Table*>(table_in(capsule, service, function));
}

// Releases the interpreter's lock for a scope.
class WithoutGil {
public:
    WithoutGil() noexcept : saved_(PyEval_SaveThread()) {}
    ~WithoutGil() { PyEval_RestoreThread(saved_); }
    WithoutGil(const WithoutGil&) = delete;
    WithoutGil& operator=(const WithoutGil&) = delete;

private:
    PyThreadState* saved_;
};

// A sink that collects what it is given. A write that cannot be kept (out of memory) is refused
// with RESOURCE_EXHAUSTED.
class StringSink {
public:
    StringSink() noexcept : sink_{this, &StringSink::write} {}
    StringSink(const StringSink&) = delete;
    StringSink& operator=(const StringSink&) = delete;

    praenora_sink* sink() noexcept { return &sink_; }
    // What it collected, as a Python bytes object: a new reference, or null with a Python exception
    // set.
    PyObject* bytes_object() const {
        return PyBytes_FromStringAndSize(bytes_.data(), static_cast<Py_ssize_t>(bytes_.size()));
    }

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

// A buffer that PyArg_ParseTuple's "y*" or PyObject_GetBuffer() filled, released when it goes out
// of scope (the interpreter's lock held, as it is at the end of the native functions). Its bytes
// stay valid while the lock is released: the arguments hold their objects.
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

// Adds the types and the functions of praenora.array-store@0 to the native module: false with a
// Python exception set when it cannot.
bool add_array_store(PyObject* module);

} // namespace praenora::detail::python

#endif // PRAENORA_PROVIDERS_PYTHON_CORE_NATIVE_SERVICES_HPP
