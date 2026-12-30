# ADR-0054: Array store service v0 and the provider tensorstore

- Status: Proposed
- Date: 2026-12-30
- Supersedes: none
- Superseded by: none
- Amends: [ADR-0051](ADR-0051-python-modules-call-runtime-services.md) (Python modules get
  `praenora.array-store@0` through `praenora.sdk` too)

## Context

Messages are JSON ([ADR-0007](ADR-0007-json-messages-for-v0.md)), which suits the documents that
steps exchange and not their arrays: a time course of a spatial model, an ensemble or a posterior
sample is millions of numbers. A step can write a file in its work directory that a later step reads
([ADR-0050](ADR-0050-module-directories.md)), but the runtime says nothing about its format, its
integrity or when it is complete, and each module brings a library of its own to read it.

Zarr v3 is a format for such arrays, and xarray, the usual tool for labeled arrays in Python, reads
and writes it. The pinned dependency bundle holds TensorStore, a C++ library that reads and writes
Zarr v3 with many threads, and Eigen; the pinned Python environment holds numpy, xarray, zarr and
the `tensorstore` package.

Facts that shape the decision:

- TensorStore's headers need C++20, it is linked as large static libraries, and its types depend on
  the compiler and the library's build. None of that can cross the module ABI
  ([ADR-0003](ADR-0003-native-module-abi-v0.md)) or be asked of a module's build.
- TensorStore handles arrays, not Zarr groups, and has a default context that lives for the
  process, with a cache and thread limits that every user of it shares.
- It reports a failed write while other chunks of the same write still read the source memory, and
  while their files are still being written.
- A declared chunk of 2^40 elements makes it allocate that much in a thread of its own, where the
  failure ends the process.
- numpy's arrays and Eigen's strided maps are a pointer, a data type, a shape and strides. Both can
  use memory that something else allocated.
- The runtime compares and records messages. It never sees a file that a message names.

## Decision

- **One service.** `praenora.array-store@0`, version 0.0, is a public C99 table declared in
  [`include/praenora/sdk/array_store.h`](../../include/praenora/sdk/array_store.h), installed with
  the module SDK (0.2.0, unchanged), and specified in
  [array-store-service.md](../specs/array-store-service.md). It opens stores, reads arrays or
  regions into buffers, and writes new stores. It follows the conventions of the module ABI and of
  the other services.
- **An array is described, not wrapped.** `praenora_array_view`, in a header of its own
  ([`array.h`](../../include/praenora/sdk/array.h)), is a pointer, a data type, a shape and strides
  in bytes. It is a type and not a service: allocating memory is what numpy and Eigen do already,
  and what a later service can share is the description. Whoever hands out a buffer releases it:
  `read` returns one, `release` frees it, at any time and on any thread.
- **Sessions carry the state.** A module instance opens a session with its create document, and
  everything belongs to it: the directories, the limits, the engine's context. The table offers no
  registry of open stores, no default store and no cache, and a provider never uses an engine's
  process-wide context. Two instances share published files and nothing else.
- **Stores are write-once.** A writer fills a staging directory beside the store's place, `commit`
  renames it there, and nothing changes it afterwards. A failed or cancelled call spoils its writer,
  because what the store then holds is not known. A store name is one path segment in the step's own
  work directory.
- **Nothing goes on behind a write.** `write` comes back, on success, failure or cancellation, only
  when the engine has let go of the module's memory and writes no file any more. The provider writes
  in transactions of TensorStore, whose commit ends when the last file did, also when one failed.
- **A store reference** is `{"href", "directory_sha256"}`: a path below the work root, in the form
  that [ADR-0052](ADR-0052-model-hrefs-and-model-files.md) gave the `href` of a model, and the
  directory digest defined for Python sources
  ([ADR-0044](ADR-0044-python-modules-and-providers-through-an-embedded-environment.md)). The digest
  has a name of its own, since the `sha256` beside an `href` is defined as the digest of the bytes
  that the `href` yields. References travel in message types of a module's own catalog; no schema,
  catalog entry or function of the host API changes.
