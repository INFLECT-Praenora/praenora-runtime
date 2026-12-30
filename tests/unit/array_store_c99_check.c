/* Compiled as C99, with the project's warnings, into praenora_unit_tests. It includes the array
 * view header (praenora/sdk/array.h) and the array store service header
 * (praenora/sdk/array_store.h), fills a service table in plain C whose one store lives in memory,
 * calls through every function, and reports the layout the C compiler sees so that ArrayStoreAbi
 * tests can compare it with the C++ view. */
#include <praenora/sdk/array.h>
#include <praenora/sdk/array_store.h>

#include <stddef.h>
#include <string.h>

int praenora_array_store_c99_check(void);
void praenora_array_store_c99_layout(size_t* out);

/* Compile-time checks: a false condition gives a negative array size and stops the build. */
#define C99_REQUIRE(name, condition) typedef char c99_require_##name[(condition) ? 1 : -1]

C99_REQUIRE(service_major_is_zero, PRAENORA_ARRAY_STORE_SERVICE_MAJOR == 0u);
C99_REQUIRE(service_minor_is_zero, PRAENORA_ARRAY_STORE_SERVICE_MINOR == 0u);
C99_REQUIRE(table_header_first, offsetof(praenora_array_store_v0, header) == 0);
C99_REQUIRE(table_base_size, PRAENORA_ARRAY_STORE_V0_BASE_SIZE == sizeof(praenora_array_store_v0));
C99_REQUIRE(view_v0_size, PRAENORA_ARRAY_VIEW_V0_SIZE == sizeof(praenora_array_view));
C99_REQUIRE(view_struct_size_first, offsetof(praenora_array_view, struct_size) == 0);

/* The provider's side: one array "x" of three doubles. The handles are never dereferenced by the
 * caller, so any object will do; the counts say which are open. */
static double stored[3];
static const uint64_t stored_shape[1] = {3};
static const int64_t stored_strides[1] = {(int64_t)sizeof(double)};
static int session_object = 0;
static int reader_object = 0;
static int writer_object = 0;
static int buffer_object = 0;
static int open_handles = 0;

static praenora_status write_text(praenora_sink* sink, const char* text) {
    if (sink == NULL || sink->write == NULL) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    return sink->write(sink->context, text, strlen(text));
}

static praenora_status PRAENORA_CALL c_describe(void* context, praenora_sink* out_json) {
    (void)context;
    return write_text(out_json, "{\"service\":\"" PRAENORA_ARRAY_STORE_SERVICE "\"}");
}

static praenora_status PRAENORA_CALL c_open_session(void* context, const praenora_host_api* host,
                                                    praenora_bytes create_json,
                                                    praenora_bytes options_json,
                                                    praenora_array_store_session** out_session,
                                                    praenora_sink* error_json) {
    (void)context;
    (void)host;
    (void)create_json;
    (void)options_json;
    (void)error_json;
    *out_session = (praenora_array_store_session*)&session_object;
    open_handles += 1;
    return PRAENORA_STATUS_OK;
}

static praenora_status PRAENORA_CALL c_open_store(praenora_array_store_session* session,
                                                  const praenora_host_api* host,
                                                  praenora_bytes reference_json,
                                                  praenora_array_store_reader** out_reader,
                                                  praenora_sink* info_json,
                                                  praenora_sink* error_json) {
    (void)session;
    (void)host;
    (void)reference_json;
    (void)error_json;
    *out_reader = (praenora_array_store_reader*)&reader_object;
    open_handles += 1;
    return write_text(info_json, "{\"arrays\":{},\"attributes\":{}}");
}

static praenora_status PRAENORA_CALL c_open_path(praenora_array_store_session* session,
                                                 const praenora_host_api* host,
                                                 praenora_bytes path_json,
                                                 praenora_array_store_reader** out_reader,
                                                 praenora_sink* info_json,
                                                 praenora_sink* error_json) {
    (void)session;
    (void)host;
    (void)path_json;
    (void)info_json;
    (void)error_json;
    *out_reader = NULL;
    return PRAENORA_STATUS_NOT_FOUND;
}

static praenora_status PRAENORA_CALL c_read(praenora_array_store_reader* reader,
                                            const praenora_host_api* host,
                                            praenora_bytes request_json,
                                            praenora_array_store_buffer** out_buffer,
                                            praenora_array_view* out_view,
                                            praenora_sink* error_json) {
    (void)reader;
    (void)host;
    (void)request_json;
    (void)error_json;
    *out_buffer = NULL;
    if (out_view->struct_size < PRAENORA_ARRAY_VIEW_V0_SIZE) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    out_view->struct_size = (uint32_t)PRAENORA_ARRAY_VIEW_V0_SIZE;
    out_view->dtype = PRAENORA_DTYPE_FLOAT64;
    out_view->rank = 1u;
    out_view->reserved = 0u;
    out_view->data = stored;
    out_view->shape = stored_shape;
    out_view->strides = stored_strides;
    *out_buffer = (praenora_array_store_buffer*)&buffer_object;
    open_handles += 1;
    return PRAENORA_STATUS_OK;
}

