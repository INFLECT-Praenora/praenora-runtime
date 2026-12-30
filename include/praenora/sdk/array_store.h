/* The array store service praenora.array-store@0: reading arrays from Zarr v3 stores into native
 * memory, and publishing arrays in new stores, through the engine of a service provider
 * (docs/specs/array-store-service.md, which is normative).
 *
 * A module declares the service in its manifest (REQUIRES_SERVICES praenora.array-store@0.0 in
 * praenora_add_module()) and gets this table from its host API:
 *     get_service(context, PRAENORA_ARRAY_STORE_SERVICE, 20, PRAENORA_ARRAY_STORE_SERVICE_MAJOR).
 * It accepts the table when header.abi_major is PRAENORA_ARRAY_STORE_SERVICE_MAJOR,
 * header.reserved is 0 and header.struct_size is at least PRAENORA_ARRAY_STORE_V0_BASE_SIZE; a
 * later minor version only appends functions, which a module uses only when struct_size covers
 * them.
 *
 * A store is a directory that holds a Zarr v3 group: named arrays with dimension names and
 * attributes. A module opens one session for its instance with its create document, which tells the
 * service the step's directories, and then
 *   - reads: open_store() opens a store that another step published, by the store reference
 *     {"href", "directory_sha256"} it received in a message; open_path() opens one that the
 *     module's parameters name. read() puts an array, or a region of one, in a new buffer and
 *     fills a view of it (array.h). The buffer is the module's to change, until release().
 *   - writes: create_store() starts a store in the step's work directory, create_array() adds an
 *     array to it, write() fills a region of the array from the module's memory, in any strides,
 *     and commit() publishes the store and writes the reference that the module sends on. No
 *     reference names a store before its commit(), and nothing changes it afterwards.
 *
 * Conventions are those of abi.h: only fixed-width integers, size_t, pointers, length-delimited
 * UTF-8 (praenora_bytes) and sinks cross the table; no exception or longjmp leaves a function.
 *   - Sinks are module-owned: the provider writes to them during the call only. Every sink is
 *     required (INVALID_ARGUMENT when it or its write function is NULL; nothing is written when
 *     error_json is the one missing). A refused write ends the call with the status write()
 *     returned, after an error document to error_json when the refusing sink is another one.
 *   - Documents (praenora_bytes) are strict JSON objects, borrowed for the call: an unknown member
 *     is refused. Empty bytes count as {}.
 *   - The memory of a view passed to write() is borrowed for the call: when write() returns, on
 *     success, failure or cancellation, the provider reads it no more.
 *   - Sessions, readers, writers and buffers belong to the module, which closes each exactly once
 *     with the table's function: the first three before its destroy() returns, a buffer at any
 *     time, also later. Closing NULL does nothing. Any order works: a reader, a writer or a buffer
 *     keeps what it needs. An out handle is NULL after a failed call.
 *   - A writer is open, spoiled or committed. A create_array(), write() or commit() that began its
 *     work and returned anything but OK spoils it; a commit() that returned OK leaves it committed.
 *     Every later call on either but close_writer() returns INVALID_STATE and changes nothing.
 *     close_writer() removes a store that was not committed.
 *   - Threading: describe(), open_session(), release() and every function on a session may be
 *     called from any thread, concurrently; so may read() on one reader. The calls on one writer
 *     wait for each other. A handle must not be closed while another call uses it; this is not
 *     detected.
 *   - host: the calling instance's host API, valid for the call (NULL means: no logging and no
 *     cancellation). The provider checks host->struct_size before each callback, polls
 *     cancel_requested() while it works, returning CANCELLED, and never keeps host.
 *   - Statuses are the general codes of status.h, or the status a refusing sink returned. A failed
 *     call writes an error document of the pmp-error shape {"code", "message", "details"} to
 *     error_json. Its details hold "service" ("praenora.array-store") and, where they apply,
 *     "pointer" (in the document of the call), "limit", "size" and "maximum" (a limit below that
 *     was exceeded), "store" and "array", "reason" (which kind of failure it is), "member" (of the
 *     view), "expected_sha256" and "actual_sha256", and "engine_error" (a failure the engine
 *     raised). It names no directory of the run.
 *
 * C99 and C++. Besides abi.h, array.h and status.h, this header depends only on <stddef.h> and
 * <stdint.h>. */
#ifndef PRAENORA_SDK_ARRAY_STORE_H
#define PRAENORA_SDK_ARRAY_STORE_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "array.h"
#include "status.h"

/* The service's name (20 bytes) and version. A module asks for the major; the table's header
 * reports the minor the provider implements. */
#define PRAENORA_ARRAY_STORE_SERVICE "praenora.array-store"
#define PRAENORA_ARRAY_STORE_SERVICE_MAJOR 0u
#define PRAENORA_ARRAY_STORE_SERVICE_MINOR 0u

/* Size limits. What exceeds one is refused with RESOURCE_EXHAUSTED, details.limit naming it, before
 * the engine sees it. */
/* Each JSON document passed to the service, in bytes ("document"). */
#define PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE ((size_t)16 * 1024 * 1024)
/* The metadata of one store, its zarr.json files together, in bytes ("metadata"). */
#define PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE ((size_t)16 * 1024 * 1024)
/* One chunk, decoded, in bytes: of an array that is read, and of one that is created, where the
 * limit holds for a shard as well ("chunk"). */
#define PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE ((uint64_t)512 * 1024 * 1024)
#define PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE ((uint64_t)128 * 1024 * 1024)
/* The chunks that one read() or write() touches, and the chunks in one shard ("chunks"). */
#define PRAENORA_ARRAY_STORE_MAX_CHUNKS ((uint64_t)1 << 20)