- **The digest is on by default.** It is what makes two runs whose stores differ have different
  messages, and it lets the reading step notice a changed file. It costs a second pass over the
  data on each side. It covers files, not values, so equal arrays can have different digests on
  another platform or with another engine version. A module may leave it out (`"digest": false`);
  the specification and the guide say what each choice costs
  ([The digest](../specs/array-store-service.md#the-digest)).
- **A path from a message and a path from a parameter are different functions.** `open_store` takes
  a store reference and opens what lies below the work root; `open_path` takes a path of the
  module's parameters, resolved against `base`. A message can then not name a path outside the work
  root. A symbolic link below it is followed wherever it leads, as for a model's file: these rules
  guard module authors against mistakes and are no security boundary.
- **Metadata is checked before the engine sees it.** The provider parses each `zarr.json` itself,
  against limits and lists of data types, codecs and other features that the specification
  states, and builds the engine's specification from what it accepted. An array that it cannot read,
  whatever is wrong with it, does not keep the others from being read.
- **Every input has one answer.** The specification orders the checks of each call and the states of
  a writer, so that the status and the pointer of an error do not depend on the provider.
- **The provider `tensorstore`** offers the service with the bundle's TensorStore. It is built only
  with `PRAENORA_WITH_TENSORSTORE` (OFF by default, ON in the CI presets), never fetched, links the
  engine statically and PRIVATE, and exports only the provider entry point. It reads and writes the
  group's `zarr.json` itself.
- **C++20 in one place.** The repository stays C++17
  ([AGENTS.md](../../AGENTS.md)). The one exception is the static library that includes
  TensorStore's headers, compiled as C++20 behind a C++17 header of the provider; nothing else
  includes them, and no public header changes its language.
- **Rules that every provider shares.** The checks of documents, names, views, regions, limits and
  metadata, staging, publishing and the digest are one internal library,
  `src/providers/common/array_store/`, never installed, so that every provider refuses the same
  input with the same error. The fixture provider of the tests, without an engine, is built on it,
  and both providers pass one set of service checks.
- **The SDK stays free of dependencies.** For C++ modules, `array_store.hpp` wraps the table in
  owning classes with the standard library only, and `eigen.hpp` turns a view into an Eigen map and
  back; it is compiled only by a module that includes it and has Eigen. For Python modules,
  `praenora.sdk` wraps the table and hands out a `numpy.ndarray` over the service's own buffer;
  numpy and xarray are imported when a function needs them. A module that wants Eigen pins it in
  its own build, as the module template pins its other libraries; the runtime's archives do not
  ship it for modules. TensorStore is never delivered to modules.
- **It is timed.** The service becomes the fifth public service whose calls the timing profile
  measures ([ADR-0046](ADR-0046-timing-profile-of-a-run.md)), through a forwarding table that wraps
  sessions, readers and writers. Buffers are not wrapped, because one may outlive its instance.
- **Python modules use the service**, not the environment's own `zarr` or `tensorstore` packages:
  the rules above, the timing and the provider's place in the fingerprint then apply to them. This
  amends ADR-0051, whose scope was two services that hand out no objects.
- **No version changes.** The service is new at 0.0; no ABI, schema, catalog, SDK or other service
  version moves.

### Builder notes (Proposed)

The service and its provider:

- **An unreadable array does not fail the store.** An array whose metadata is wrong or not supported
  is an entry that says why, since stores of other software often hold a coordinate of strings
  beside the numbers. `open_store` fails for the group's own metadata, for any metadata file that
  cannot be read, and when all of them together exceed the limit on their size.
- **Metadata of other software is read leniently only where zarr-python is.** `null` for
  `consolidated_metadata` and `dimension_names` counts as left out. Any other member that the
  specification does not know makes the array `UNSUPPORTED`, since ignoring it could give wrong
  values, unless it says itself that it may be ignored (`"must_understand": false`).
- **Limits on codecs.** A list holds at most 16 codecs, since TensorStore builds them by recursion
  and a long list ended the process. No compressor may follow `blosc`, or a `crc32c` that follows a
  compressor: one changed byte in such a chunk made TensorStore allocate without limit on a thread
  of its own. Shards need an array of fewer than 32 axes, since a shard's index has one more.
- **Reads and writes go in pieces** of at most 128 MiB and 256 files, with a poll of the cancel flag
  before each. A write cannot be cancelled within a piece, and one with a million small chunks would
  otherwise run for minutes. A read polls while it waits too, but what TensorStore began it carries
  to the end, which would be the whole array. The cost is a barrier after each piece, up to a fifth
  of the time of a read whose files are all in memory.
- **Each piece is written in a transaction of its own.** A plain write of TensorStore returned an
  error while other files were still being written, which brought the removed staging directory back
  and read the module's memory after the call. The commit of a transaction ends with the last file;
  until then the encoded chunks of the piece are in memory.
- **What is not checked, and said so.** A chunk file larger than memory can end the process: finding
  it takes one more file operation for each chunk. A missing chunk reads as the fill value, as Zarr
  defines it, and so does whatever is not a file in its place. A digest finds both, and a module
  host contains the first.
- **Names** of stores and arrays keep to the characters that every platform's file system takes, and
  do not end with `.__lock`, which TensorStore keeps for itself; the rule holds for every provider,
  so that a module's names do not depend on the engine.
- **Error texts** of the engine name a store as the module named it, and the directories above it
  relative to that (`a.zarr/..`), so that they bring no path of the run's directories into a message
  or a trace. A store that a parameter names by an absolute path keeps that name.
- **nlohmann/json is exactly 3.12.0** in a build with TensorStore, whose headers use its types: the
  configuration stops when another version was found first.

The timing:

- **A NULL context is refused** by the forwarding functions of this service, as both of its
  providers refuse it. Those of the older services, whose providers do not check it, are as they
  were.

The SDK for C++:

- **Text that is not UTF-8 is refused**, never replaced, so that no name changes on its way into a
  store. A parameter that takes JSON must be one JSON value; the header checks its brackets and
  strings, so that it cannot add members to the request, and leaves the rest to the service.
- **Constant elements stay constant.** A view of `const` memory, such as `view_of()` of any Eigen
  object, gives out pointers to `const` only, checked when it is asked for them.

The SDK for Python:

- **A dataset is published in one call**, `publish_dataset()` of the session, because a store's
  attributes are given when it is created and the dataset holds them. The chunks and compressors in
  the encoding of its variables are not used: they come from the store the dataset was read from,
  and a `StoreWriter` takes them explicitly. What can be told without loading a variable is checked
  for all of them before the store is created; the rest shows when a variable is encoded, and the
  store is dropped then. So a dataset larger than the memory can be published, at the price of an
  error that may come after some work.
- **A masked array is refused**, also one without a masked element: which data get through must not
  depend on their values. Elements that are not aligned are copied, since numpy uses them like any
  others and a module may not know that it has them.
- **The test kit keeps stores in memory** and refuses what a provider refuses, so that a module's
  tests need neither files nor an engine. `FakeHost` takes such stores only, and not an object of
  the test's own, which would have to imitate handles, buffers and states. Its calls do not poll for
  cancellation, and its digests are not a provider's.
- **There is no such stand-in for C++**, where the SDK has no JSON parser: a C++ module is tested
  with a provider.

## Alternatives considered

- **Two services, one for stores and one for arrays.** An array service would allocate memory,
  describe it and free it, which modules do without a service. Everything else in it would be the
  view, which needs no function table.
- **TensorStore or Eigen types on the interface**, or TensorStore linked by modules. Every module
  would need the runtime's compiler, language version and copy of the library, and each would bring
  its own process-wide context and threads.
- **Arrays in messages**, as binary payloads beside the JSON or as base64. It changes the envelope,
  the trace and the validation of every message, and keeps every array of a run in the messages'
  way. It stays open ([OQ-7](../open-questions.md)); this decision answers only how a module hands a
  large array to a later step today.
- **A runtime-owned store registry** that maps names to open stores. It is state shared by
  instances, which would make results depend on their order, and it could not serve module hosts.
- **The digest off by default, or a cheaper one** (sizes and times, or the metadata only). A run
  would look reproducible when it is not, or, with times, never. TensorStore writes no digest of
  its own that covers a store.
- **Zarr through the Python environment** for all modules. A C++ module would need the
  interpreter, and the builds without the environment would have no stores.
- **An input source of a workflow for stores, or stores in test vectors.** Both change document
  formats. A store beside a module's test vectors can be named by a parameter and read with
  `open_path`.

## Consequences

- A C++ step and a Python step exchange arrays of gigabytes without converting them to JSON, each
  working on them with its own library, and the trace shows whether they changed.
- The digest is the largest single cost of a store. A module developer has to know when to leave it
  out, and the specification says how to decide. Expected outputs that hold a digest are tied to one
  platform and one engine version.
- A run that publishes a store in each tick keeps all of them; nothing removes one before the run's
  directory is removed.
- A killed module host can leave a staging directory behind, which no store reference can name.
- The provider adds a large library to an installation, and a second language version to one
  corner of the build.
- The run fingerprint names the engine, so a new TensorStore version changes it, as it may change
  the bytes of a store.
- Open: how messages carry arrays themselves (OQ-7 stays open); changing published stores, remote
  stores (OQ-34 asks it for models), and strings and times as data types.

## References

- [docs/specs/array-store-service.md](../specs/array-store-service.md): the service, normative
- [docs/specs/runtime-services.md](../specs/runtime-services.md): service providers
- [docs/specs/protocol.md](../specs/protocol.md#store-references): store references
- [ADR-0021](ADR-0021-runtime-services-through-host-api.md),
  [ADR-0026](ADR-0026-runtime-service-providers.md),
  [ADR-0027](ADR-0027-simulation-service-v0.md): services, providers, and the first service with
  handles
- [ADR-0041](ADR-0041-ci-and-releases-against-pinned-dependency-bundles.md),
  [ADR-0045](ADR-0045-python-environment-pinned-in-ci-and-installation.md): the pinned bundles
- [TensorStore](https://github.com/google/tensorstore),
  [the Zarr specifications](https://github.com/zarr-developers/zarr-specs),
  [Eigen](https://gitlab.com/libeigen/eigen)
