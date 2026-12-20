# Simulation core service `praenora.sim-core@0`

- **Version:** service `praenora.sim-core` 0.0 (`PRAENORA_SIM_CORE_SERVICE_MAJOR` 0,
  `PRAENORA_SIM_CORE_SERVICE_MINOR` 0), declared in
  [`sim_core.h`](../../include/praenora/sdk/sim_core.h) of the module SDK 0.2.0
- **Status:** Normative. Proposed ([ADR-0049](../adr/ADR-0049-sim-core-service.md)).
- **Requirement keywords:** MUST, MUST NOT, SHOULD, SHOULD NOT and MAY are used as described in
  [RFC 2119](https://www.rfc-editor.org/rfc/rfc2119).

The simulation core service lets a module run one simulation of a model, with its verification,
through an engine that the runtime owns. The module passes a request document (which model, how
long to simulate and at which interval, which observables, parameters and engine, which checks to
run) and, for a model that is text, the text; the provider writes the results, what the checks
found and the settings the run used. It is a runtime service offered by service providers
([runtime-services.md](runtime-services.md)): a module declares that it requires it, the runtime
finds and loads a provider that offers it, and the module calls the provider's engine through the C
table this document specifies. The module links no engine and may be built with any compiler.

The simulation service ([simulation-service.md](simulation-service.md)) hands out sessions, plans
and compiled kernels for a model that a module opens and steps. This service has one call,
`simulate`, which takes a whole request and returns a whole result: a module that wants a verified
time course of a model needs nothing else. The service has no objects: nothing is opened, and
nothing needs closing.

In this repository the provider `sim-core` offers the service with the Python library
inflect-sim-core, which runs in the process's embedded Python interpreter
([The provider `sim-core`](#the-provider-sim-core)), and the fixture provider `test-sim-core` offers
it without an engine ([The test provider `test-sim-core`](#the-test-provider-test-sim-core)).
Every provider of the service follows this document, and the service checks
([Service checks](#service-checks)) test that it does.

## Getting the service

A module declares the service in its manifest
([module-developer-guide.md](../module-developer-guide.md#requiring-services)):

```cmake
praenora_add_module(sim_core_module NAME sim-core-module VERSION 0.1.0
    CAPABILITIES example.estimate@0.1.0 SOURCES src/module.cpp
    REQUIRES_SERVICES praenora.sim-core@0.0)
```

and gets the table from its host API, usually once, in `create`:

```c
const praenora_sim_core_v0* sim_core =
    (const praenora_sim_core_v0*)host->get_service(
        host->context, PRAENORA_SIM_CORE_SERVICE, 17,
        PRAENORA_SIM_CORE_SERVICE_MAJOR);
```

The service's name, `praenora.sim-core`, is 17 bytes long. A module MUST use the table only when it
is not NULL, `header.abi_major` is 0, `header.reserved` is 0 and `header.struct_size` is at least
`PRAENORA_SIM_CORE_V0_BASE_SIZE`. `header.abi_minor` is the minor the provider implements: a later
minor only appends functions to the table (and members to the documents, see
[Evolution](#evolution)), and a module uses an appended function only when `struct_size` covers it.
The table lives until the process ends.

In a run, the table a module receives, in the runtime's process or in a module host, is that
process's forwarding table of the provider's ([runtime-services.md](runtime-services.md#timing)):
the same header, every function calling the provider's with the same arguments and returning its
result, timed for the run's status and timing profile. It too lives until the process ends. A table
whose header is not the one the runtime was built with, and the tables of the contract checks, are
the provider's own.

A Python module declares the service in the same way (`REQUIRES_SERVICES` or `OPTIONAL_SERVICES`
of `praenora_add_python_module()`) and gets it from its host, usually once, in `__init__`:
`context.host.get_service("praenora.sim-core", 0)` returns a `praenora.sdk.SimCore`, or `None`
when the host has no table. The Python core checks the table as above (`Error(Status.UNSUPPORTED)`
for one that cannot be used) and calls the same table. `describe()` returns the description as a
dict; `simulate(request, model=None)` takes the request as a dict and the model's text as a `str`,
a bytes-like object or `None` (empty), and returns the result as a dict, or raises
`praenora.sdk.Error` with the returned status and the error document's message and details
(`praenora.sdk.Cancelled` for `PRAENORA_STATUS_CANCELLED`)
([python-service.md](python-service.md#the-python-package-praenorasdk)).

## The table

The header is authoritative; this is its declaration, without comments:

```c
#define PRAENORA_SIM_CORE_SERVICE "praenora.sim-core"
#define PRAENORA_SIM_CORE_SERVICE_MAJOR 0u
#define PRAENORA_SIM_CORE_SERVICE_MINOR 0u
#define PRAENORA_SIM_CORE_MAX_REQUEST_SIZE ((size_t)1024 * 1024)
#define PRAENORA_SIM_CORE_MAX_MODEL_SIZE ((size_t)8 * 1024 * 1024)
#define PRAENORA_SIM_CORE_MAX_POINTS ((uint64_t)1000000)

typedef struct praenora_sim_core_v0 {
    praenora_api_header header;
    void* context;
    praenora_status (PRAENORA_CALL *describe)(void* context, praenora_sink* out_json);
    praenora_status (PRAENORA_CALL *simulate)(void* context, const praenora_host_api* host,
        praenora_bytes request_json, praenora_bytes model, praenora_sink* result_json,
        praenora_sink* error_json);
} praenora_sim_core_v0;
```

The header also defines `PRAENORA_SIM_CORE_V0_BASE_SIZE`, the size of the v0.0 table up to the end
of `simulate`, frozen at that layout as `PRAENORA_HOST_API_V0_BASE_SIZE` is. It is C99, depends only
on `abi.h`, `status.h`, `<stddef.h>` and `<stdint.h>`, and is installed with the SDK. Every function
of the table is required; `context` is the provider's, passed to both functions.

The checks of the request are not part of the header. The providers of this repository share one
internal, header-only C++ implementation of them (`src/providers/common/sim_core_request.hpp`,
never installed), so that each refuses the same requests with the same status and the same
`details.pointer`.

## Conventions

The conventions of the module ABI apply ([module-abi.md](module-abi.md#conventions)): only
fixed-width integers, `size_t`, pointers, length-delimited UTF-8 and sinks cross the table, and no
exception or `longjmp` leaves a function of the provider.

- **Borrowed inputs.** `praenora_bytes` are borrowed for the call; the provider copies what it
  keeps. Their data MAY be NULL only when their size is 0; otherwise the call returns
  `INVALID_ARGUMENT`.
- **Sinks** belong to the module. The provider writes to them only while the call runs. Every sink
  argument is required: a NULL sink, or one whose `write` is NULL, makes the call return
  `INVALID_ARGUMENT` (and when that sink is `error_json`, nothing is written). When a sink refuses a
  write, the call stops and returns the status `write` returned, after writing an error document to
  `error_json` when the refusing sink is another one. An error document that `error_json` refuses
  leaves the call's status as it is.
- **Documents** the provider writes are canonical JSON: compact, object keys sorted
  ([reproducibility.md](reproducibility.md#canonical-json)). The request it reads is a strict JSON
  object.
- **Text** that the provider writes in a document, its own messages and the engine's included, is
  valid UTF-8: a sequence that is not is replaced by U+FFFD. So every document is valid JSON.
- **Statuses** are `PRAENORA_STATUS_OK` and the general codes 1 to 12 of
  [`status.h`](../../include/praenora/sdk/status.h), except that a call ended by a refusing sink
  returns the status that sink's `write` returned, whatever its value.
- **Error documents.** A call that returns a status other than OK writes one document of the
  `pmp-error` shape to `error_json`: `{"code": <the status>, "message": <text>, "details": {...}}`.
  `details` holds `"service": "praenora.sim-core"` and, where they apply:
  - `pointer`: the JSON pointer in the request of the member that is wrong (`""` for the whole
    document, `"/model"` for model bytes that the kind does not take);
  - `limit`, `size` and `maximum`: the input over its limit (`"request"`, `"model"`, `"points"` or
    `"result"`, and the provider `sim-core`'s `"arguments"`), its size (bytes, or points) and the
    limit; `size` is left out for a grid whose count is too large to be exact;
  - `reason`: `"model-text"` with `INVALID_ARGUMENT` for a model's text that is not allowed, with
    `problem` (`"empty"`, `"nul"` or `"utf8"`) and, for the last two, `offset`, the first byte that
    is not allowed; `"model"` with `DATA_INVALID` for a model's text that a rule refuses, as the
    simulation service refuses a model text, with `rule`; with `UNSUPPORTED`, what the provider
    does not offer (`"model-kind"`, `"engine-not-installed"`, `"engine-not-applicable"`,
    `"member"` or `"model-check"`); with `INVALID_STATE`, `"engine-clash"`;
  - `rule`: the name of the rule of the model's text that refused it, as the model conversion
    service names the rule that refused a source ([The model's text](#the-models-text)), and
    `package`, the namespace of the package that the rules `comp` and `package` refuse;
  - `engine`: the engine that a request names and the provider cannot use, or, with `engine-clash`,
    the engine the request names; `engine_in_use`, with `engine-clash`: the engine that holds the
    process or, for a model of the kind `antimony` or `curated`, the engine that translates it;
  - `engine_error`: the text of a failure the engine or its library raised, and `traceback`, with
    `INTERNAL`, where the provider has one;
  - members that a provider's section names.

## Threading

- `describe` and `simulate` MAY be called from any thread at any time, concurrently; a provider
  MUST be free of data races.
- A provider MAY serialize its simulations behind a lock, or run them one at a time, when its engine
  allows nothing else; a call that waits is still subject to the call's deadline.
- A simulation in progress is not interruptible. A call that outlives its deadline ends as the
  runtime's timeout rules say ([time-cancellation-timeouts.md](time-cancellation-timeouts.md)), in a
  module host by killing the module host ([process-isolation.md](process-isolation.md)).
- The service hands out no object, so a module has nothing to close before its `destroy` returns.

## Host, logging and cancellation

- `host` is the calling instance's host API ([module-abi.md](module-abi.md#host-api)), valid for the
  call; it MAY be NULL, which means no logging and no cancellation. The provider checks that
  `host->struct_size` covers a callback before it uses it, and never keeps `host` after the call.
- Records that a call can attribute to itself go through `host->log`, so they carry the step's
  attributes: a call logs at debug level the simulation it made (the model's kind, the engine and
  the number of points).
- A call polls `host->cancel_requested()` once, before the simulation starts (after the checks of
  the request and before the rule for engines that cannot share a process). A provider that runs
  one simulation at a time polls when the call's turn has come, after it waited for the one
  before it, so that a cancellation that arrives while a call waits ends it. When it reports
  nonzero, the call stops and returns `CANCELLED`. A simulation in progress is not interrupted.
- A simulation can take long: a step that uses the service SHOULD set a timeout for its calls
  ([time-cancellation-timeouts.md](time-cancellation-timeouts.md)), and SHOULD run in a module host
  (`isolation: process`) when a crash or a call that never returns must fail that step only
  ([process-isolation.md](process-isolation.md)).

## describe

`describe(context, out_json)` writes the service's identity. For a provider with two engines:

```json
{"default_engine":"test-exact","engine":{"name":"example-engine","version":"1.0.0"},"engines":["test-alternate","test-exact"],"model_kinds":["composite","sbml"],"sbml_engines":["test-alternate","test-exact"],"service":"praenora.sim-core","version":{"major":0,"minor":0}}
```

- `service` is `"praenora.sim-core"`; `version` is `{"major": 0, "minor": <header.abi_minor>}`.
- `engine` is the `engine` object of the provider's manifest, which the run fingerprint records
  ([runtime-services.md](runtime-services.md#fingerprint)).
- `model_kinds` lists the kinds of model the provider offers, a non-empty subset of `sbml`,
  `antimony`, `composite` and `curated` ([Model kinds](#model-kinds)).
- `engines` lists the engines the provider can run, `sbml_engines` those that apply to the
  kinds `sbml` and `antimony`, a subset of `engines`, or `null` when the provider cannot say which
  engines apply. `default_engine` is the engine that runs a request that names none, one of
  `engines`. A list holds no name twice and is sorted by name, comparing UTF-8 bytes.
- It is thread-safe and free of side effects, and writes the same bytes every time: a provider
  computes it once, when it starts.

## simulate

`simulate(context, host, request_json, model, result_json, error_json)` runs the simulation that
the request describes. On success it writes the result document to `result_json` and returns OK. A
call that fails writes no result, except that a call ended by a `result_json` that refuses its write
has written part of it.

### Request

```json
{"model": {"kind": "sbml"},
 "duration": 3600.0, "interval": 60.0, "observables": ["S1"], "engine": "tellurium",
 "parameters": {"k1": 0.1}, "verify": ["ran", "finite", "admissible"],
 "bounds": {"S1": [0, null]}, "cross_engine": "<cross_engine>", "tolerance": 1e-3}
```

The request is a strict JSON object. Only `model` is required; a member that is left out takes its
default, and no member takes `null` (a member is left out instead). An unknown member is refused,
so a module never gets a silent default.

| Member | Meaning | Type | Default |
|---|---|---|---|
| `model` | Which model to simulate ([Model kinds](#model-kinds)). | object | none |
| `duration` | The length of the simulated time. | a finite number greater than 0 | 3600 |
| `interval` | The spacing of the time points; at most `duration` when both are given. | a finite number greater than 0 | 60 |
| `observables` | The model's ids whose values the result holds. | array of non-empty strings, without duplicates | the provider's default for the model, which may be none ([Result](#result)) |
| `engine` | The engine that runs the model. | a non-empty string | `default_engine` of `describe` |
| `parameters` | Values that replace the model's before the run, by id. | object of finite numbers | none |
| `verify` | The checks to run: `finite` and `admissible` name checks; `ran` is always run. A name that names no check is ignored. | array of strings | `["ran", "finite", "admissible"]` |
| `bounds` | The admissible range of an observable, `[lower, upper]`, either `null` for no bound. | object of arrays of two entries, each a finite number or `null` | none |
| `cross_engine` | An engine that runs the model again, to compare the two runs. | a non-empty string | none |
| `tolerance` | The largest relative difference for which the two runs agree. | a finite number greater than 0 | 0.001 |

A number that no double can hold, such as `1e999`, cannot be read: the request is refused as one
that is not valid JSON, at `""`.

The time grid has `points` points, `max(2, round(duration / interval) + 1)`, evenly spaced from 0 to
`duration`, with the defaults of the table for a `duration` or an `interval` that is left out;
`round` takes a half to the even neighbor, as Python's `round` does (a duration of 150 and an
interval of 60 make 3 points). The default grid has 61 points. A grid of more than
`PRAENORA_SIM_CORE_MAX_POINTS` points is refused ([Size limits](#size-limits)).

### Model kinds

| `model.kind` | The `model` bytes | `model.id` | `model.scenario` |
|---|---|---|---|
| `sbml` | The model's SBML text. | not allowed | not allowed |
| `antimony` | The model's Antimony text. | not allowed | not allowed |
| `composite` | Empty. | required: the composite's id | not allowed |
| `curated` | Empty. | required: the curated model's slug | optional: a scenario of that model |

- The text of an `sbml` or `antimony` model is the `model` bytes of the call, never a path or a
  URI: a provider MUST NOT read files or the network on its behalf, also not files or documents the
  text names. It is not empty, valid UTF-8 and has no NUL byte, and it passes the rules of
  [The model's text](#the-models-text). A BOM is part of the text, and its meaning is the
  engine's.
- `id` and `scenario` are non-empty strings.
- A provider offers a subset of the four kinds, which `describe` lists in `model_kinds`. A request
  for a kind it does not offer is `UNSUPPORTED` with `details.reason` `"model-kind"`,
  `details.pointer` `"/model/kind"` and `details.model_kinds`, `describe`'s list. The kind must be
  one of the four for the request to be valid at all: any other value is `INVALID_ARGUMENT` at
  `/model/kind`.

### The model's text

Engines read a model's text in ways that can reach files and the network: a text that is not a
document can be taken for a path or a URI, a document type declaration can declare entities that
name files, Antimony's `import` opens a file, an XML text handed over as Antimony can be read as
SBML, and an SBML document that uses the package comp names other documents by URI or path in its
external model definitions. So every provider refuses such text before an engine sees it, with the
codes and details with which the simulation service and the model conversion service refuse the
same text ([simulation-service.md](simulation-service.md), the roadrunner provider's model format
`sbml`; [model-conversion-service.md](model-conversion-service.md), the antimony provider's
formats): `DATA_INVALID`, `details.reason` `"model"` and `details.rule`, the rule's name.

The rules that read the text alone are checks that every provider shares (step 4 of the
[order of work](#order-of-work)), after the checks of the text's bytes, in this order:

- for `sbml`: `not_document`, a text whose first character other than white space (space, tab,
  line feed, vertical tab, form feed, carriage return), after an optional UTF-8 BOM, is not `<`:
  the text is the document, never a path or a URI; then `document_type`, a text that holds a
  document type declaration (`<!DOCTYPE`, in any case of letters, anywhere);
- for `antimony`: `xml`, a text whose first character other than white space, after an optional
  UTF-8 BOM, is `<`: an XML document, which would be read as SBML outside these rules (send it as
  `sbml`); then the check of imports of the antimony provider, which finds comments, strings and
  blocks as libAntimony's lexer does and refuses with the first of `import` (the word `import`, in
  any case of letters, in code) or `unterminated` (a block comment, a string or a block that the
  text does not close, after which what the lexer reads is not certain) that it meets
  ([model-conversion-service.md](model-conversion-service.md), the antimony provider's format
  `antimony`).

A provider whose engines read SBML also refuses the SBML documents that need a parser to be told
apart, after the poll of cancellation (step 8): a document whose `sbml` element declares the
package comp (a namespace whose URI holds `/comp/`), required or not and in any level
(`details.rule` `"comp"`), and a Level 3 document that requires a package (`required="true"`,
`details.rule` `"package"`); both name the package's namespace in `details.package`. A provider
that cannot make this check refuses every `sbml` model rather than pass one unchecked:
`UNSUPPORTED`, `details.reason` `"model-check"` (step 6). The provider's section says which
checks it makes.

### Result

The result document is canonical JSON:

```json
{"engine":"test-exact","results":{"time":[0.0,30.0,60.0],"y":[10.0,5.0,2.5]},"settings":{"cross_engine":null,"duration":60.0,"engine":"test-exact","interval":30.0,"model_kind":"sbml","observables":["y"],"parameters":{}},"verification":{"admissible":{},"cross_engine":null,"finite":true,"notes":[],"passed":true,"ran":true,"reproduces_card":null}}
```

- `engine` is the engine that ran the model.
- `results` holds `time`, the `points` time points, and one member for each observable (an id the
  request names, or the provider's default observables of the model): an array of the same length as
  `time`, or `null` when the engine returned no values for it. It holds nothing else: what a
  library keeps beside the values, such as the error of a failed cross-engine check, is not in it.
- A provider MAY have no default observables for a model (its section says so). A request without
  `observables` then gets a result whose `results` holds `time` alone, with `verification.ran`
  `false` and so `verification.passed` `false`; it is not an error of the call. A module that
  needs values names the observables.
- A number in the result that is not finite (not a number, or an infinity) is `null`: in `results`
  and in `verification.cross_engine.max_rel_diff`.
- `verification` holds:
  - `ran`: `true` when the engine returned values for at least one observable;
  - `finite`: `true` when every value is finite, or when the check `finite` was not asked;
  - `admissible`: when `verify` holds `admissible`, an object with one entry for each observable
    that `bounds` names, `true` when its values lie within the bounds (`{}` when no observable has
    bounds); `null` only when `verify` leaves `admissible` out;
  - `cross_engine`: `null` when no cross-engine check ran, otherwise `{"engine", "max_rel_diff",
    "within_tolerance", "compared"}`: the engine of the second run, the largest relative difference
    between the two runs, whether it is at most `tolerance`, and what the two runs were compared on
    as the library reports it, `null` when it reports none;
  - `reproduces_card`: the library's report on the model's capability card, an object that the
    library defines, or `null` when the library does not report it;
  - `notes`: strings that say what the checks did not do;
  - `passed`: `true` when `ran` and `finite` are true, every entry of `admissible` is true, a
    cross-engine check that ran is within tolerance and, when the card was checked
    (`reproduces_card` is an object), its `passed` is true.
- A `cross_engine` that cannot run is not an error of the call: the result holds the values of the
  first run, `verification.cross_engine` is `null`, `verification.passed` is `false` and `notes`
  holds a note that names the cross engine: `cross-engine check (<cross_engine>) could not run:
  <text>`, where `<cross_engine>` is the request's `cross_engine`. For a check that fails to run,
  `<text>` is the failure's text. A check that does not apply has the same note, with these texts:
  for a model of the kind `composite`,
  `cross-engine checks apply to SBML models only; a composite runs its own engine`, and for a
  `cross_engine` equal to `engine`,
  `cross engine equals primary engine (<engine>), so it is not an independent check`, where
  `<engine>` is the request's `engine` (the same name as `<cross_engine>`). A check that ran and
  found the runs different is a `cross_engine` object with `within_tolerance` `false`.
- `settings` records what the run used: `model_kind` (the request's `model.kind`, never the kind
  that a provider's library resolves the model to), `engine`, `cross_engine` (`null` when the
  request names none), `duration` and `interval` (the values used, the defaults included),
  `observables` (the request's array, `null` when the request leaves it out) and `parameters` (the
  request's object, `{}` when it leaves it out).
- A result holds no time measured on a clock, no duration of the run, and no member that differs
  between two runs of the same request. The runtime's timing profile measures the call
  ([observability.md](observability.md#timing-profile)).

### Order of work

A call works in this order, so that the same input always gets the same error:

1. the arguments: the sinks and the bytes (`INVALID_ARGUMENT`);
2. the size limits, before anything is parsed: the request, then the model
   ([Size limits](#size-limits));
3. the request: a JSON object (`""`), an unknown member (the first, by name), `model` (an unknown
   member of it, the first by name, then its `kind`, `id` and `scenario`), then `duration`,
   `interval`, `observables`, `engine`, `parameters`, `verify`, `bounds`, `cross_engine` and
   `tolerance`, each in the order of that list, and, when both are given, `interval` against
   `duration` (`INVALID_ARGUMENT`, `details.pointer`);
4. the model's bytes: the text of a model of the kind `sbml` or `antimony` (`INVALID_ARGUMENT`,
   `details.reason` `"model-text"`), then the rules that read that text alone (`DATA_INVALID`,
   `details.reason` `"model"`, [The model's text](#the-models-text)); bytes that a model of another
   kind does not take (`INVALID_ARGUMENT` at `/model`);
5. the size of the time grid (`RESOURCE_EXHAUSTED`, `details.limit` `"points"`);
6. what the provider does not offer: a kind that `model_kinds` does not list, an engine or a
   `cross_engine` that is not installed or that does not apply to the model, a member that the
   installed library lacks, a check of an `sbml` model's document that the provider cannot make
   (`UNSUPPORTED`);
7. cancellation: `cancel_requested()`;
8. the provider's checks of an `sbml` model's document that need a parser (`DATA_INVALID`,
   `details.reason` `"model"`, [The model's text](#the-models-text));
9. the rule for engines that cannot share a process
   ([Engines that cannot share a process](#engines-that-cannot-share-a-process));
10. the simulation, the verification, and the result's size limit (the provider `sim-core`:
    [Size limits](#size-limits));
11. `result_json`.

A request that a check refuses never reaches the engine. Steps 1 to 5 are the checks that every
provider shares, so every provider refuses the same request with the same status and the same
`details.pointer`; step 6 depends on what the provider offers, and the order within it is: the kind,
the engine, the `cross_engine`, the members the library lacks, then the check of an `sbml` model's
document.

## Size limits

| What | Limit | Macro | Exceeded |
|---|---|---|---|
| The request | 1 MiB (1,048,576 bytes) | `PRAENORA_SIM_CORE_MAX_REQUEST_SIZE` | `RESOURCE_EXHAUSTED`, `details.limit` `"request"`, before anything is parsed |
| The model | 8 MiB (8,388,608 bytes) | `PRAENORA_SIM_CORE_MAX_MODEL_SIZE` | `RESOURCE_EXHAUSTED`, `details.limit` `"model"`, before anything is parsed |
| The time grid | 1,000,000 points | `PRAENORA_SIM_CORE_MAX_POINTS` | `RESOURCE_EXHAUSTED`, `details.limit` `"points"`, before the engine is called |
| The result of the provider `sim-core` | 16 MiB (16,777,216 bytes) | none | `RESOURCE_EXHAUSTED`, `details.limit` `"result"`, nothing is written to `result_json` |
| The document that the provider `sim-core` hands to Python | 16 MiB (16,777,216 bytes) | `PRAENORA_PYTHON_MAX_DOCUMENT_SIZE` | `RESOURCE_EXHAUSTED`, `details.limit` `"arguments"`, after step 5 |

The request is checked before the model. The errors of the first three have `details.maximum`, the
limit, and `details.size`, the size of the input in bytes or the points of the grid (left out for a
grid whose count is too large to be exact: a duration of `1e300` and an interval of 1). The model's
limit is 8 MiB, half the limit of the Python service's documents
(`PRAENORA_PYTHON_MAX_DOCUMENT_SIZE`, [python-service.md](python-service.md)), so that the document
that the provider `sim-core` hands to Python, the request and the model's text escaped as JSON, fits
for the text of an ordinary model; a text that escaping makes larger than that, one of control
characters for example, is refused with `details.limit` `"arguments"`, whose `details.size` is the
size of that document, so that `"model"` always means the model's bytes. A provider MAY also return
`RESOURCE_EXHAUSTED` when it runs out of memory.

## Errors

| Condition | Status |
|---|---|
| A NULL sink or sink `write`; bytes whose data is NULL with a size | `INVALID_ARGUMENT` |
| A request that is not a JSON object; an unknown member; a member of the wrong type or value; `model.id` or `model.scenario` where the kind does not take it, or `id` missing | `INVALID_ARGUMENT`, `details.pointer` |
| Model bytes where the kind has none | `INVALID_ARGUMENT`, `details.pointer` `"/model"` |
| A model's text that is empty, holds a NUL byte or is not valid UTF-8 | `INVALID_ARGUMENT`, `details.reason` `"model-text"` |
| A model's text that a rule refuses: an `sbml` text that is not a document or has a document type declaration, an `antimony` text that is XML or imports a file, an SBML document that uses comp or requires a package | `DATA_INVALID`, `details.reason` `"model"`, `details.rule`, `details.package` for `comp` and `package` |
| A request, a model or a result over its size limit (or the provider `sim-core`'s document for Python); a time grid over `PRAENORA_SIM_CORE_MAX_POINTS`; out of memory | `RESOURCE_EXHAUSTED`, `details.limit` |
| A model kind the provider does not offer | `UNSUPPORTED`, `details.reason` `"model-kind"`, `details.pointer` |
| An engine (`engine` or `cross_engine`) that is not installed, or does not apply to the model | `UNSUPPORTED`, `details.reason` `"engine-not-installed"` or `"engine-not-applicable"`, `details.engine`, `details.pointer` |
| A member of the request that the installed library lacks | `UNSUPPORTED`, `details.reason` `"member"`, `details.pointer` |
| An `sbml` model whose document the provider cannot check | `UNSUPPORTED`, `details.reason` `"model-check"` |
| A second engine for SBML models in one process | `INVALID_STATE`, `details.reason` `"engine-clash"`, `details.engine`, `details.engine_in_use` |
| `cancel_requested()` reported nonzero | `CANCELLED` |
| A model the engine refuses; a composite or a slug that cannot be found, when the library tells it | `DATA_INVALID`, `details.engine_error` |
| A sink refused a write | the status `write` returned |
| Any other failure of the library or the engine, or of the provider | `INTERNAL`, `details.engine_error`, `details.traceback` where there is one |

## Engines that cannot share a process

Two engines of a provider that each link the same C library statically (the SBML library, for
example) can crash a process that loads both. That is why the service has one rule for the models
that engines run as SBML, and why a provider applies it whether or not its own engines would
conflict: the behavior of a step does not depend on which provider serves it. Every provider that
offers more than one engine for models of the kind `sbml` (`sbml_engines` of `describe`, or
`engines` when that is `null`, holds more than one name) MUST apply this rule, and every provider
that offers the kind `antimony` or `curated` MUST apply its check of the translating engine (the
third item), whatever the number of its engines:

- the provider records, for the process, the first engine that ran a model of the kind `sbml`,
  `antimony` or `curated`;
- a later request for a model of one of these kinds whose engine differs from the recorded one is
  refused: `INVALID_STATE`, `details.reason` `"engine-clash"`, `details.engine` (the engine of the
  request) and `details.engine_in_use` (the recorded one). The message names the remedy, running the
  step in a module host (`isolation: process`);
- for a model of the kind `antimony` or `curated` that the provider translates to SBML before an
  engine runs it, the engine that translates it is in use together with the request's engine (the
  provider's section names it). When it differs from the request's engine, the request itself is
  refused as an engine clash, since both would load in one process: `details.engine` is the
  request's engine and `details.engine_in_use` the translating engine. This check comes before the
  comparison with the recorded engine, and a request it passes records one engine, the request's,
  which is the translating one too;
- an engine is recorded only after every check of steps 6 and 8 has passed, right before the engine
  is called, so a refused request records nothing; and an engine that is used only for
  `cross_engine` does not count, since the provider runs it in a process of its own;
- composite models are not guarded.

A provider with one engine for SBML models cannot violate the rest of the rule, but it can violate
it through the translating engine of an `antimony` or `curated` model, which is why that check is
required of it too.

A step that uses more than one engine, or runs beside the providers `roadrunner` or `antimony`
(which link the same SBML library), SHOULD run in a module host
([process-isolation.md](process-isolation.md)). Windows has no module hosts in this version: there
a process uses one engine.

## Reproducibility

- A simulation is a function of the request, the model's bytes and the engine's identity and
  environment: for the same ones, the result is the same bytes, in one process and across processes,
  on one platform with one build ([reproducibility.md](reproducibility.md)), and the same input gets
  the same error.
- No time measured on a clock enters a result, and a number that is not finite is `null`.
- A run's fingerprint records each service it resolved, with its provider and the provider's engine
  object, which `describe` reports as `engine`
  ([runtime-services.md](runtime-services.md#fingerprint)). The engine object names the engine's
  version and, for an engine library that comes from a repository whose files the environment's lock
  does not hash, the commit it was built from, so that the fingerprint follows the library's code.
- A module SHOULD record what it simulated (the result, or a digest of it, with the engine) where
  its results are reported, in its outputs or diagnostics.

## Evolution

A later minor of the service MAY append functions to the table, add optional members to the request
and members to the result and to `describe`'s document that a module can ignore; a provider MAY
offer more model kinds and engines at any time. It never changes the meaning of what exists. A
provider of a later minor still refuses what it does not know, so a module that sends a member a
provider does not know gets `INVALID_ARGUMENT`, never a silent default. A breaking change is a new
major, with a new table.

## The provider `sim-core`

The provider `sim-core` (`src/providers/sim-core/`, installed in
`lib/praenora/providers/sim-core`) offers `praenora.sim-core@0.0` with inflect-sim-core, a library
of the Python environment, in the process's one embedded interpreter
([python-service.md](python-service.md)). It is built only with the Python environment
(`PRAENORA_WITH_PYTHON_ENVIRONMENT`), its version is the runtime's, and its table is implemented in
Python: a native library, which links no Python, does steps 1 to 5 of the order of work with the
checks that every provider of the service shares, then calls the Python object
`praenora_sim_core:Service` of its Python sources (installed beside it in `python/`), which does
the rest with the library; no HTTP is involved. The native library writes the error documents of
that object with `details.service`, and its result as canonical JSON, at most 16 MiB. A module's
host API shorter than one of ABI v0, which the service accepts and the Python core does not, reaches
the object as a copy that holds the callbacks it covers and NULL for the others
([python-service.md](python-service.md#providers-implemented-in-python)).

- **Engine object.** `{"name":"inflect-sim-core","version":<v>,"commit":<c>,"environment":{...}}`:
  `version` is the version of the environment's distribution `simulation-core`, `commit` the
  commit of inflect-sim-core that the environment was built from, both read from the environment's
  manifest when the build is configured (a manifest without them stops the configuration), and
  `environment` names the environment and the digest of its lock, as for every provider that runs
  Python. The commit is there because the lock records the library as a source from a path,
  without a commit, so the lock's digest does not change when the library's code does; with the
  commit, a run's fingerprint follows the library's code.
- **Observables.** The provider has no default observables for `sbml` and `antimony` models: the
  library simulates only the ids a request names, and a request without `observables` gets
  `results` with `time` alone, `verification.ran` `false` and `verification.passed` `false` (not an
  error), so a module names the observables it needs. A `curated` model's card may name
  observables, which the library uses when the request names none.
- **The model's text.** Beside the rules that every provider shares, the Python object reads the
  text of an `sbml` model with the environment's `libsbml` (imported when the provider starts)
  before the library sees it, from its first `<` (without the BOM and the white space before it),
  and refuses a document that uses comp or requires a package
  ([The model's text](#the-models-text)); the library gets the text unchanged. Where `libsbml`
  cannot be imported, every `sbml` model is `UNSUPPORTED` (`"model-check"`). The SBML into which
  `tellurium` translates an `antimony` model or a curated model's card is made inside the library
  and is not read again: Antimony that imports nothing names no other document, and the
  translation writes flat SBML.
- **Model kinds.** `sbml` and `antimony`, and `curated` when the environment's library can import
  its database of curated models. Never `composite`: the library resolves a composite from a
  `workspace.yaml` in the process's working directory or in the directory that `WORKSPACE_DIR`
  names, which is not a document of the request and would make a result depend on the process's
  environment; a request for a composite is refused as `UNSUPPORTED` (`"model-kind"`).
- **Engines.** `describe` names the engines of the installed library, those that run SBML models
  and the default; a module takes another engine from it, never from a list of its own. Engines
  the installed library cannot apply to a model's kind are refused before anything runs
  (`UNSUPPORTED`, `"engine-not-applicable"`). The engine that translates an `antimony` or
  `curated` model to SBML is `tellurium`, so a request for such a model with another engine is an
  engine clash ([Engines that cannot share a process](#engines-that-cannot-share-a-process)).
- **Start.** The provider's start creates the object, which imports the library, slow to import,
  and calls `describe` once; the table's `describe` document is kept from then on. So the import
  is part of the provider's start, and no module's call waits for it.
- **One at a time.** The library's engines keep state that threads share, so the object runs one
  simulation at a time; a call waits for the one before it, and polls cancellation once its turn
  has come, then reads an `sbml` model's document. Steps that simulate at the same time run in
  parallel only in module hosts of their own.
- **Cross-engine checks.** The library runs the engine of `cross_engine` in a child process. Where
  a process may start no other, as in a module host with the restricted sandbox profile
  ([process-isolation.md](process-isolation.md)), the check cannot run: the result's verification
  has no `cross_engine` object, a note that says so, and `passed` false.
- **Isolation.** A step that uses this provider SHOULD run in a module host
  (`isolation: process`): a step that needs another engine for SBML models than one that already
  ran in the process, or that runs beside the providers `roadrunner` or `antimony`, needs one.
  Windows has no module hosts in this version, so there a process uses one engine.

## The test provider `test-sim-core`

The fixture provider `test-sim-core` (`tests/fixtures/providers/test-sim-core/`, built for the
tests only and never installed) offers `praenora.sim-core@0.0` without an engine, so that the
service checks and modules using the service run in every build. Its engine object is
`{"name":"test-sim-core-engine","version":"1.0.0"}`, and its `describe` document is:

```json
{"default_engine":"test-exact","engine":{"name":"test-sim-core-engine","version":"1.0.0"},"engines":["test-alternate","test-exact"],"model_kinds":["composite","sbml"],"sbml_engines":["test-alternate","test-exact"],"service":"praenora.sim-core","version":{"major":0,"minor":0}}
```

It uses the checks of the request that every provider shares, for every refusal of steps 1 to 5 of
the [order of work](#order-of-work), and writes every error document with the shared
`error_document()`. For the rest:

- **Kind `sbml`.** The model's text is checked (not empty, valid UTF-8, no NUL byte, the rules that
  every provider shares) and otherwise not interpreted; the fixture reads no document, so it makes
  no check of step 8. Each observable that the request names, `y` when it names none, has the values
  of a toy decay, `y(t) = y0 * exp(-k * t)`, where `k` and `y0` are the request's parameters of
  these names (0.1 and 10 when it leaves them out; other parameters are accepted and ignored). An
  observable named `time` is ignored: `results.time` is the grid.
- **Kind `composite`.** The id `test.decay` is the same decay, with the observable `y` only; the id
  `test.blowup` has `y(t) = 1 / (1 - i)` at the point of index `i`, so that the point of index 1 is
  a pole: its value is not finite and is written `null`. An observable that the composite lacks has
  no values (`null`). Another id is `DATA_INVALID`, with `details.engine_error` a text that names
  the two ids. A composite is not guarded by the rule for engines that cannot share a process.
- **The grid.** `points` points as [Request](#request) says, `t_i = i * duration / (points - 1)`,
  the last one exactly `duration`.
- **Engines.** `test-exact` (the default) and `test-alternate`, which apply to both kinds and give
  the same values, so that `sbml_engines` is `engines`. An `engine` or a `cross_engine` that is
  neither is `UNSUPPORTED`, `engine-not-installed`, at `/engine` or `/cross_engine`; a kind other
  than `sbml` and `composite` is `UNSUPPORTED`, `model-kind`, as the order of work says.
- **Verification.** `ran`, `finite` and `admissible` as the [result](#result) says; a value that is
  not finite is outside any bounds, `admissible` has an entry for each observable that has values
  and that `bounds` names (a name in `bounds` that is no observable of the result has none), and
  `reproduces_card` is `null`.
- **Cross-engine checks.** For an `sbml` model and a `cross_engine` other than the engine, the
  fixture reports `{"compared": [...], "engine": <cross_engine>, "max_rel_diff": 0.0,
  "within_tolerance": true}`, `compared` holding the observables that have values, in order: the
  engines agree. A `cross_engine` that does not apply is one note of the [result](#result), with
  `verification.cross_engine` `null` and `passed` `false`: for a model of the kind `composite`, the
  composite's note, whatever the engines; otherwise, for a `cross_engine` equal to the engine,
  which is the request's `engine`, or `default_engine` when the request leaves it out, the note of
  equal engines.
- **The engine rule.** The first engine that runs an `sbml` model holds the process, behind a
  mutex, and the other one is refused as the section
  [Engines that cannot share a process](#engines-that-cannot-share-a-process) says. A cross engine
  is not recorded.
- It polls `cancel_requested()` once, after the checks of step 6, and logs a debug message through
  the calling instance's host for each simulation, and `test-sim-core started` to its own logger
  when it starts. A result holds no time measured on a clock, and a value that is not finite is
  `null`, so that the same request gets the same bytes.

## Service checks

The service checks are a GoogleTest suite, `SimCoreService` (CTest label `contract`;
[`tests/contract/sim_core_service_checks.hpp`](../../tests/contract/sim_core_service_checks.hpp)),
that load a provider through the runtime's provider loader and test this document against its
table. A **parameter set** names the provider's manifest, the text of a model that the provider
runs as SBML with the ids of some of its observables, and, when the provider offers the kind
`composite`, the id of a composite it runs. Everything else a check needs comes from the provider's
`describe` document: the kinds, the engines and the default engine. No check names an engine:
"another engine" is the first entry of `sbml_engines` (of `engines` when that is `null`) that is not
the engine the checks run models with. The checks cover:

- the table's header and functions, and `describe` (the engine equals the manifest's, the lists are
  sorted and hold no name twice, `default_engine` is one of `engines`, the same bytes every time
  and from any thread);
- a simulation on the grid of 5 points and on the grids of 3 (a half rounds to the even neighbor),
  61 (the defaults) and 2 points, the result document's members and their types, `time` and the
  observables, the settings, the rules that derive `passed`, one poll of `cancel_requested()` and a
  log record on a host;
- the same bytes for the same request and the same error, and from two threads making 20 calls each;
- the verification, with `verify` and `bounds` (`admissible` `{}` and `null`, a name that is no
  check ignored, `finite` not asked, bounds that no value meets);
- the refusals that every provider shares, each compared with the request checks
  (`src/providers/common/sim_core_request.hpp`): the status and `details.pointer`, `limit`,
  `reason` and `problem`, the request checked before the model's bytes, the sizes before anything
  is parsed, and a request that is refused never reaches the engine (the host is not polled); a
  grid over the limit, with and without `details.size`;
- the rules of the model's text that every provider shares: an `sbml` text that is a path or a URI,
  or has a document type declaration, and an `antimony` text that imports a file, does not close a
  comment or is XML, each `DATA_INVALID` with `details.reason` `"model"` and its `details.rule`,
  before the kinds the provider offers and without a poll of the host (no file that a text names
  exists);
- a kind that the provider does not offer, `UNSUPPORTED` at `/model/kind` with `describe`'s
  `model_kinds` and before the engine, and an `engine` or a `cross_engine` that is not installed,
  at its pointer;
- a `cross_engine` equal to the engine (the note, `cross_engine` `null`, `passed` `false`), and,
  when the provider has another engine for SBML models, a `cross_engine` that runs or says why it
  did not, and is not recorded as the engine that holds the process;
- NULL and refusing sinks (every status a sink returns ends the call with it), bytes with a size and
  no data, a NULL host, host APIs whose `struct_size` ends before a callback, and cancellation: a
  call cancelled before the run, which a refused request precedes and which records no engine;
- when the provider has another engine for SBML models, the rule for engines that cannot share a
  process: the first engine runs, the other is `INVALID_STATE` with `details.reason`
  `"engine-clash"`, `details.engine` and `details.engine_in_use`, after the poll of cancellation
  and not before it, and a refused request records nothing;
- no member named `wall_s` anywhere in a result;
- when the provider offers the kind `composite`, a run of the composite.

A provider is checked by instantiating the suite with its parameter set in a source file of its own
(`tests/contract/sim_core_service_test.cpp` does so for `test-sim-core`, with
`tests/fixtures/models/sbml/decay.xml`, whose observables are `x` and `y`, and the composite
`test.decay`). Beside the checks, that file's `SimCoreFixture` tests what only the fixture does: its
values, its defaults, `null` for a value that is not finite (`test.blowup`), the note for a
`cross_engine` on a composite, a cross-engine check that runs, composites that the engine rule does
not guard, observables that a composite lacks and an unknown composite.

## References

- [ADR-0049](../adr/ADR-0049-sim-core-service.md): the simulation core service and the provider
  `sim-core`.
- [ADR-0026](../adr/ADR-0026-runtime-service-providers.md) and
  [runtime-services.md](runtime-services.md): service providers, resolution and the fingerprint.
- [ADR-0021](../adr/ADR-0021-runtime-services-through-host-api.md): runtime services through the
  host API.
- [simulation-service.md](simulation-service.md) and
  [model-conversion-service.md](model-conversion-service.md): the services whose conventions this
  service shares.
- [python-service.md](python-service.md): the Python service, Python modules and the providers
  that run Python.
- [module-abi.md](module-abi.md): conventions, the host API and sinks.
- [threading-and-ownership.md](threading-and-ownership.md): threads and ownership across the ABI.
- [reproducibility.md](reproducibility.md): canonical JSON and the fingerprint.
- [process-isolation.md](process-isolation.md): module hosts, which end calls past their deadline.
- [time-cancellation-timeouts.md](time-cancellation-timeouts.md): deadlines and cancellation.
- [observability.md](observability.md#timing-profile): the timing profile that measures a call.
