// The functions of praenora.sdk._native for praenora.array-store@0 (native_services.hpp), and the
// types of the two kinds of objects that they give out: a session, reader or writer, and the
// buffer of a read. Python code can use these on several threads, drop them in any order and close
// one while another thread still uses it, which the C interface leaves to its caller; so what is
// closed here is closed when the last call that uses it ended.
#include "native_services.hpp"

#include <praenora/sdk/array.h>
#include <praenora/sdk/array_store.h>

#include <array>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

namespace praenora::detail::python {

namespace {

using Table = praenora_array_store_v0;

std::vector<const char*> null_functions(const void* memory) {
    const auto& table = *static_cast<const Table*>(memory);
    std::vector<const char*> names;
    add_if_null(names, "describe", table.describe);
    add_if_null(names, "open_session", table.open_session);
    add_if_null(names, "open_store", table.open_store);
    add_if_null(names, "open_path", table.open_path);
    add_if_null(names, "read", table.read);
    add_if_null(names, "release", table.release);
    add_if_null(names, "close_reader", table.close_reader);
    add_if_null(names, "create_store", table.create_store);
    add_if_null(names, "create_array", table.create_array);
    add_if_null(names, "write", table.write);
    add_if_null(names, "commit", table.commit);
    add_if_null(names, "close_writer", table.close_writer);
    add_if_null(names, "close_session", table.close_session);
    return names;
}

// ---------------------------------------------------------------------------------------------
// Sessions, readers and writers.

enum class Kind { session, reader, writer };

const char* name_of(Kind kind) {
    return kind == Kind::session ? "session" : kind == Kind::reader ? "reader" : "writer";
}

struct HandleObject {
    PyObject_HEAD
    Kind kind;
    const Table* table;
    std::shared_ptr<void> handle; // empty once it was closed
};

// Both are created once, with the native module, and kept.
PyTypeObject* g_handle_type = nullptr;
PyTypeObject* g_buffer_type = nullptr;

HandleObject* handle_object(PyObject* object) { return reinterpret_cast<HandleObject*>(object); }

// Sets the TypeError that `object` is not what `function` needs.
void set_type_error(const char* function, const char* needed, PyObject* object) {
    if (Py_TYPE(object) == g_handle_type) {
        PyErr_Format(PyExc_TypeError, "%s() needs a %s of %s, not a %s", function, needed,
                     kArrayStore.name, name_of(handle_object(object)->kind));
    } else {
        PyErr_Format(PyExc_TypeError, "%s() needs a %s of %s, not %s", function, needed,
                     kArrayStore.name, Py_TYPE(object)->tp_name);
    }
}

// Closing a writer removes its files, so the interpreter's lock is released.
void close(HandleObject* self) {
    std::shared_ptr<void> handle = std::move(self->handle);
    self->handle.reset();
    const WithoutGil unlocked;
    handle.reset();
}

void handle_dealloc(PyObject* object) {
    HandleObject* const self = handle_object(object);
    close(self);
    self->handle.~shared_ptr();
    PyTypeObject* const type = Py_TYPE(object);
    type->tp_free(object);
    Py_DECREF(type);
}

// A Python object that owns `handle`, which `close_function` closes: a new reference, or null with
// a Python exception set and the handle closed.
template <class Handle>
PyObject* new_handle(Kind kind, const Table* table, Handle* handle,
                     void(PRAENORA_CALL* close_function)(Handle*)) {
    std::shared_ptr<void> owner;
    try {
        owner.reset(handle, [close_function](Handle* closed) { close_function(closed); });
    } catch (const std::bad_alloc&) {
        return PyErr_NoMemory(); // reset() closed the handle
    }
    PyObject* const object = g_handle_type->tp_alloc(g_handle_type, 0);
    if (object == nullptr) {
        return nullptr;
    }
    HandleObject* const self = handle_object(object);
    self->kind = kind;
    self->table = table;
    new (&self->handle) std::shared_ptr<void>(std::move(owner));
    return object;
}

// A call of a function of the table on the handle that a Python object holds, for the native
// function `function`. The handle stays open until the call ended.
class Call {
public:
    Call(PyObject* object, Kind kind, const char* function) {
        if (Py_TYPE(object) != g_handle_type || handle_object(object)->kind != kind) {
            set_type_error(function, name_of(kind), object);
            return;
        }
        kind_ = kind;
        table_ = handle_object(object)->table;
        handle_ = handle_object(object)->handle;
    }