static void PRAENORA_CALL c_release(praenora_array_store_buffer* buffer) {
    open_handles -= buffer != NULL ? 1 : 0;
}

static void PRAENORA_CALL c_close_reader(praenora_array_store_reader* reader) {
    open_handles -= reader != NULL ? 1 : 0;
}

static praenora_status PRAENORA_CALL c_create_store(praenora_array_store_session* session,
                                                    const praenora_host_api* host,
                                                    praenora_bytes store_json,
                                                    praenora_array_store_writer** out_writer,
                                                    praenora_sink* error_json) {
    (void)session;
    (void)host;
    (void)store_json;
    (void)error_json;
    *out_writer = (praenora_array_store_writer*)&writer_object;
    open_handles += 1;
    return PRAENORA_STATUS_OK;
}

static praenora_status PRAENORA_CALL c_create_array(praenora_array_store_writer* writer,
                                                    const praenora_host_api* host,
                                                    praenora_bytes array_json,
                                                    praenora_sink* error_json) {
    (void)writer;
    (void)host;
    (void)array_json;
    (void)error_json;
    return PRAENORA_STATUS_OK;
}

static praenora_status PRAENORA_CALL c_write(praenora_array_store_writer* writer,
                                             const praenora_host_api* host,
                                             praenora_bytes request_json,
                                             const praenora_array_view* view,
                                             praenora_sink* error_json) {
    uint64_t i;
    (void)writer;
    (void)host;
    (void)request_json;
    (void)error_json;
    if (view->rank != 1u || view->dtype != PRAENORA_DTYPE_FLOAT64 || view->shape[0] != 3u) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    for (i = 0; i < view->shape[0]; ++i) {
        const int64_t stride =
            view->strides != NULL ? view->strides[0] : (int64_t)praenora_dtype_size(view->dtype);
        memcpy(&stored[i], (const char*)view->data + (int64_t)i * stride, sizeof stored[i]);
    }
    return PRAENORA_STATUS_OK;
}

static praenora_status PRAENORA_CALL c_commit(praenora_array_store_writer* writer,
                                              const praenora_host_api* host,
                                              praenora_sink* reference_json,
                                              praenora_sink* error_json) {
    (void)writer;
    (void)host;
    (void)error_json;
    return write_text(reference_json, "{\"href\":\"step/x.zarr\"}");
}

static void PRAENORA_CALL c_close_writer(praenora_array_store_writer* writer) {
    open_handles -= writer != NULL ? 1 : 0;
}

static void PRAENORA_CALL c_close_session(praenora_array_store_session* session) {
    open_handles -= session != NULL ? 1 : 0;
}

static const praenora_array_store_v0 c_table = {
    .header = {.abi_major = PRAENORA_ARRAY_STORE_SERVICE_MAJOR,
               .abi_minor = PRAENORA_ARRAY_STORE_SERVICE_MINOR,
               .struct_size = (uint32_t)sizeof(praenora_array_store_v0),
               .reserved = 0u},
    .context = NULL,
    .describe = c_describe,
    .open_session = c_open_session,
    .open_store = c_open_store,
    .open_path = c_open_path,
    .read = c_read,
    .release = c_release,
    .close_reader = c_close_reader,
    .create_store = c_create_store,
    .create_array = c_create_array,
    .write = c_write,
    .commit = c_commit,
    .close_writer = c_close_writer,
    .close_session = c_close_session,
};

/* A sink that appends into a fixed buffer. */
typedef struct capture {
    char data[128];
    size_t size;
} capture;

static praenora_status PRAENORA_CALL capture_write(void* context, const char* data, size_t size) {
    capture* sink = (capture*)context;
    if (size > sizeof sink->data - sink->size) {
        return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
    }
    memcpy(sink->data + sink->size, data, size);
    sink->size += size;
    return PRAENORA_STATUS_OK;
}

