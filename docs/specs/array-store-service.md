# Array store service `praenora.array-store@0`

- **Version:** service `praenora.array-store` 0.0 (`PRAENORA_ARRAY_STORE_SERVICE_MAJOR` 0,
  `PRAENORA_ARRAY_STORE_SERVICE_MINOR` 0), declared in
  [`array_store.h`](../../include/praenora/sdk/array_store.h), with the array view of
  [`array.h`](../../include/praenora/sdk/array.h), of the module SDK 0.2.0
- **Status:** Normative. Proposed ([ADR-0054](../adr/ADR-0054-array-store-service.md)). The
  optional provider `tensorstore` offers the service ([below](#the-tensorstore-provider)), and the
  fixture provider `test-array-store` offers it to the tests
  ([below](#the-test-provider-test-array-store)).
- **Requirement keywords:** MUST, MUST NOT, SHOULD, SHOULD NOT and MAY are used as described in
  [RFC 2119](https://www.rfc-editor.org/rfc/rfc2119).

The array store service lets a module read arrays from a store in the format Zarr v3 ([the Zarr
specifications](https://github.com/zarr-developers/zarr-specs)) into native memory, and publish
arrays in a new store that later steps read, through an engine that the runtime owns. Large arrays
then travel between steps as files below the run's work root, and the messages carry only a
reference to them ([Store references](#store-references)). It is a runtime service offered by
service providers ([runtime-services.md](runtime-services.md)): a module declares that it requires
it, the runtime finds and loads a provider that offers it, and the module calls the provider's
engine through the C table this document specifies. The module links no engine and may be built with
any compiler.

No type of an engine or of an array library crosses the table. Arrays cross it as a pointer, a data
type, a shape and strides ([The array view](#the-array-view)), which is what a `numpy.ndarray` and a
strided Eigen map are made of, so either uses the memory as it is, without a copy.

## Getting the service

A module declares the service in its manifest
([module-developer-guide.md](../module-developer-guide.md#requiring-services)):

```cmake
praenora_add_module(anomaly NAME anomaly VERSION 0.1.0
    CAPABILITIES example.anomaly@0.1.0 SOURCES src/module.cpp
    REQUIRES_SERVICES praenora.array-store@0.0)
```

and gets the table from its host API, usually once, in `create`:

```c
const praenora_array_store_v0* stores =
    (const praenora_array_store_v0*)host->get_service(
        host->context, PRAENORA_ARRAY_STORE_SERVICE, 20,
        PRAENORA_ARRAY_STORE_SERVICE_MAJOR);
```

A C++ module can use the classes of `praenora/sdk/array_store.hpp` instead, which are this table
with owners for its handles and exceptions for its failures, and `praenora/sdk/eigen.hpp` for Eigen.
A Python module gets the service from `Host.get_service("praenora.array-store", 0)`, as the classes
of `praenora.sdk` that give numpy arrays and xarray datasets
([python-service.md](python-service.md#the-array-store-classes)). They add no rule to this
document's.

The service's name, `praenora.array-store`, is 20 bytes long. A module MUST use the table only when
it is not NULL, `header.abi_major` is 0, `header.reserved` is 0 and `header.struct_size` is at least
`PRAENORA_ARRAY_STORE_V0_BASE_SIZE`. `header.abi_minor` is the minor the provider implements: a
later minor only appends functions to the table (and members to the documents, see
[Evolution](#evolution)), and a module uses an appended function only when `struct_size` covers it.
The table lives until the process ends.

In a run, the table a module receives, in the runtime's process or in a module host, is that
process's forwarding table of the provider's ([runtime-services.md](runtime-services.md#timing)):
the same header, every function calling the provider's with the same arguments and returning its
result, timed for the run's status and timing profile. It too lives until the process ends. Its
sessions, readers and writers are the runtime's, each holding the provider's, and live until the
module closes them with the same table; the buffers are the provider's, and the table's `release`
is the provider's own, which is not timed. A table whose header is not the one the runtime was built
with, and the tables of the contract checks, are the provider's own.

## Stores

A **store** is a directory that holds a Zarr v3 group: a `zarr.json` with the group's attributes,
and one directory for each array, with a `zarr.json` and the array's chunks. Tools that read Zarr v3
open it; xarray (`xarray.open_zarr(path, consolidated=False)`) needs besides that every axis of
every array has a name, and that axes with one name have one length
([`dimensions`](#create_store-create_array-and-write)). The service handles the arrays that are
direct members of the group. A group inside the group is not listed; it is a store of its own,
opened by its own path.

A store is **write-once**. A writer fills a staging directory beside the store's final place, and
`commit` renames it into place when everything is written. Before that no store reference can name
it, since the staging directory's name starts with `.`; after that the service has no function that
changes it. A module MUST NOT change the files of a published store by other means either.

### Store references

A **store reference** names a published store. It is the document that `commit` writes, that a
message carries, and that `open_store` takes:

```json
{"directory_sha256":"9f2c...64 digits...","href":"analysis/anomaly-0.zarr"}
```

- `href` is a path relative to the run's work root (`directories.work_root` of the
  [create document](protocol.md#create-document)), in the first of the two forms that the `href` of
  a model has ([protocol.md](protocol.md#documents-and-schemas)), without a segment that starts with
  `.`. The store of the step `analysis` named `anomaly-0.zarr` is `analysis/anomaly-0.zarr`.
- `directory_sha256`, which is optional, is the
  [directory digest](python-service.md#the-directory-digest) of the store: one SHA-256 value, 64
  lowercase hexadecimal digits, that covers the names and the bytes of its files
  ([The digest](#the-digest)). That digest leaves out directories named `__pycache__`, which cannot
  hold an array of the store ([Names](#names)).

It is not the reference of a model (`href` with `sha256`): that `sha256` is the digest of the bytes
an `href` yields, and a directory yields none. A module puts a store reference in a message type of
its own catalog, or in an `x-` property of a message type that the runtime ships
([protocol.md](protocol.md#store-references)). The runtime never opens a store that a message names,
nor checks its digest: the module that receives the reference does, with this service.

### Names

The name of a store or of an array that a module creates is one path segment that every platform
accepts: 1 to 128 bytes, each an ASCII letter or digit, `_`, `-` or `.`, not starting or ending with
`.`, not a device name of Windows (`CON`, `PRN`, `AUX`, `NUL`, `COM1` to `COM9`, `LPT1` to `LPT9`,
in any case of letters, alone or before a first `.`), and not ending with `.__lock` in any case of
letters, as the temporary files of TensorStore do. The name of an array besides does not start with
`__`, which Zarr reserves, is not `zarr.json` in any case of letters, and does not differ from
another array's name of the store only in the case of letters. A name that breaks a rule is
`INVALID_ARGUMENT` at `/name`, on every platform and with every provider alike. Whether two *stores*
of a step may have names that differ only in case is up to the file system: where it does not tell
them apart, the second is refused as one that exists.

A store that other software wrote may have arrays with other names. `open_path` and `open_store`
list every array whose name is valid UTF-8 and does not start with `.` or `__`.

### What a store may hold

A provider reads the arrays that use the features below, and MUST refuse the others
([Metadata of other software](#metadata-of-other-software)), before its engine sees them:

| Feature | Accepted |
|---|---|
| Data types | `bool`, `int8`, `int16`, `int32`, `int64`, `uint8`, `uint16`, `uint32`, `uint64`, `float16`, `float32`, `float64`, `complex64`, `complex128` |
| Chunk grid | `regular` |
| Chunk keys | `default` and `v2`, with either separator |
| Codecs | A subset of `blosc` (without its compressor `snappy`), `bytes`, `crc32c`, `gzip`, `sharding_indexed`, `transpose` and `zstd`, which `describe` lists in `codecs`; at most 16 in one list; no compressor (`blosc`, `gzip`, `zstd`) after `blosc`, nor after a `crc32c` that follows a compressor; `sharding_indexed` only as the one codec of an array of at most 31 axes (the index of a shard has one more), with none of its kind inside it, and with only `bytes` and `crc32c` for its index |
| Storage transformers | None |
| Axes | At most 32, each with an extent of at most 2^60 |

The rule on compressors keeps a few damaged bytes from filling the memory. `gzip` and `zstd` give
their output piece by piece, and a reader stops when a chunk has all its bytes. `blosc` decodes all
of its input at once and `crc32c` finds its checksum at the end, so what a compressor after them
makes of a chunk has to be kept as a whole, however large it says it is.

A chunk that a store does not hold reads as the array's fill value, as Zarr defines it. Two axes of
an array may have the same name, as those of a covariance matrix do; a provider whose engine wants
them to differ does not tell it the names.

## The array view

```c
#define PRAENORA_ARRAY_MAX_RANK 32u

typedef struct praenora_array_view {
    uint32_t struct_size;
    uint32_t dtype;
    uint32_t rank;
    uint32_t reserved;
    void* data;
    const uint64_t* shape;
    const int64_t* strides;
} praenora_array_view;
```

A view describes an array in memory and never owns it.

- `struct_size` is the size of the struct as the caller compiled it. The caller sets it, also in a
  view that a function fills: the function writes only the members that size covers, and sets
  `struct_size` to the size of those it filled. It MUST be at least `PRAENORA_ARRAY_VIEW_V0_SIZE`. A
  later minor of the service MAY append members, for which 0 means what a view without them means. A
  provider that is passed a view larger than the one it knows MUST refuse it (`struct_size`) unless
  every byte after the members it knows is 0, so that it never ignores what a module says. No view
  is larger than 4096 bytes.
- `dtype` is one of the fourteen `PRAENORA_DTYPE_*` values, 1 to 14, one for each data type of the
  table above. `praenora_dtype_name()` gives its name in the documents and
  `praenora_dtype_size()` the size of an element. Elements are in the machine's byte order; a `bool`
  is one byte, 0 or 1 (what is stored for another value is not defined); a complex number is its
  real and its imaginary part; a `float16` is an IEEE 754 binary16 number.
- `rank` is the number of axes, 0 to 32. An array of rank 0 has one element.
- `reserved` is 0.
- `data` points at the element whose indices are all 0, which with a negative stride is not the
  lowest address. It MAY be NULL only when an extent is 0.
- `shape` holds `rank` extents, `strides` as many strides in bytes. The element `[i, j, ...]` is at
  `data + i * strides[0] + j * strides[1] + ...`. `shape` MAY be NULL when `rank` is 0.

A view that a module passes to the service is checked before anything else uses it
(`INVALID_ARGUMENT`, `details.reason` `"view"`, `details.member` the member that is wrong):
`struct_size`; `reserved`; `dtype`; `rank`; `shape`: every extent, and the number of elements times
their size, at most `INT64_MAX`; `strides`: NULL, which means C-contiguous (the last axis varies
fastest, without gaps), or strides that may be negative, zero or larger than the element, as long as
no byte of an element is further than 2^63 - 1 bytes from `data`, in either direction; `data`; and
the alignment of `data` and of every stride of an axis longer than 1: a multiple of the element's
size, for a complex number of its part's. An extent of 0 counts as 1 in the size, and neither the
strides nor the `data` of an array without elements are checked. The members are checked in the
order `struct_size`, `reserved`, `dtype`, `rank`, `shape`, `strides`, `data`. A NULL view is refused
in the same way, without `details.member`. The service cannot check that the memory is there.

The view that `read` fills is C-contiguous, with its strides given; for an array of rank 0 its
`shape` and `strides` may be NULL.

## The table

The header is authoritative; this is its declaration, without comments:

```c
#define PRAENORA_ARRAY_STORE_SERVICE "praenora.array-store"
#define PRAENORA_ARRAY_STORE_SERVICE_MAJOR 0u
#define PRAENORA_ARRAY_STORE_SERVICE_MINOR 0u
#define PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE ((size_t)16 * 1024 * 1024)
#define PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE ((size_t)16 * 1024 * 1024)
#define PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE ((uint64_t)512 * 1024 * 1024)
#define PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE ((uint64_t)128 * 1024 * 1024)
#define PRAENORA_ARRAY_STORE_MAX_CHUNKS ((uint64_t)1 << 20)
#define PRAENORA_ARRAY_STORE_DEFAULT_CONCURRENCY 8u
#define PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE ((uint64_t)8 * 1024 * 1024 * 1024)

typedef struct praenora_array_store_v0 {
    praenora_api_header header;
    void* context;
    praenora_status (PRAENORA_CALL *describe)(void* context, praenora_sink* out_json);
    praenora_status (PRAENORA_CALL *open_session)(void* context, const praenora_host_api* host,
        praenora_bytes create_json, praenora_bytes options_json,
        praenora_array_store_session** out_session, praenora_sink* error_json);
    praenora_status (PRAENORA_CALL *open_store)(praenora_array_store_session* session,
        const praenora_host_api* host, praenora_bytes reference_json,
        praenora_array_store_reader** out_reader, praenora_sink* info_json,
        praenora_sink* error_json);
    praenora_status (PRAENORA_CALL *open_path)(praenora_array_store_session* session,
        const praenora_host_api* host, praenora_bytes path_json,
        praenora_array_store_reader** out_reader, praenora_sink* info_json,
        praenora_sink* error_json);
    praenora_status (PRAENORA_CALL *read)(praenora_array_store_reader* reader,
        const praenora_host_api* host, praenora_bytes request_json,
        praenora_array_store_buffer** out_buffer, praenora_array_view* out_view,
        praenora_sink* error_json);
    void (PRAENORA_CALL *release)(praenora_array_store_buffer* buffer);
    void (PRAENORA_CALL *close_reader)(praenora_array_store_reader* reader);
    praenora_status (PRAENORA_CALL *create_store)(praenora_array_store_session* session,
        const praenora_host_api* host, praenora_bytes store_json,
        praenora_array_store_writer** out_writer, praenora_sink* error_json);
    praenora_status (PRAENORA_CALL *create_array)(praenora_array_store_writer* writer,
        const praenora_host_api* host, praenora_bytes array_json, praenora_sink* error_json);
    praenora_status (PRAENORA_CALL *write)(praenora_array_store_writer* writer,
        const praenora_host_api* host, praenora_bytes request_json,
        const praenora_array_view* view, praenora_sink* error_json);
    praenora_status (PRAENORA_CALL *commit)(praenora_array_store_writer* writer,
        const praenora_host_api* host, praenora_sink* reference_json, praenora_sink* error_json);
    void (PRAENORA_CALL *close_writer)(praenora_array_store_writer* writer);
    void (PRAENORA_CALL *close_session)(praenora_array_store_session* session);
} praenora_array_store_v0;
```

The header also defines `PRAENORA_ARRAY_STORE_V0_BASE_SIZE`, the size of the v0.0 table up to the
end of `close_session`, frozen at that layout as `PRAENORA_HOST_API_V0_BASE_SIZE` is. Both headers
are C99, depend only on each other, `abi.h`, `status.h`, `<stddef.h>` and `<stdint.h>`, and are
installed with the SDK. Every function of the table is required; `context` is the provider's, passed
to `describe` and `open_session`.

## Conventions

The conventions of the module ABI apply ([module-abi.md](module-abi.md#conventions)): only
fixed-width integers, `size_t`, pointers, length-delimited UTF-8 and sinks cross the table, and no
exception or `longjmp` leaves a function of the provider.

- **Borrowed inputs.** `praenora_bytes` are borrowed for the call; the provider copies what it
  keeps. Their data MAY be NULL only when their size is 0; otherwise the call returns
  `INVALID_ARGUMENT`.
- **Borrowed array memory.** The memory of the view passed to `write`, its `shape` and its `strides`
  are borrowed for the call. Once `write` has returned, whatever it returned, the provider and its
  engine MUST NOT read them, and MUST NOT have work of the call left to do. So a module may free or
  change the memory right after the call, also after an error or a cancellation.
- **Documents** that a module passes are strict JSON objects of at most
  `PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE` bytes, nested at most 128 deep, the object itself being
  the first level, without a member given twice; empty bytes count as `{}`. An unknown member is
  refused, so a module never gets a silent default; only of the create document, which the runtime
  wrote, does the provider read one member, `directories`, and of that `base`, `work` and
  `work_root`, and ignore the others. No member takes `null` where its description does not say so
  (a member is left out instead). An integer of a document is a JSON integer: `1.0` is refused. A
  document that breaks one of these rules is `INVALID_ARGUMENT`, a larger one `RESOURCE_EXHAUSTED`.
  The files of a store have rules of their own ([Metadata of other
  software](#metadata-of-other-software)). The documents that the provider writes are canonical
  JSON: compact, object keys sorted ([reproducibility.md](reproducibility.md#canonical-json)).
- **Sinks** belong to the module. The provider writes to them only while the call runs. Every sink
  argument is required: a NULL sink, or one whose `write` is NULL, makes the call return
  `INVALID_ARGUMENT` (and when that sink is `error_json`, nothing is written). When a sink refuses a
  write, the call stops and returns the status `write` returned, after writing an error document to
  `error_json` when the refusing sink is another one. An error document that `error_json` refuses
  leaves the call's status as it is.
- **Statuses** are `PRAENORA_STATUS_OK` and the general codes 1 to 12 of
  [`status.h`](../../include/praenora/sdk/status.h), except that a call ended by a refusing sink
  returns the status that sink's `write` returned, whatever its value.
- **Error documents.** A call that returns a status other than OK writes one document of the
  `pmp-error` shape to `error_json`: `{"code": <the status>, "message": <text>, "details": {...}}`.
  `details` holds `"service": "praenora.array-store"` and, where they apply:
  - `pointer`: the JSON pointer of the wrong member in the call's document (`""` for the whole
    document, `"/options"` for the whole options of `open_session`; in the create document of
    `open_session`, for example, `"/directories/work"`; for its options, `"/options/concurrency"`);
  - `limit`, `size` and `maximum`: the limit that was exceeded ([Size limits](#size-limits)), the
    size that exceeds it (left out when it is too large to be exact) and the limit's value;
  - `store` and `array`: the store, as it was named to the service (its `href`, the `path` of
    `open_path` or its `name`), and the array the failure is about;
  - `reason`: what kind of failure it is, as the sections below and [Errors](#errors) say;
  - `member`: with `reason` `"view"`, the member of the view that is wrong;
  - `expected_sha256` and `actual_sha256`: with `reason` `"digest"`;
  - `engine_error`: the text of a failure that the engine raised.

  No document names a directory of the run by its absolute path: in a text of the engine or of the
  operating system, the provider replaces the store's directory by the store's name, and a directory
  above it by the name followed by `/..`, `/../..` and so on.
- **Text** that the provider writes in a document is valid UTF-8: a sequence that is not is replaced
  by U+FFFD.

### Order of checks

A call makes its checks in this order, so that the same input always gets the same error from every
provider:

1. the context or the handle, the sinks and the out pointers (`INVALID_ARGUMENT`);
2. for a call that takes `host`, whether it is cancelled already (`CANCELLED`);
3. for a call on a writer, its turn ([Threading](#threading)), then the writer's state
   (`INVALID_STATE`, [The writer's states](#the-writers-states));
4. its documents, in the order of the parameters. Of each: its bytes and their number; whether they
   are such an object (`details.pointer` `""`, or `"/options"` for the options of `open_session`);
   the first unknown member, by the UTF-8 bytes of its name; then its members in the order of the
   call's table, whether each is there, its type and its value. An object that is a member is
   checked in the same way when its turn comes;
5. what else the call's section names, in the order in which it names it.

## Sessions, readers, writers and buffers

- **A session belongs to one module instance.** It holds the step's directories and the engine's
  resources: its threads' limits and its memory. There is no session, store or setting that two
  instances share, no registry of open stores and no cache; two instances exchange data only through
  published stores. A provider MUST NOT use a default context of its engine that lives for the
  process.
- The provider allocates and frees sessions, readers, writers and buffers. The module closes each
  exactly once, with the table's function; `close_session(NULL)`, `close_reader(NULL)`,
  `close_writer(NULL)` and `release(NULL)` do nothing. An out handle is NULL after a call that
  failed.
- **Any order works.** A reader and a writer keep what they need of their session, a buffer what it
  needs of its reader. A module closes its sessions, readers and writers before its `destroy`
  returns. It MAY release a buffer at any time, on any thread, also after that: a `numpy.ndarray`
  that outlives its module's instance stays valid.
- `close_writer` of a writer that was not committed removes its staging directory. When the process
  ends without it (a module host is killed, for example), or when a file cannot be removed, the
  directory stays in the step's work directory. No store reference can name it, and a run that
  overwrites its output directory removes it with `work/`; the provider does not remove what it did
  not make, since another writer may still use it.

## Threading

- `describe`, `open_session` and the functions on one session MAY be called from any thread at any
  time, concurrently; so MAY `read` on one reader, and `release`.
- The calls on one writer take turns: one waits for the call before it, and its wait ends with
  `CANCELLED` when cancellation is requested.
- A handle MUST NOT be closed while another call uses it. This is not detected.
- The engine's threads belong to the provider. The calls of one session together use at most
  `concurrency` threads for decoding and encoding, as many for files, and as many for digests; the
  caller's thread waits. No callback of the host is called from them.

## Host, logging and cancellation

- `host` is the calling instance's host API ([module-abi.md](module-abi.md#host-api)), valid for the
  call; it MAY be NULL, which means no logging and no cancellation. The provider checks that
  `host->struct_size` covers a callback before it uses it, never keeps `host` after the call, and
  calls it on the caller's thread only.
- A call logs through `host->log`, at debug level, the store it opened, created or published and the
  bytes it read or wrote.
- Every call that takes `host` polls `cancel_requested()` before it works on files, and while it
  does: at least every 100 ms while it reads, computes a digest or waits for another call, and
  between pieces of at most 128 MiB in at most 256 files while it writes. Only the parsing of a
  document or of a store's metadata, at most 16 MiB of either, is not interrupted. When the poll
  reports nonzero, the call stops and returns `CANCELLED`. A cancelled `read` returns at once and
  leaves no buffer; a cancelled `write` returns when the piece in progress is done, because it holds
  the module's memory.
- A step that moves much data SHOULD have a timeout that fits it
  ([time-cancellation-timeouts.md](time-cancellation-timeouts.md)).

## describe

`describe(context, out_json)` writes the service's identity:

```json
{"codecs":["bytes"],"compressions":["none"],"dtypes":["bool","complex128","..."],"engine":{"name":"example-engine","version":"1.0.0"},"service":"praenora.array-store","sharding":false,"version":{"major":0,"minor":0}}
```

- `service` is `"praenora.array-store"`; `version` is `{"major": 0, "minor": <header.abi_minor>}`.
- `engine` is the `engine` object of the provider's manifest, which the run fingerprint records
  ([runtime-services.md](runtime-services.md#fingerprint)).
- `dtypes` lists the data types that the provider reads and writes: the fourteen of
  [What a store may hold](#what-a-store-may-hold).
- `codecs` lists the Zarr codecs of the arrays it reads, a subset of those of that section that
  holds `bytes`.
- `compressions` lists the values of `compression.name` that `create_array` takes, a subset of
  `gzip`, `none` and `zstd` that holds `none`; `sharding` says whether it takes `shards`.
- A list holds no name twice and is sorted by name, comparing UTF-8 bytes.
- It is thread-safe and free of side effects, and writes the same bytes every time.

## open_session

`open_session(context, host, create_json, options_json, out_session, error_json)` opens the session
of a module instance, usually once, in `create`.

- `create_json` is the create document that the module received, passed on as it is. The provider
  reads `directories` from it: `base`, `work` and `work_root`, each a non-empty absolute path
  ([protocol.md](protocol.md#create-document)); `work` lies below `work_root`, and the path from
  `work_root` to `work` is a relative path that an `href` may start with. So a module cannot open a
  session with another step's directories by mistake, and need not take the document apart.
- `options_json` is `{}` or an object with these members, both optional:

| Member | Meaning | Type | Default |
|---|---|---|---|
| `concurrency` | The threads that the session's calls share for decoding and encoding; as many for files, and as many for digests ([Threading](#threading)). | an integer from 1 to 256 | 8 |
| `max_buffer_bytes` | The largest buffer that one `read` allocates. | an integer from 1 to 2^63 - 1 | 8 GiB |

Neither option changes a value or a byte that a call produces.

## open_store and open_path

`open_store(session, host, reference_json, out_reader, info_json, error_json)` opens the store that
a [store reference](#store-references) names, `<work_root>/<href>`: `{"href": ...,
"directory_sha256": ...}`, the digest optional. It is the function for a reference that came in a
message.

`open_path(session, host, path_json, out_reader, info_json, error_json)` opens a store that the
module's *parameters* name: `{"path": ..., "directory_sha256": ...}`, the digest optional. `path` is
UTF-8, not empty and without U+0000; a relative one is resolved against `base`, an absolute one
stands for itself, as for every path in a module's parameters
([protocol.md](protocol.md#create-document)). It is a function of its own so that no message can
choose a path outside the work root: a module MUST NOT pass it a path that it received in a message,
and `open_store` refuses a `path` member as it refuses every unknown one.

Both follow a symbolic link that leads to the store, as the SDK's helpers do for a model's file.
After the checks that every call makes ([Order of checks](#order-of-checks)) they work in this
order:

1. the directory: none is `NOT_FOUND`, something that is not a directory `DATA_INVALID` with
   `details.reason` `"metadata"`;
2. the metadata, the group's `zarr.json` and those of its arrays
   ([Metadata of other software](#metadata-of-other-software));
3. the digest, when `directory_sha256` is given: the provider computes it from the store's files,
   and a difference is `DATA_INVALID` with `details.reason` `"digest"`. A symbolic link inside the
   store, or anything else in it that is neither a directory nor a regular file, is `DATA_INVALID`
   with `details.reason` `"link"`: the digest could not vouch for what it leads to;
4. `info_json`.

### Info

```json
{"arrays":{"mean":{"attributes":{"units":"mM"},"chunks":[4096],"dimensions":["cell"],"dtype":"float64","shape":[4096],"shards":null}},"attributes":{}}
```

- `attributes` holds the group's attributes, and `arrays` one member for each array, by name.
- An array has its `dtype` and `shape`; `dimensions`, an array of `rank` entries, each a string or
  `null` for an axis without a name, or `null` when the array names no axis; `chunks`, the shape of
  a chunk; `shards`, the shape of a shard, or `null` when the array has none; and its `attributes`.
- Attributes are the module's to interpret, and are passed on as they are; only a number that is no
  integer of 64 bits becomes the nearest `float64`, so that a longer integer loses digits.

### Metadata of other software

A store that a reference or a parameter names may have been written by any software, or be damaged.
Its metadata is parsed with the rules of the documents (strict JSON, 128 levels, no member twice)
and read so:

| What the provider finds | What follows |
|---|---|
| The group's `zarr.json` is missing, is not a JSON object, lacks a member that Zarr v3 requires or has a wrong value for one; or it is that of an array, not of a group | The call fails: `DATA_INVALID`, `details.reason` `"metadata"` |
| A store of Zarr v2 (a `.zgroup`, `.zarray` or `.zmetadata` and no `zarr.json`), or a `zarr_format` other than 3 | The call fails: `UNSUPPORTED`, `details.reason` `"zarr-format"` |
| A member that this specification's version of Zarr v3 does not define, in the group's `zarr.json` or an array's | It is ignored when it is an object with `"must_understand": false`, as `consolidated_metadata` is; so is a `consolidated_metadata` that is `null`. Otherwise it is a feature that is not read: for the group the call fails with `UNSUPPORTED`, `details.reason` `"metadata"`, and an array is unreadable |
| The metadata files of the store hold more than 16 MiB together | The call fails: `RESOURCE_EXHAUSTED`, `details.limit` `"metadata"` |
| A metadata file or the store's directory cannot be read, or where a link in it leads cannot be told | The call fails: `IO_ERROR`, `details.array` when the file is an array's |
| A directory in the group without a `zarr.json`, with that of a group, or with a name that is not listed ([Names](#names)); a link that leads nowhere | It is left out |
| An array's `zarr.json` is not a JSON object, lacks a member that Zarr v3 requires or has a wrong value for one | The array is unreadable: `DATA_INVALID`, `details.reason` `"metadata"` |
| An array uses a feature that the provider does not read ([What a store may hold](#what-a-store-may-hold)), or its data type, chunk grid, chunk keys or a codec has a member, or a member of its configuration, that is not known | The array is unreadable: `UNSUPPORTED`, `details.reason` `"dtype"`, `"codec"` or `"metadata"` (any other feature) |
| An array exceeds a [size limit](#size-limits) | The array is unreadable: `RESOURCE_EXHAUSTED`, `details.limit` |

A `dimension_names` that is `null` counts as one that is left out.

An **unreadable** array does not keep the store from opening: a dataset often has a coordinate of
strings beside its numbers. Its entry in `arrays` is `{"unreadable": <message>}`, and `read` of it
fails with that message and the status and details of the table.

JSON has no number that is not one. Some software writes an attribute whose value is NaN as the bare
word `NaN` all the same; the file is then not JSON, and the array is unreadable or, for an attribute
of the group, the store cannot be opened. Whoever writes the store leaves such an attribute out, or
writes it as a string.

## read

`read(reader, host, request_json, out_buffer, out_view, error_json)` reads an array, or a region of
one, into a new buffer and describes it in `out_view`, whose `struct_size` the caller has set.

```json
{"array": "concentration", "origin": [10, 0], "shape": [5, 4096]}
```

- `array` is the name of an array of the store; an unknown one is `NOT_FOUND`, and an unreadable one
  fails as [its entry](#metadata-of-other-software) says.
- `origin` is the region's first index on each axis, by default 0 on every axis; `shape` its
  extents, by default all that lies from the origin to the array's end. Both have as many entries as
  the array has axes, and the region MUST lie within the array (`INVALID_ARGUMENT` at `/origin` or
  `/shape`, or at the entry that leads outside). An extent MAY be 0. A region without elements has a
  view too, whose size, each extent of 0 counting as 1, is at most `INT64_MAX` bytes: a larger
  region without elements, which only an array of other software can have, is `RESOURCE_EXHAUSTED`
  (`"buffer"`).
- The buffer is C-contiguous, and its address is a multiple of 64. It is the module's own: no other
  buffer, reader or cache shares it, and the module MAY change it. `out_view->shape` and
  `out_view->strides` point into the buffer's object and live as long as it does, until `release`.
- A buffer larger than the session's `max_buffer_bytes` is refused before anything is read
  (`"buffer"`), and so is a region that touches more than `PRAENORA_ARRAY_STORE_MAX_CHUNKS` chunks
  (`"chunks"`): a module reads such an array in parts.
- A chunk that cannot be decoded is `DATA_INVALID`, a file that cannot be read `IO_ERROR`, each with
  `details.engine_error`. A failed or cancelled call leaves `*out_buffer` NULL and `*out_view` as it
  was.

## create_store, create_array and write

`create_store(session, host, store_json, out_writer, error_json)` starts a store in the step's work
directory:

| Member | Meaning | Type | Default |
|---|---|---|---|
| `name` | The store's name ([Names](#names)); it is one segment, so a store never lies inside another. | string | required |
| `attributes` | The group's attributes. | object | `{}` |
| `digest` | Whether `commit` computes the digest and puts it in the reference ([The digest](#the-digest)). | boolean | `true` |

When something named `name` exists in the work directory, the call returns `INVALID_STATE` with
`details.reason` `"exists"`; `commit` checks again. A module that publishes a store in each tick
puts the tick in its name.

`create_array(writer, host, array_json, error_json)` adds an array:

| Member | Meaning | Type | Default |
|---|---|---|---|
| `name` | The array's name ([Names](#names)), not yet used in the store. | string | required |
| `dtype` | Its data type, one of `dtypes` of `describe`. | string | required |
| `shape` | Its extents, 0 to 32 of them; their product, an extent of 0 counting as 1, times the size of an element is at most 2^60 bytes. | array of integers of at least 0 | required |
| `dimensions` | The names of its axes, `null` for an axis without one; the empty string is a name, and two axes may have the same one. xarray opens a store only when every axis of every array has a name. | array of `rank` entries, each a string or `null` | none are named |
| `attributes` | Its attributes. | object | `{}` |
| `chunks` | The shape of a chunk, at most 128 MiB of elements. | array of `rank` integers of at least 1 | below |
| `shards` | The shape of a shard, a file that holds several chunks: on each axis a multiple of `chunks`, which MUST be given too (`/shards` is wrong otherwise); at most 128 MiB of elements, and at most `PRAENORA_ARRAY_STORE_MAX_CHUNKS` chunks. An array with 32 axes cannot have shards. | array of `rank` integers | no shards |
| `compression` | `{"name": "zstd", "level": 1 to 22}`, `{"name": "gzip", "level": 1 to 9}`, each `level` 1 by default, or `{"name": "none"}`. | object | `zstd` at level 1 where the provider has it, otherwise `none` |
| `fill_value` | What an element reads as that was never written: a boolean; an integer within the range of the data type; a number that does not round to infinity in the data type, `"NaN"`, `"Infinity"` or `"-Infinity"`; for a complex type an array of two of these. (In a store that is read it may also be the bits of a floating-point number, such as `"0x7fc00000"`, as Zarr v3 allows.) | by data type | not a number for floating-point and complex types, so that a gap shows; `false`; 0 |

After the document's members the call checks, in this order: that the provider offers the
`compression` and then the `shards` (`UNSUPPORTED`, `details.reason` `"compression"` or `"shards"`;
a `compression.name` that is none of the three above is a wrong value on every provider, so
`INVALID_ARGUMENT`); the size of a chunk, the size of a shard and the number of chunks in it
([Size limits](#size-limits)); that no other array has the name (`INVALID_ARGUMENT` at `/name`); and
the size of the store's metadata.

The default shape of a chunk is the array's shape,
an extent of 0 counting as 1, halved (rounding up) on its first axis longer than 1 until a chunk
holds at most 8 MiB: a chunk then covers whole rows as long as it can, which suits work along the
last axis and writes in the order of the first.

`write(writer, host, request_json, view, error_json)` writes the elements of a view
([The array view](#the-array-view)) to the region of the view's shape that starts at `origin`:

```json
{"array": "anomaly", "origin": [10, 0]}
```

- `array` is an array that this writer created (`NOT_FOUND` otherwise). The view is checked by
  itself first; then it MUST have the array's data type and rank (`INVALID_ARGUMENT`,
  `details.reason` `"view"`). No value is converted.
- `origin` is by default 0 on every axis, and the region MUST lie within the array
  (`INVALID_ARGUMENT` at `/origin`). It touches at most `PRAENORA_ARRAY_STORE_MAX_CHUNKS` chunks.
- An array MAY be written in several calls, in any order; a later write replaces the elements of an
  earlier one. Calls whose regions begin and end at chunks (or shards) are the fastest, since a
  chunk that a region covers in part is read and written again.

### The writer's states

A writer is **open** when it is created, and then **spoiled** or **committed** for good:

- A `create_array`, `write` or `commit` that began its work on an open writer (steps 4 and 5 of the
  [order of checks](#order-of-checks)) and returned anything but OK, `CANCELLED` included, spoils
  it: it is not known what the store holds, so nothing can be published from it. The module closes
  the writer, and starts another store if it wants to try again.
- A `commit` that returned OK leaves it committed.
- A call that ended before it began its work changes nothing: one with a NULL handle or sink, or one
  that was cancelled before it had its turn.
- Every later call on a spoiled or committed writer but `close_writer` returns `INVALID_STATE` with
  `details.reason` `"spoiled"` or `"committed"`, and leaves the state as it is.

## commit

`commit(writer, host, reference_json, error_json)` publishes the store:

1. it computes the digest, unless the store was created with `"digest": false`;
2. it writes the [store reference](#store-references) to `reference_json`;
3. it renames the staging directory to the store's name.

The reference is written before the store appears, so a sink that refuses it leaves nothing
published. A module MUST use the reference only when `commit` returns OK: a rename that fails
(`INVALID_STATE` with `details.reason` `"exists"`, or `IO_ERROR`) comes after the reference. A store
without arrays may be published.

The files are not flushed to the device, as those of the runtime's own outputs are not.

## The digest

The digest of a store is one value of 64 hexadecimal digits. It travels in the message, so the
message trace, the outputs and the logs hold those 64 digits, never the store's data.

**What it gives.**

- *Reproducibility that can be seen.* The runtime compares and records messages
  ([reproducibility.md](reproducibility.md)), not the files that a message names. With the digest
  in its reference, two runs whose stores differ have different messages, so comparing their traces
  or outputs shows it. Without it, two runs can have equal traces while the arrays behind them
  differ.
- *Integrity.* A step that opens the store gets the arrays that were published, or an error: a file
  that was changed, truncated, lost or added since then is `DATA_INVALID`. The digest covers every
  file, so a file that a file manager leaves in the directory (`.DS_Store`, for example) counts too.

**What it costs.** Every byte of the store's files is read and hashed once by `commit` and once more
by each `open_store` that gets the digest, so 1 + N times for a store that N steps open. Opening
costs that also when the module then reads only a small region. Measured with the provider
`tensorstore`, on Linux x86-64 with 8 threads, for 0.27 GB of `float64` whose files the system had
in its cache: writing and publishing a store took about 1.8 times as long with the digest as
without (0.51 s and 0.28 s), and opening one checked about 1.5 GB of files per second, where opening
it without the digest took 2 ms. On a network file system the second reading can cost much more than
the hashing.

**What it does not say.** The digest is a function of the store's *files*, so it depends on
everything that shapes them: the data, the attributes, the chunks, the compression and its level,
and the provider's engine ([Reproducibility](#reproducibility)). Equal digests mean equal arrays.
Different digests mean different files, not that the arrays differ: the same values with other
chunks, from another version of the engine or, where it compresses to other bytes, on another
platform have another digest. The messages of such runs then differ although the science agrees.
What compares messages takes that as a difference: the traces of two runs, and a module's golden
outputs in the contract checks, whose tolerances apply to numbers only. Golden outputs that are to
hold on every platform therefore come from an instance that leaves the digest out.

**Which to choose.** The digest is on by default, because a module that leaves it out weakens what
the run's trace says, which nobody notices from the results.

| Keep the digest | Leave it out |
|---|---|
| The store is a result, or an input of steps whose results matter | The store holds intermediate values that nobody compares |
| Runs are compared by their traces or outputs, on one platform with one version of the runtime | Runs are compared across platforms or engine versions |
| The store is small beside the work of the steps, or its readers read most of it | The store is large and a step reads little of it, or many steps open it |
| The store may be copied, archived or kept beyond the run | The store is used once, in the run that wrote it |

A module that writes a store leaves the digest out with `"digest": false`. It SHOULD make this a
parameter with the digest as its default, so that the workflow's author decides, and SHOULD then put
something else in its output that changes with the data: a norm, a count, or a digest of the values
that matter. To leave out the check of one reading step only, the reading module drops
`directory_sha256` from the reference it passes to `open_store`; the trace keeps it.

## Size limits

| What | `details.limit` | Limit | Macro |
|---|---|---|---|
| Each document passed to the service, the create document included | `"document"` | 16 MiB | `PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE` |
| The `zarr.json` files of one store together, read or written | `"metadata"` | 16 MiB | `PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE` |
| One chunk of an array that is read, decoded | `"chunk"` | 512 MiB | `PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE` |
| One chunk, or one shard, of an array that is created, decoded | `"chunk"` | 128 MiB | `PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE` |
| The chunks that one `read` or `write` touches; the chunks in a shard | `"chunks"` | 1,048,576 | `PRAENORA_ARRAY_STORE_MAX_CHUNKS` |
| The buffer of one `read`; for a region without elements, the size of its view | `"buffer"` | `max_buffer_bytes`, 8 GiB by default; `INT64_MAX` | `PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE` |

What exceeds a limit is `RESOURCE_EXHAUSTED`, before the engine sees it: a store whose metadata
declares a chunk of 2^40 elements is refused, not tried. An allocation that fails is
`RESOURCE_EXHAUSTED` too, without `details.limit`, where the provider can catch it; where an
engine's own thread runs out of memory, the process may end, and a module host contains that
([process-isolation.md](process-isolation.md)).

## Errors

| Condition | Status |
|---|---|
| A NULL context, handle, sink, sink `write` or out pointer; bytes whose data is NULL with a size | `INVALID_ARGUMENT` |
| A document that is not a JSON object; an unknown member; a member of the wrong type or value; a name, `href` or region that is not allowed | `INVALID_ARGUMENT`, `details.pointer` |
| A view that is NULL, not valid or does not fit the array | `INVALID_ARGUMENT`, `details.reason` `"view"`, `details.member` where one is wrong |
| A call on a writer that is spoiled or committed | `INVALID_STATE`, `details.reason` `"spoiled"` or `"committed"` |
| A store whose name is taken | `INVALID_STATE`, `details.reason` `"exists"` |
| No such store, or no such array | `NOT_FOUND` |
| Metadata that is missing or malformed; a store whose digest differs; a link or a special file inside a store whose digest is computed or checked | `DATA_INVALID`, `details.reason` `"metadata"`, `"digest"` or `"link"` |
| A chunk that cannot be decoded | `DATA_INVALID`, `details.engine_error` |
| A store or an array with a feature that the provider does not read | `UNSUPPORTED`, `details.reason` `"zarr-format"`, `"dtype"`, `"codec"` or `"metadata"` |
| A compression or shards that the provider does not offer | `UNSUPPORTED`, `details.reason` `"compression"` or `"shards"` |
| A limit exceeded; out of memory | `RESOURCE_EXHAUSTED`, `details.limit` for a limit |
| `cancel_requested()` reported nonzero | `CANCELLED` |
| A file or directory that cannot be read, written or renamed | `IO_ERROR`, `details.engine_error` where the engine raised it |
| A sink refused a write | the status `write` returned |
| Any other failure of the engine or the provider | `INTERNAL`, `details.engine_error` where the engine raised it |

The checks of the documents, names, views, regions, limits and metadata are not part of the header.
Providers in this repository MUST share one internal implementation of them, never installed, so
that each refuses the same input with the same status and the same `details.pointer`.

## What the service guards

A module gets its directories from the runtime and hands them to the service, and native code can
open files without it. So, like the runtime's other rules for modules, these are guard rails for
module authors, not a security boundary: a store is created only directly in the step's own work
directory, and a reference from a message opens only what lies below the work root by its path,
never an unfinished store. Under the restricted sandbox profile
([process-isolation.md](process-isolation.md#the-restricted-profile)) a step can write only in its
own work directory, where the service writes, and in its module host's temporary directory. The
service has no network access and opens local files only.

## Reproducibility

- The files of a store are a function of what was written: the same calls with the same data give
  the same bytes, on one platform with one build of the provider, whatever the strides of the
  module's memory, the session's `concurrency` and the time. When an array is written in several
  calls, how it was cut into calls does not matter either, as long as no element is written twice.
  A provider stores no time, host name or random value.
- What `read` returns is a function of the store and the request.
- A run's fingerprint records the provider and its engine object
  ([runtime-services.md](runtime-services.md#fingerprint)), which names the engine's version:
  another version may compress to other bytes, and so to another digest. The fingerprint covers the
  configuration, not the files a parameter names; a store that `open_path` reads is covered when the
  parameters give its `directory_sha256`, which the workflow's author then SHOULD do.
- A run that publishes a store in each tick keeps them all, below its work root.

## Evolution

A later minor of the service MAY append functions to the table and members to the view, add optional
members to the requests, and add members to `describe`'s document, the info and the store reference
that a module can ignore; a provider MAY offer more codecs and compressions at any time. It never
changes the meaning of what exists. A provider of a later minor still refuses what it does not know,
so a module that sends a member a provider does not know gets `INVALID_ARGUMENT`, never a silent
default. A breaking change is a new major, with a new table.

Not in this version: changing or appending to a published store, Zarr v2, strings and times as data
types (a time axis is an integer or floating-point array with attributes that say so, as the CF
conventions define it), remote stores, and removing stores. How messages carry large arrays in
general is open ([open-questions.md](../open-questions.md), OQ-7).

## The tensorstore provider

The service provider `tensorstore` (`src/providers/tensorstore/`) offers `praenora.array-store@0.0`
with [TensorStore](https://github.com/google/tensorstore) 0.1.87. It is built only with
`-DPRAENORA_WITH_TENSORSTORE=ON` ([platforms.md](../platforms.md#the-tensorstore-provider)). Its
engine object is `{"name":"tensorstore","version":"0.1.87"}`, and its `describe` document is:

```json
{"codecs":["blosc","bytes","crc32c","gzip","sharding_indexed","transpose","zstd"],"compressions":["gzip","none","zstd"],"dtypes":["bool","complex128","complex64","float16","float32","float64","int16","int32","int64","int8","uint16","uint32","uint64","uint8"],"engine":{"name":"tensorstore","version":"0.1.87"},"service":"praenora.array-store","sharding":true,"version":{"major":0,"minor":0}}
```

TensorStore reads and writes the chunks. The rest is the implementation that the providers of this
repository share (`src/providers/common/array_store/`): it checks the documents, the metadata of a
store and the chunks that a call covers before TensorStore gets an array, writes every `zarr.json`
and computes the digest.

- **Sessions.** Each session has a TensorStore context of its own. At most `concurrency`
  threads encode, decode and copy chunks, and at most as many others read and write files, for all
  calls of the session together. Nothing is cached: a second `read` of a region reads its files
  again.
- **Reading.** A chunk that is cut short, whose checksum does not match, or that decodes to more or
  fewer bytes than its array says is `DATA_INVALID`; one that decodes to more is given up at the
  first byte too many, so a small file cannot fill the memory. A file that cannot be read is
  `IO_ERROR`. What is no file in the place of a chunk counts as a chunk that the store does not
  hold, and reads as the fill value: a directory, a socket, a link that leads nowhere or to a
  device, and also a file in the place of a directory above the chunk. A digest shows all of these
  ([The digest](#the-digest)).
- **The size of a chunk's file.** TensorStore reads the file of a chunk, or the part of it that a
  shard's index names, as a whole before it decodes it, whatever its size. The provider does not
  compare that size with the chunk's, for which it would have to ask the file system about every
  file once more. A file that is larger than the memory, which no writer of Zarr makes, ends the
  process; checking a digest finds it before, and a module host contains it.
- **Writing.** Compression with `zstd` writes no checksum of its own: the digest covers the chunks.
  A chunk is written to a file with a temporary name beside its own, `<chunk>_<random>.__lock`,
  which is then renamed, so a chunk's file is there as a whole or not at all, and no temporary name
  is left in a store that was published. The provider locks no file and does not wait until the
  system has written the files to the disk: a store that was published just before the *machine*
  failed may be damaged, which its digest shows. The end of the process alone damages none.
- **Paths.** TensorStore takes a `\` for a `/` on every platform and keeps names that end with
  `.__lock` to itself, so the provider refuses, with `IO_ERROR`, to read or to write an array whose
  directory has a `\` or such a name anywhere on its path. The names that a module gives have
  neither ([Names](#names)), so this concerns the paths that `open_path` gets, the place of the work
  root, and arrays of other software with such names, which the info lists like any other.
- **Cancellation.** `read` and `write` go through a region in pieces of at most 128 MiB of elements,
  or one chunk where it is larger, in at most 256 files, and poll before each. A cancelled `read`
  returns within the interval of the polls. TensorStore's threads still finish the piece that they
  had begun, in the buffer of the call, which is freed after that. A cancelled `write` returns when
  the piece is written.
- **Files that do not answer.** A thread that the system keeps waiting for a file (a network file
  system that does not answer, a pipe in the place of a chunk) is one thread fewer for the calls of
  the same session until it goes on, also after the `read` that needed the file was cancelled. When
  none is left, a `read` waits until it is cancelled, and a `write` waits and cannot be cancelled.
- **The end of a write.** A `write` returns only when TensorStore uses the module's memory no more
  and all of its files are closed, also when a chunk failed: each piece is a transaction of
  TensorStore, whose commit ends with its last file.

## The test provider `test-array-store`

The fixture provider `test-array-store` (`tests/fixtures/providers/test-array-store/`, built for the
tests only and never installed) offers `praenora.array-store@0.0` with an engine of its own, so that
the service checks and modules using the service run in every build. Its engine object is
`{"name":"test-array-store-engine","version":"1.0.0"}`, and its `describe` document is:

```json
{"codecs":["bytes"],"compressions":["none"],"dtypes":["bool","complex128","complex64","float16","float32","float64","int16","int32","int64","int8","uint16","uint32","uint64","uint8"],"engine":{"name":"test-array-store-engine","version":"1.0.0"},"service":"praenora.array-store","sharding":false,"version":{"major":0,"minor":0}}
```

Everything but the engine is the implementation that the providers of this repository share
(`src/providers/common/array_store/`). The engine keeps each chunk in a file of its elements as they
are, in either byte order; a chunk that holds the fill value alone has no file. It uses the caller's
thread only, and polls `cancel_requested()` before each chunk that it reads.

## Service checks

The service checks are a GoogleTest suite, `ArrayStoreService` (CTest label `contract`;
[`tests/contract/array_store_service_checks.hpp`](../../tests/contract/array_store_service_checks.hpp)),
that load a provider through the runtime's provider loader and test this document against its table.
A **parameter set** names the provider's manifest. What a provider may leave out, the checks take
from its `describe` document: a compression or shards that it does not offer must be refused. The
checks cover:

- the table's header and functions, and `describe` against the manifest;
- arrays of every data type, bit for bit, of the ranks 0 to 32 and without elements; views in rows,
  in columns, backwards, with gaps and with a stride of 0;
- that the bytes of a store do not depend on the strides, on how a write was cut into calls nor on
  the concurrency; that memory passed to `write` may be freed at once;
- regions, by comparing each with the elements it holds; fill values, given and by default, also
  against numbers that only compare equal to them;
- each compression and shards, offered or refused;
- the info document, the store reference, and the digest, compared with one that the checks compute
  themselves: a file that is changed, lost or added, a link, and a reference without the digest;
- `open_path`, relative and absolute, and the paths that `open_store` refuses;
- stores of other software, written file by file: both chunk key encodings with both separators,
  both byte orders, names that no module could give, arrays without axes, members that need not be
  understood, arrays that are unreadable beside one that is not, stores that cannot be opened, and
  chunks that are damaged or may not be read;
- a write that fails: its error, its writer, and that the module's memory may be freed at once;
- buffers: their alignment, that nothing shares them, and their release after everything else was
  closed, on another thread;
- a writer's states and turns, the names that are taken, and that nothing is there before `commit`
  nor after a writer was closed;
- NULL and refusing sinks, NULL handles and out pointers, bytes with a size and no data, a NULL
  host and host APIs whose `struct_size` ends before a callback; the documents of every call, and
  the order of the checks;
- each limit of [Size limits](#size-limits), and that it holds before anything is allocated;
- cancellation of every call at its first poll, its second, and so on until the call succeeds: no
  handle, no buffer, no store and no writer that could still publish is left; and of calls that
  would take long, which end soon after;
- that no error document and no log record names a directory of the run, in whatever way an engine
  quotes a path;
- reading, opening and publishing from eight threads at once.

A provider is checked by instantiating the suite in a source file of its own, as
`tests/contract/array_store_service_test.cpp` does for `test-array-store`. What a module sees of an
engine that fails, throws or keeps memory is tested with a scripted engine
(`ArrayStoreEngine`, `tests/unit/array_store_service_test.cpp`).

## References

- [ADR-0054](../adr/ADR-0054-array-store-service.md): the decision.
- [runtime-services.md](runtime-services.md): service providers, resolution and loading.
- [protocol.md](protocol.md#store-references): store references in messages.
- [python-service.md](python-service.md#the-directory-digest): the directory digest.
- [threading-and-ownership.md](threading-and-ownership.md): who owns what across the ABI.
- [module-developer-guide.md](../module-developer-guide.md#requiring-services): using a service.
- [The Zarr specifications](https://github.com/zarr-developers/zarr-specs).