    // False with a Python exception set when the object was not of the kind.
    explicit operator bool() const noexcept { return table_ != nullptr; }
    const Table* table() const noexcept { return table_; }

    // Calls `function(table, handle, host, error)` with the interpreter's lock released. For a
    // handle that was closed, it is not called.
    template <class Handle, class Function> int run(Function&& function) {
        const praenora_host_api* const host = current_host();
        if (!handle_) {
            praenora_sink* const error = error_.sink();
            for (const std::string_view text :
                 {std::string_view(R"({"code":3,"details":{"service":"praenora.array-store"},)"
                                   R"("message":"praenora.array-store: the )"),
                  std::string_view(name_of(kind_)), std::string_view(R"( is closed"})")}) {
                error->write(error->context, text.data(), text.size());
            }
            return PRAENORA_STATUS_INVALID_STATE;
        }
        const WithoutGil unlocked;
        const praenora_status status =
            function(*table_, static_cast<Handle*>(handle_.get()), host, error_.sink());
        handle_.reset(); // closes it when the object was closed meanwhile
        return static_cast<int>(status);
    }

    PyObject* error_bytes() const { return error_.bytes_object(); }

private:
    Kind kind_ = Kind::session;
    const Table* table_ = nullptr;
    std::shared_ptr<void> handle_;
    StringSink error_;
};

// ---------------------------------------------------------------------------------------------
// Buffers.

struct BufferObject {
    PyObject_HEAD
    const Table* table;
    praenora_array_store_buffer* buffer;
    void* data;
    const char* format;
    Py_ssize_t item_size;
    Py_ssize_t size; // in bytes
    int rank;
    std::array<Py_ssize_t, PRAENORA_ARRAY_MAX_RANK> shape;
    std::array<Py_ssize_t, PRAENORA_ARRAY_MAX_RANK> strides;
};

BufferObject* buffer_object(PyObject* object) { return reinterpret_cast<BufferObject*>(object); }

// How the buffer protocol writes a data type, or null for none. numpy tells the C types of one
// size apart, and its int64 is long where that has 64 bits.
const char* format_of(std::uint32_t dtype) {
    constexpr bool kLong = sizeof(long) == 8;
    switch (dtype) {
    case PRAENORA_DTYPE_BOOL:
        return "?";
    case PRAENORA_DTYPE_INT8:
        return "b";
    case PRAENORA_DTYPE_INT16:
        return "h";
    case PRAENORA_DTYPE_INT32:
        return kLong ? "i" : "l";
    case PRAENORA_DTYPE_INT64:
        return kLong ? "l" : "q";
    case PRAENORA_DTYPE_UINT8:
        return "B";
    case PRAENORA_DTYPE_UINT16:
        return "H";
    case PRAENORA_DTYPE_UINT32:
        return kLong ? "I" : "L";
    case PRAENORA_DTYPE_UINT64:
        return kLong ? "L" : "Q";
    case PRAENORA_DTYPE_FLOAT16:
        return "e";
    case PRAENORA_DTYPE_FLOAT32:
        return "f";
    case PRAENORA_DTYPE_FLOAT64:
        return "d";
    case PRAENORA_DTYPE_COMPLEX64:
        return "Zf";
    case PRAENORA_DTYPE_COMPLEX128:
        return "Zd";
    default:
        return nullptr;
    }
}

// The data type of this name, or 0, which has no size.
std::uint32_t dtype_named(std::string_view name) {
    std::uint32_t dtype = 1;
    for (const char* known = nullptr; (known = praenora_dtype_name(dtype)) != nullptr; ++dtype) {
        if (name == known) {
            return dtype;
        }
    }
    return 0;
}

void release(const Table* table, praenora_array_store_buffer* buffer) {
    const WithoutGil unlocked;
    table->release(buffer);
}

void buffer_dealloc(PyObject* object) {
    release(buffer_object(object)->table, buffer_object(object)->buffer);
    PyTypeObject* const type = Py_TYPE(object);
    type->tp_free(object);
    Py_DECREF(type);
}

int buffer_get(PyObject* object, Py_buffer* view, int flags) {
    const auto asks = [flags](int what) { return (flags & what) == what; };
    BufferObject* const self = buffer_object(object);
    *view = Py_buffer{};
    view->buf = self->data;
    view->len = self->size;
    view->itemsize = self->item_size;
    view->ndim = self->rank;
    view->format = asks(PyBUF_FORMAT) ? const_cast<char*>(self->format) : nullptr;
    // The protocol gives a scalar neither.
    view->shape = self->rank != 0 && asks(PyBUF_ND) ? self->shape.data() : nullptr;
    view->strides = self->rank != 0 && asks(PyBUF_STRIDES) ? self->strides.data() : nullptr;
    if (asks(PyBUF_F_CONTIGUOUS) && PyBuffer_IsContiguous(view, 'F') == 0) {
        PyErr_SetString(PyExc_BufferError, "the array is C-contiguous, not Fortran-contiguous");
        return -1;
    }
    view->obj = Py_NewRef(object);
    return 0;
}

// A Python object that owns `buffer`, whose elements `view` describes: a new reference, or null
// with a Python exception set and the buffer released.
PyObject* new_buffer(const Table* table, praenora_array_store_buffer* buffer,
                     const praenora_array_view& view) {
    const char* const format = format_of(view.dtype);
    if (format == nullptr || view.rank > PRAENORA_ARRAY_MAX_RANK) {
        release(table, buffer);
        PyErr_Format(PyExc_SystemError, "%s.read returned a view that is not valid",
                     kArrayStore.name);
        return nullptr;
    }
    PyObject* const object = g_buffer_type->tp_alloc(g_buffer_type, 0);
    if (object == nullptr) {
        release(table, buffer);
        return nullptr;
    }
    BufferObject* const self = buffer_object(object);
    self->table = table;
    self->buffer = buffer;
    self->format = format;
    self->item_size = static_cast<Py_ssize_t>(praenora_dtype_size(view.dtype));
    self->size = self->item_size;
    self->rank = static_cast<int>(view.rank);
    for (std::uint32_t axis = 0; axis < view.rank; ++axis) {
        self->shape[axis] = static_cast<Py_ssize_t>(view.shape[axis]);
        self->strides[axis] = static_cast<Py_ssize_t>(view.strides[axis]);
        self->size *= self->shape[axis];
    }
    self->data = view.data; // may be null without elements
    return object;
}

// ---------------------------------------------------------------------------------------------
// The functions. What each returns is in its entry of kMethods.

PyObject* native_open_session(PyObject*, PyObject* args) {
    PyObject* capsule = nullptr;
    Buffer create;
    Buffer options;
    if (!PyArg_ParseTuple(args, "Oy*y*:array_store_open_session", &capsule, &create.view,
                          &options.view)) {
        return nullptr;
    }
    const auto* const table = table_of<Table>(capsule, kArrayStore, "array_store_open_session");
    if (table == nullptr) {
        return nullptr;
    }
    const praenora_host_api* const host = current_host();
    praenora_array_store_session* session = nullptr;
    StringSink error;
    praenora_status status = PRAENORA_STATUS_OK;
    {
        const WithoutGil unlocked;
        status = table->open_session(table->context, host, create.bytes(), options.bytes(),
                                     &session, error.sink());
    }
    PyObject* const object = status == PRAENORA_STATUS_OK
                                 ? new_handle(Kind::session, table, session, table->close_session)
                                 : Py_NewRef(Py_None);
    return Py_BuildValue("(iNN)", static_cast<int>(status), object, error.bytes_object());
}

using Open = decltype(Table::open_store);

PyObject* open_reader(PyObject* args, const char* format, const char* function,
                      Open Table::*open) {
    PyObject* object = nullptr;
    Buffer document;
    if (!PyArg_ParseTuple(args, format, &object, &document.view)) {
        return nullptr;
    }
    Call call(object, Kind::session, function);
    if (!call) {
        return nullptr;
    }
    praenora_array_store_reader* reader = nullptr;
    StringSink info;
    const int status = call.run<praenora_array_store_session>(
        [&](const Table& table, praenora_array_store_session* session,
            const praenora_host_api* host, praenora_sink* error) {
            return (table.*open)(session, host, document.bytes(), &reader, info.sink(), error);
        });
    PyObject* const opened =
        status == PRAENORA_STATUS_OK
            ? new_handle(Kind::reader, call.table(), reader, call.table()->close_reader)
            : Py_NewRef(Py_None);
    return Py_BuildValue("(iNNN)", status, opened, info.bytes_object(), call.error_bytes());
}

PyObject* native_open_store(PyObject*, PyObject* args) {
    return open_reader(args, "Oy*:array_store_open_store", "array_store_open_store",
                       &Table::open_store);
}

PyObject* native_open_path(PyObject*, PyObject* args) {
    return open_reader(args, "Oy*:array_store_open_path", "array_store_open_path",
                       &Table::open_path);
}

PyObject* native_read(PyObject*, PyObject* args) {
    PyObject* object = nullptr;
    Buffer request;
    if (!PyArg_ParseTuple(args, "Oy*:array_store_read", &object, &request.view)) {
        return nullptr;
    }
    Call call(object, Kind::reader, "array_store_read");
    if (!call) {
        return nullptr;
    }
    praenora_array_store_buffer* buffer = nullptr;
    praenora_array_view view{};
    view.struct_size = static_cast<std::uint32_t>(sizeof view);
    const int status = call.run<praenora_array_store_reader>(
        [&](const Table& table, praenora_array_store_reader* reader, const praenora_host_api* host,
            praenora_sink* error) {
            return table.read(reader, host, request.bytes(), &buffer, &view, error);
        });
    PyObject* const elements = status == PRAENORA_STATUS_OK
                                   ? new_buffer(call.table(), buffer, view)
                                   : Py_NewRef(Py_None);
    return Py_BuildValue("(iNN)", status, elements, call.error_bytes());
}

PyObject* native_create_store(PyObject*, PyObject* args) {
    PyObject* object = nullptr;
    Buffer store;
    if (!PyArg_ParseTuple(args, "Oy*:array_store_create_store", &object, &store.view)) {
        return nullptr;
    }
    Call call(object, Kind::session, "array_store_create_store");
    if (!call) {
        return nullptr;
    }
    praenora_array_store_writer* writer = nullptr;
    const int status = call.run<praenora_array_store_session>(
        [&](const Table& table, praenora_array_store_session* session,
            const praenora_host_api* host, praenora_sink* error) {
            return table.create_store(session, host, store.bytes(), &writer, error);
        });
    PyObject* const created =
        status == PRAENORA_STATUS_OK
            ? new_handle(Kind::writer, call.table(), writer, call.table()->close_writer)
            : Py_NewRef(Py_None);
    return Py_BuildValue("(iNN)", status, created, call.error_bytes());
}

PyObject* native_create_array(PyObject*, PyObject* args) {
    PyObject* object = nullptr;
    Buffer array;
    if (!PyArg_ParseTuple(args, "Oy*:array_store_create_array", &object, &array.view)) {
        return nullptr;
    }
    Call call(object, Kind::writer, "array_store_create_array");
    if (!call) {
        return nullptr;
    }
    const int status = call.run<praenora_array_store_writer>(
        [&](const Table& table, praenora_array_store_writer* writer, const praenora_host_api* host,
            praenora_sink* error) {
            return table.create_array(writer, host, array.bytes(), error);
        });
    return Py_BuildValue("(iN)", status, call.error_bytes());
}

PyObject* native_write(PyObject*, PyObject* args) {
    PyObject* object = nullptr;
    Buffer request;
    const char* dtype_name = nullptr;
    PyObject* values_object = nullptr;
    if (!PyArg_ParseTuple(args, "Oy*sO:array_store_write", &object, &request.view, &dtype_name,
                          &values_object)) {
        return nullptr;
    }
    Call call(object, Kind::writer, "array_store_write");
    if (!call) {
        return nullptr;
    }
    Buffer values;
    if (PyObject_GetBuffer(values_object, &values.view, PyBUF_STRIDES | PyBUF_FORMAT) != 0) {
        return nullptr;
    }
    const std::uint32_t dtype = dtype_named(dtype_name);
    if (values.view.itemsize != static_cast<Py_ssize_t>(praenora_dtype_size(dtype))) {
        PyErr_Format(PyExc_ValueError,
                     "array_store_write() got elements of %zd bytes for the data type %s",
                     values.view.itemsize, dtype_name);
        return nullptr;
    }
    std::array<std::uint64_t, PyBUF_MAX_NDIM> shape{};
    std::array<std::int64_t, PyBUF_MAX_NDIM> strides{};
    for (int axis = 0; axis < values.view.ndim; ++axis) {
        shape[static_cast<std::size_t>(axis)] =
            static_cast<std::uint64_t>(values.view.shape[axis]);
        strides[static_cast<std::size_t>(axis)] = values.view.strides[axis];
    }
    const praenora_array_view view{static_cast<std::uint32_t>(sizeof(praenora_array_view)),
                                   dtype,
                                   static_cast<std::uint32_t>(values.view.ndim),
                                   0u,
                                   values.view.buf,
                                   shape.data(),
                                   strides.data()};
    const int status = call.run<praenora_array_store_writer>(
        [&](const Table& table, praenora_array_store_writer* writer, const praenora_host_api* host,
            praenora_sink* error) {
            return table.write(writer, host, request.bytes(), &view, error);
        });
    return Py_BuildValue("(iN)", status, call.error_bytes());
}

PyObject* native_commit(PyObject*, PyObject* object) {
    Call call(object, Kind::writer, "array_store_commit");
    if (!call) {
        return nullptr;
    }
    StringSink reference;
    const int status = call.run<praenora_array_store_writer>(
        [&](const Table& table, praenora_array_store_writer* writer, const praenora_host_api* host,
            praenora_sink* error) {
            return table.commit(writer, host, reference.sink(), error);
        });
    return Py_BuildValue("(iNN)", status, reference.bytes_object(), call.error_bytes());
}

PyObject* native_close(PyObject*, PyObject* object) {
    if (Py_TYPE(object) != g_handle_type) {
        set_type_error("array_store_close", "session, reader or writer", object);
        return nullptr;
    }
    close(handle_object(object));
    Py_RETURN_NONE;
}

PyMethodDef kMethods[] = {
    {"array_store_open_session", native_open_session, METH_VARARGS,
     "array_store_open_session(table, create, options) -> (status, session, error_bytes). In this "
     "and the other functions, an object that was not opened is None."},
    {"array_store_open_store", native_open_store, METH_VARARGS,
     "array_store_open_store(session, reference) -> (status, reader, info_bytes, error_bytes)."},
    {"array_store_open_path", native_open_path, METH_VARARGS,
     "array_store_open_path(session, path) -> (status, reader, info_bytes, error_bytes)."},
    {"array_store_read", native_read, METH_VARARGS,
     "array_store_read(reader, request) -> (status, buffer, error_bytes): an object with the "
     "buffer protocol, whose memory lasts as long as it or a view of it."},
    {"array_store_create_store", native_create_store, METH_VARARGS,
     "array_store_create_store(session, store) -> (status, writer, error_bytes)."},
    {"array_store_create_array", native_create_array, METH_VARARGS,
     "array_store_create_array(writer, array) -> (status, error_bytes)."},
    {"array_store_write", native_write, METH_VARARGS,
     "array_store_write(writer, request, dtype, values) -> (status, error_bytes): dtype is the "
     "name of the data type, values an object with the buffer protocol."},
    {"array_store_commit", native_commit, METH_O,
     "array_store_commit(writer) -> (status, reference_bytes, error_bytes)."},
    {"array_store_close", native_close, METH_O,
     "array_store_close(handle): closes a session, a reader or a writer once no call uses it; "
     "nothing when it is closed."},
    {nullptr, nullptr, 0, nullptr}};

template <class Function> void* slot(Function* function) {
    return reinterpret_cast<void*>(function);
}

PyTypeObject* new_type(const char* name, std::size_t size, PyType_Slot* slots) {
    PyType_Spec spec{name, static_cast<int>(size), 0,
                     Py_TPFLAGS_DEFAULT | Py_TPFLAGS_DISALLOW_INSTANTIATION, slots};
    return reinterpret_cast<PyTypeObject*>(PyType_FromSpec(&spec));
}

} // namespace

const Service kArrayStore{PRAENORA_ARRAY_STORE_SERVICE, PRAENORA_ARRAY_STORE_SERVICE_MAJOR,
                          PRAENORA_ARRAY_STORE_V0_BASE_SIZE, &null_functions};

bool add_array_store(PyObject* module) {
    PyType_Slot handle_slots[] = {{Py_tp_dealloc, slot(handle_dealloc)}, {0, nullptr}};
    PyType_Slot buffer_slots[] = {{Py_tp_dealloc, slot(buffer_dealloc)},
                                  {Py_bf_getbuffer, slot(buffer_get)},
                                  {0, nullptr}};
    g_handle_type = new_type("praenora.sdk._native.ArrayStoreHandle", sizeof(HandleObject),
                             handle_slots);
    g_buffer_type = new_type("praenora.sdk._native.ArrayStoreBuffer", sizeof(BufferObject),
                             buffer_slots);
    return g_handle_type != nullptr && g_buffer_type != nullptr &&
           PyModule_AddFunctions(module, kMethods) == 0;
}

} // namespace praenora::detail::python