/* What open_session() uses for the options it is not given: the threads that a session's calls
 * share, and the largest buffer of one read(), in bytes ("buffer"). */
#define PRAENORA_ARRAY_STORE_DEFAULT_CONCURRENCY 8u
#define PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE ((uint64_t)8 * 1024 * 1024 * 1024)

#ifdef __cplusplus
extern "C" {
#endif

/* The provider's objects. */
typedef struct praenora_array_store_session praenora_array_store_session;
typedef struct praenora_array_store_reader praenora_array_store_reader;
typedef struct praenora_array_store_writer praenora_array_store_writer;
typedef struct praenora_array_store_buffer praenora_array_store_buffer;

/* The v0 table. Every function is required. */
typedef struct praenora_array_store_v0 {
    praenora_api_header header; /* abi_major: the service major (0); abi_minor; struct_size */
    void* context;              /* the provider's; pass it to describe and open_session */
    /* clang-format off */
    /* {"service", "version" {major, minor}, "engine" {...}, "dtypes": [...], "codecs": [...],
       "compressions": [...], "sharding": true|false}. Thread-safe, free of side effects, the same
       bytes every time. */
    praenora_status (PRAENORA_CALL *describe)(void* context, praenora_sink* out_json);
    /* Opens the session of one module instance. create_json: the create document that the module
       received, as it is; the provider reads its "directories". options_json: {"concurrency",
       "max_buffer_bytes"}, both optional. */
    praenora_status (PRAENORA_CALL *open_session)(void* context, const praenora_host_api* host,
        praenora_bytes create_json, praenora_bytes options_json,
        praenora_array_store_session** out_session, praenora_sink* error_json);
    /* Opens a published store. reference_json: a store reference {"href", "directory_sha256"},
       whose href is relative to the run's work root and whose digest, which is optional, is
       checked against the files (DATA_INVALID when they differ). info_json: {"attributes": {...},
       "arrays": {name: {"dtype", "shape", "dimensions", "chunks", "shards", "attributes"}}}; an
       array that the service cannot read has the one member "unreadable" instead. */
    praenora_status (PRAENORA_CALL *open_store)(praenora_array_store_session* session,
        const praenora_host_api* host, praenora_bytes reference_json,
        praenora_array_store_reader** out_reader, praenora_sink* info_json,
        praenora_sink* error_json);
    /* Opens a store that the module's parameters name. path_json: {"path", "directory_sha256"}, the
       path absolute or relative to the create document's "base", the digest optional. For the
       module's own parameters only, never for a path from a message. */
    praenora_status (PRAENORA_CALL *open_path)(praenora_array_store_session* session,
        const praenora_host_api* host, praenora_bytes path_json,
        praenora_array_store_reader** out_reader, praenora_sink* info_json,
        praenora_sink* error_json);
    /* Reads an array, or a region of one, into a new buffer. request_json: {"array", "origin",
       "shape"}, the region optional. The caller sets out_view->struct_size; the provider fills the
       rest: the elements are C-contiguous, at an address that is a multiple of 64. The memory, and
       the shape and strides of the view, live until release(). */
    praenora_status (PRAENORA_CALL *read)(praenora_array_store_reader* reader,
        const praenora_host_api* host, praenora_bytes request_json,
        praenora_array_store_buffer** out_buffer, praenora_array_view* out_view,
        praenora_sink* error_json);
    /* Frees a buffer, from any thread, also after its reader and its session were closed. */
    void (PRAENORA_CALL *release)(praenora_array_store_buffer* buffer);
    void (PRAENORA_CALL *close_reader)(praenora_array_store_reader* reader);
    /* Starts a store in the step's work directory. store_json: {"name", "attributes", "digest"},
       only the name required. */
    praenora_status (PRAENORA_CALL *create_store)(praenora_array_store_session* session,
        const praenora_host_api* host, praenora_bytes store_json,
        praenora_array_store_writer** out_writer, praenora_sink* error_json);
    /* Adds an array. array_json: {"name", "dtype", "shape", "dimensions", "attributes", "chunks",
       "shards", "compression", "fill_value"}, only the first three required. */
    praenora_status (PRAENORA_CALL *create_array)(praenora_array_store_writer* writer,
        const praenora_host_api* host, praenora_bytes array_json, praenora_sink* error_json);
    /* Writes the view's elements to the region of its shape that starts at "origin". request_json:
       {"array", "origin"}, the origin optional. The view's data type is the array's. */
    praenora_status (PRAENORA_CALL *write)(praenora_array_store_writer* writer,
        const praenora_host_api* host, praenora_bytes request_json,
        const praenora_array_view* view, praenora_sink* error_json);
    /* Publishes the store: writes its reference {"href", "directory_sha256"} to reference_json
       (without the digest when the store was created with "digest": false), then gives the store
       its name. Nothing is published unless it returns OK. */
    praenora_status (PRAENORA_CALL *commit)(praenora_array_store_writer* writer,
        const praenora_host_api* host, praenora_sink* reference_json, praenora_sink* error_json);
    /* Removes what an uncommitted writer wrote. */
    void (PRAENORA_CALL *close_writer)(praenora_array_store_writer* writer);
    void (PRAENORA_CALL *close_session)(praenora_array_store_session* session);
    /* clang-format on */
} praenora_array_store_v0;

/* Size of the v0.0 table, up to the end of close_session: a table of major 0 is at least this
 * large. Frozen at the v0.0 layout, as PRAENORA_HOST_API_V0_BASE_SIZE is. */
#define PRAENORA_ARRAY_STORE_V0_BASE_SIZE                                                          \
    (offsetof(praenora_array_store_v0, close_session) +                                            \
     sizeof(((praenora_array_store_v0*)0)->close_session))

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PRAENORA_SDK_ARRAY_STORE_H */