int praenora_array_store_c99_check(void) {
    const praenora_array_store_v0* table = &c_table;
    const void* as_service = table; /* what get_service returns */
    const praenora_api_header* header = (const praenora_api_header*)as_service;
    capture out = {{0}, 0};
    praenora_sink out_sink;
    praenora_sink error_sink;
    praenora_array_store_session* session = NULL;
    praenora_array_store_reader* reader = NULL;
    praenora_array_store_writer* writer = NULL;
    praenora_array_store_buffer* buffer = NULL;
    praenora_array_view view;
    praenora_bytes none;
    /* Every second element, from the last one back: 5, 3, 1. */
    double source[6] = {0.0, 1.0, 2.0, 3.0, 4.0, 5.0};
    const uint64_t shape[1] = {3};
    const int64_t strides[1] = {-2 * (int64_t)sizeof(double)};
    const double* values;

    open_handles = 0;
    if (strcmp(PRAENORA_ARRAY_STORE_SERVICE, "praenora.array-store") != 0 ||
        strlen(PRAENORA_ARRAY_STORE_SERVICE) != 20) {
        return 1;
    }
    if (header->abi_major != PRAENORA_ARRAY_STORE_SERVICE_MAJOR || header->reserved != 0u ||
        header->struct_size < PRAENORA_ARRAY_STORE_V0_BASE_SIZE) {
        return 2;
    }
    out_sink.context = &out;
    out_sink.write = capture_write;
    error_sink = out_sink;
    if (table->describe(table->context, &out_sink) != PRAENORA_STATUS_OK ||
        out.size != strlen("{\"service\":\"praenora.array-store\"}")) {
        return 3;
    }
    none.data = NULL;
    none.size = 0;
    if (table->open_session(table->context, NULL, none, none, &session, &error_sink) !=
            PRAENORA_STATUS_OK ||
        session == NULL) {
        return 4;
    }

    memset(&view, 0, sizeof view);
    view.struct_size = (uint32_t)sizeof view;
    view.dtype = PRAENORA_DTYPE_FLOAT64;
    view.rank = 1u;
    view.data = &source[5];
    view.shape = shape;
    view.strides = strides;
    out.size = 0;
    if (table->create_store(session, NULL, none, &writer, &error_sink) != PRAENORA_STATUS_OK ||
        table->create_array(writer, NULL, none, &error_sink) != PRAENORA_STATUS_OK ||
        table->write(writer, NULL, none, &view, &error_sink) != PRAENORA_STATUS_OK ||
        table->commit(writer, NULL, &out_sink, &error_sink) != PRAENORA_STATUS_OK ||
        out.size == 0) {
        return 5;
    }

    out.size = 0;
    if (table->open_path(session, NULL, none, &reader, &out_sink, &error_sink) !=
            PRAENORA_STATUS_NOT_FOUND ||
        reader != NULL ||
        table->open_store(session, NULL, none, &reader, &out_sink, &error_sink) !=
            PRAENORA_STATUS_OK ||
        reader == NULL || out.size == 0) {
        return 6;
    }
    memset(&view, 0, sizeof view);
    view.struct_size = (uint32_t)PRAENORA_ARRAY_VIEW_V0_SIZE - 1u;
    if (table->read(reader, NULL, none, &buffer, &view, &error_sink) !=
            PRAENORA_STATUS_INVALID_ARGUMENT ||
        buffer != NULL) {
        return 7;
    }
    view.struct_size = (uint32_t)sizeof view;
    if (table->read(reader, NULL, none, &buffer, &view, &error_sink) != PRAENORA_STATUS_OK ||
        buffer == NULL || view.rank != 1u || view.shape[0] != 3u ||
        view.strides[0] != (int64_t)praenora_dtype_size(view.dtype) ||
        strcmp(praenora_dtype_name(view.dtype), "float64") != 0) {
        return 8;
    }
    values = (const double*)view.data;
    if (values[0] != 5.0 || values[1] != 3.0 || values[2] != 1.0) {
        return 9;
    }

    if (open_handles != 4) {
        return 10;
    }
    table->close_session(session);
    table->close_writer(writer);
    table->close_reader(reader);
    table->release(buffer);
    table->close_session(NULL);
    table->close_writer(NULL);
    table->close_reader(NULL);
    table->release(NULL);
    return open_handles == 0 ? 0 : 11;
}

void praenora_array_store_c99_layout(size_t* out) {
    out[0] = sizeof(praenora_array_view);
    out[1] = offsetof(praenora_array_view, dtype);
    out[2] = offsetof(praenora_array_view, rank);
    out[3] = offsetof(praenora_array_view, reserved);
    out[4] = offsetof(praenora_array_view, data);
    out[5] = offsetof(praenora_array_view, shape);
    out[6] = offsetof(praenora_array_view, strides);
    out[7] = PRAENORA_ARRAY_VIEW_V0_SIZE;
    out[8] = sizeof(praenora_array_store_v0);
    out[9] = offsetof(praenora_array_store_v0, context);
    out[10] = offsetof(praenora_array_store_v0, describe);
    out[11] = offsetof(praenora_array_store_v0, read);
    out[12] = offsetof(praenora_array_store_v0, write);
    out[13] = offsetof(praenora_array_store_v0, close_session);
    out[14] = PRAENORA_ARRAY_STORE_V0_BASE_SIZE;
}
