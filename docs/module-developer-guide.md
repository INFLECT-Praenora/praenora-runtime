# Module developer guide

This guide is for teams that write Praenora modules: libraries, built in their own repositories,
that implement one or more capabilities of the protocol catalog and that the runtime loads at run
time. It covers the module SDK, the rules of the ABI, the C++ adapter, the manifest,
`praenora_add_module()`, runtime services and the services that simulate and convert models, the
in-process test kit, modules in Python, test vectors, the contract checks, the determinism and
portability rules, and versioning. The normative rules are in
[specs/module-abi.md](specs/module-abi.md), [specs/manifest.md](specs/manifest.md) and
[specs/threading-and-ownership.md](specs/threading-and-ownership.md).

The commands were run on macOS arm64 against an installation of this repository's `dev` build.
On Linux and Windows they are not yet verified, though CI builds the install tests' consumer
module against an installation there ([platforms.md](platforms.md)).

## What a module is

- A library of type `MODULE` (`<name>.so` on Linux and macOS, `<name>.dll` on Windows) that exports
  one C function, `praenora_module_get_api`, which returns a static table of C function pointers:
  ABI v0. Nothing else crosses between the runtime and the module: no C++ types, no exceptions, no
  allocations that the other side frees.  [LS NOTE: This seems a bit strict, but a reasonable initial goal?  And actually, I'm not sure what the C function pointers are going to do if they don't return some allocated thing that someone has to free?  I guess what I want here is a list of things the function pointers *can* do, instead of a list of things they can't do.  Unless I'm reading it wrong, and c++ types, exceptions, and allocations can indeed be returned/modified, as long as there's a C function pointer that declares it so?]
- A manifest, `<name>.pmm.json`, beside the library: the module's name and version, the ABI,
  protocol and SDK versions it was built for, its platform, the capabilities it implements and the
  JSON Schema of its parameters. The runtime reads manifests to find and check modules without
  running any of their code.
- Optionally, test vectors: inputs and expected outputs that the contract checks run. [LS NOTE: what format are these test vectors?  Is there a directory?  Expected filnames?]

A module implements capabilities that are chosen by the group as a whole: an individual group does not choose its modules' inputs nor its place in a workflow. If certain capabilites turn out to be necessary that weren't forseen, this is worked out as a group, and cannot be changed unilaterally.

A workflow definition gives each step a capability, and a workflow configuration binds the step to a module that implements it, so modules of the same capability are interchangeable.

## The SDK

The SDK is the CMake package component `ModuleSDK` of an installation of `praenora-runtime`. It
needs only a C or C++ compiler: no runtime library and no third-party package.

| Part | Content |
|---|---|
| `praenora/sdk/abi.h` | The C ABI v0: the entry point, the function table, the host API, sinks (C99). |
| `praenora/sdk/status.h` | The status codes `PRAENORA_STATUS_*` and `praenora_status_name()` (C99). |
| `praenora/sdk/simulation.h` | The table of the simulation service `praenora.simulation@0` (C99; [Using the simulation service](#using-the-simulation-service)). |
| `praenora/sdk/model_conversion.h` | The table of the model conversion service `praenora.model-conversion@0` (C99; [Using the model conversion service](#using-the-model-conversion-service)). |
| `praenora/sdk/sim_core.h` | The table of the simulation core service `praenora.sim-core@0` (C99; [Using the simulation core service](#using-the-simulation-core-service)). |
| `praenora/sdk/array_store.h` | The table of the array store service `praenora.array-store@0` (C99; [Using the array store service](#using-the-array-store-service)). |
| `praenora/sdk/array.h` | The array view: an array in memory as a pointer, a data type, a shape and strides (C99; [array-store-service.md](specs/array-store-service.md#the-array-view)). |
| `praenora/sdk/array_store.hpp` | C++ classes over that table: sessions, readers, writers and buffers that close themselves, array views and slices, failures as exceptions (header-only, C++17 standard library only). |
| `praenora/sdk/eigen.hpp` | Array views as Eigen maps and Eigen objects as array views, without copies (header-only; the module brings Eigen 3.4 or later). |
| `praenora/sdk/version.h` | The SDK and protocol versions the SDK was built with. |
| `praenora/sdk/module.hpp` | The optional C++ adapter (header-only, C++17 standard library only). |
| `praenora/sdk/href.hpp` | `read_href()` and `sha256_hex()`: what the `href` of a model names, checked against its `sha256` (header-only; [Files a module reads and writes](#files-a-module-reads-and-writes)). |
| `praenora/sdk/testing.hpp` | The in-process test kit (header-only). |
| `PraenoraModule.cmake` | `praenora_add_module()`, loaded by `find_package`. |
| `praenora/sdk/python.h` | The table of the Python service `praenora.python@0` (C99; [C and C++ modules that use Python](#c-and-c-modules-that-use-python)). |
| `praenora/sdk/python_module.hpp` | The native side of Python modules, which `praenora_add_python_module()` generates a source for (header-only; [Modules in Python](#modules-in-python)). |
| `PraenoraPythonDigest.cmake` | `praenora_python_directory_digest()`, the digest of a directory's Python sources ([python-service.md](specs/python-service.md#the-directory-digest)). |
| `PraenoraPythonModule.cmake` | `praenora_add_python_module()`, loaded by `find_package` ([Modules in Python](#praenora_add_python_module)). |

```cmake
find_package(Praenora 0.4 REQUIRED COMPONENTS ModuleSDK)
```

gives the target `Praenora::ModuleSDK`, `praenora_add_module()` and
`praenora_add_python_module()`. The package accepts every 0.4.z installation and no other
(`SameMinorVersion`: while the version is 0.x, a change of the minor may break compatibility). To
build against later runtimes too, request a version range (CMake 3.19 or later): its lower end is
the earliest runtime the module works with, its upper end a bound the module chooses.

```cmake
find_package(Praenora 0.4...<1.0 REQUIRED COMPONENTS ModuleSDK)
```

accepts 0.4.0 and every later 0.y.z. Before 1.0 a later minor may still break the module, so its
own tests against each runtime decide how far the range reaches. Wherever it is built, the runtime
that loads the module checks it as [Versioning](#versioning) says.

## A first module

This example implements the capability `example.estimate@0.1.0`, which the example workflow's
`estimate` step needs, in a simpler way than the example module: each tick, every series and
variable is estimated by its latest usable observation. It uses nlohmann/json to read and write
JSON, as the example modules do; the SDK itself parses no JSON, so any library will do.

First install `praenora-runtime` somewhere, from its build tree, with the example modules (the
commands of this section run from a checkout of this repository):

```bash
PREFIX="${TMPDIR:-/tmp}/praenora-install"
cmake --install build/dev --prefix "$PREFIX"
cmake --install build/dev --prefix "$PREFIX" --component Examples
```

Then create the module's directory, for example `${TMPDIR:-/tmp}/last-value-estimator`, with these
files.

`CMakeLists.txt`: the library, its manifest and its test vectors, and an in-process test:

```cmake
cmake_minimum_required(VERSION 3.24)
project(last_value_estimator VERSION 0.1.0 LANGUAGES CXX)

find_package(Praenora 0.4 REQUIRED COMPONENTS ModuleSDK)
find_package(nlohmann_json 3.11 REQUIRED)

praenora_add_module(last_value_estimator
    NAME last-value-estimator
    VERSION 0.1.0
    CAPABILITIES example.estimate@0.1.0
    SOURCES last_value.cpp
    MANIFEST_TEMPLATE last-value-estimator.pmm.json.in
    TEST_VECTORS vectors.json
    LINK_LIBRARIES nlohmann_json::nlohmann_json)

# In-process tests with the SDK's test kit (praenora/sdk/testing.hpp): no library is loaded.
enable_testing()
find_package(GTest 1.11 REQUIRED)
include(GoogleTest)
add_executable(last_value_test last_value_test.cpp)
target_link_libraries(last_value_test PRIVATE
    Praenora::ModuleSDK nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(last_value_test)
```

`last_value.hpp`: the module class, in a header so that the test can include it too:

```cpp
// last-value-estimator: the capability example.estimate@0.1.0. Each tick, every series and
// variable is estimated by its latest usable observation in the tick's batch.
#ifndef LAST_VALUE_HPP
#define LAST_VALUE_HPP

#include <praenora/sdk/module.hpp>

#include <nlohmann/json.hpp>

#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace last_value {

namespace sdk = praenora::sdk;
using nlohmann::json;

class LastValue final : public sdk::Module {
public:
    explicit LastValue(const sdk::CreateContext& context) : host_(context.host) {}

    std::string invoke(std::string_view invocation_json) override {
        const json invocation = json::parse(invocation_json, nullptr, false);
        if (!invocation.is_object()) {
            throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT, "the invocation is not JSON");
        }
        try {
            const json& batch = invocation.at("inputs").at("observations").at("data");
            // Rows arrive sorted by time, so the last usable row of a key is its latest. A
            // std::map keeps the estimates in a deterministic order.
            std::map<std::pair<std::string, std::string>, json> latest;
            for (const json& row : batch.at("observations")) {
                if (row.value("missing", false) || row.value("censoring", "none") != "none" ||
                    !row.at("value").is_number()) {
                    continue;
                }
                latest[{row.at("series_id").get<std::string>(),
                        row.at("variable_id").get<std::string>()}] = row;
            }
            json estimates = json::array();
            for (const auto& [key, row] : latest) {
                estimates.push_back({{"series_id", key.first},
                                     {"variable_id", key.second},
                                     {"time", row.at("time")},
                                     {"value", row.at("value")},
                                     {"basis", "observation"}});
            }
            if (host_.log_enabled(sdk::LogLevel::debug)) {
                host_.log(sdk::LogLevel::debug, std::to_string(estimates.size()) + " estimates");
            }
            json state = {{"time_unit", batch.at("time_unit")}, {"estimates", estimates}};
            return json{{"outputs", {{"state", {{"data", std::move(state)}}}}}}.dump();
        } catch (const json::exception& error) {
            throw sdk::Error(PRAENORA_STATUS_DATA_INVALID, error.what());
        }
    }

private:
    sdk::Host host_;
};

} // namespace last_value

#endif // LAST_VALUE_HPP
```

`last_value.cpp`: the library's one source file, which defines the exported entry point:

```cpp
// The module's library: its single exported entry point, praenora_module_get_api.
#include "last_value.hpp"

PRAENORA_SDK_DEFINE_MODULE(last_value::LastValue)
```

`last-value-estimator.pmm.json.in`: the manifest template; `praenora_add_module()` fills in the
`@...@` variables:

```json
{
  "kind": "module-manifest",
  "format_version": "@PRAENORA_MODULE_MANIFEST_FORMAT_VERSION@",
  "module": {
    "name": "@PRAENORA_MODULE_NAME@",
    "version": "@PRAENORA_MODULE_VERSION@",
    "summary": "Estimates each series by its latest usable observation."
  },
  "abi": { "major": @PRAENORA_ABI_MAJOR@, "minor": @PRAENORA_ABI_MINOR@ },
  "pmp_version": "@PRAENORA_PMP_VERSION@",
  "sdk_version": "@PRAENORA_SDK_VERSION@",
  "library": { "path": "@PRAENORA_MODULE_LIBRARY_FILE@" },
  "platform": { "os": "@PRAENORA_MODULE_OS@", "arch": "@PRAENORA_MODULE_ARCH@" },
  "capabilities": @PRAENORA_MODULE_CAPABILITIES_JSON@,
  "parameters_schema": {
    "$schema": "http://json-schema.org/draft-07/schema#",
    "type": "object",
    "additionalProperties": false
  },
  "features": { "concurrency": "instance" },
  "tests": { "vectors": "@PRAENORA_MODULE_TEST_VECTORS@" }
}
```

`vectors.json`: one case of one tick, with the expected output:

```json
{
  "kind": "module-test-vectors",
  "format_version": "0.1.0",
  "cases": [
    {
      "name": "latest-observation-wins",
      "capability": { "id": "example.estimate", "version": "0.1.0" },
      "time": { "unit": "d", "start": 0.0, "period": 1.0 },
      "ticks": [
        {
          "inputs": {
            "observations": {
              "window": { "start": 0.0, "end": 1.0 },
              "time_unit": "d",
              "observations": [
                { "series_id": "S01", "variable_id": "population", "time": 0.25, "value": 10.0 },
                { "series_id": "S02", "variable_id": "population", "time": 0.5, "value": null,
                  "missing": true },
                { "series_id": "S01", "variable_id": "population", "time": 0.75, "value": 12.5 }
              ]
            }
          },
          "expect": {
            "outputs": {
              "state": {
                "time_unit": "d",
                "estimates": [
                  { "series_id": "S01", "variable_id": "population", "time": 0.75,
                    "value": 12.5, "basis": "observation" }
                ]
              }
            }
          }
        }
      ]
    }
  ]
}
```

`last_value_test.cpp`: the module driven in process by the test kit:

```cpp
// The module driven in process by the SDK's test kit: FakeHost stands in for the runtime's host
// API and DirectModule calls the module's function table directly.
#define PRAENORA_MODULE_NAME "last-value-estimator"
#define PRAENORA_MODULE_VERSION "0.1.0"
#define PRAENORA_MODULE_CAPABILITIES "[{\"id\":\"example.estimate\",\"version\":\"0.1.0\"}]"

#include "last_value.hpp"

#include <praenora/sdk/testing.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace {
PRAENORA_SDK_DEFINE_MODULE_GETTER(last_value::LastValue, last_value_get_api)
} // namespace

using praenora::sdk::testing::DirectModule;
using praenora::sdk::testing::FakeHost;

TEST(LastValue, KeepsTheLatestUsableObservation) {
    FakeHost host;
    DirectModule module(&last_value_get_api);
    ASSERT_EQ(module.create(host, R"({"parameters": {}})").status, PRAENORA_STATUS_OK);
    const auto result = module.invoke(R"({"inputs": {"observations": {"data": {
        "time_unit": "d", "observations": [
          {"series_id": "S01", "variable_id": "x", "time": 0.25, "value": 1.0},
          {"series_id": "S01", "variable_id": "x", "time": 0.75, "value": 2.0}]}}}})");
    ASSERT_EQ(result.status, PRAENORA_STATUS_OK) << result.error;
    const auto state = nlohmann::json::parse(result.output)["outputs"]["state"]["data"];
    EXPECT_EQ(state["estimates"].size(), 1u);
    EXPECT_EQ(state["estimates"][0]["value"], 2.0);
}

TEST(LastValue, RefusesAMalformedInvocation) {
    FakeHost host;
    DirectModule module(&last_value_get_api);
    ASSERT_EQ(module.create(host, R"({"parameters": {}})").status, PRAENORA_STATUS_OK);
    EXPECT_EQ(module.invoke("{").status, PRAENORA_STATUS_INVALID_ARGUMENT);
}
```

Build it against the installation, run its tests, and check it with the installed tool:

```bash
MODULE="${TMPDIR:-/tmp}/last-value-estimator"
cmake -S "$MODULE" -B "$MODULE/build" -G Ninja -DCMAKE_PREFIX_PATH="$PREFIX"
cmake --build "$MODULE/build"
ctest --test-dir "$MODULE/build"
"$PREFIX/bin/praenora" modules list --module-path "$MODULE/build"
"$PREFIX/bin/praenora" modules check "$MODULE/build/last-value-estimator/last-value-estimator.pmm.json"
```

`CMAKE_PREFIX_PATH` also needs the prefixes of nlohmann/json and GoogleTest when CMake does not find
them by itself (it found Homebrew's here). The build writes
`build/last-value-estimator/last-value-estimator.so`, its manifest and a copy of the vectors. The
check ends with `17 checks: 16 passed, 0 failed, 1 skipped` (the module has no `self_test`).

The module can now replace the example estimator. A copy of the example configuration binds the
`estimate` step to it; the installed tool finds the example predictor in its installation's module
directory and the new module in its build directory:

```bash
WF="${TMPDIR:-/tmp}/last-value-workflow"
mkdir -p "$WF/data"
cp examples/workflows/estimate-predict/data/observations.csv "$WF/data/"
sed -e 's/name: example-estimator/name: last-value-estimator/' \
    -e 's/parameters: { gain: 0.6 }/parameters: {}/' \
    examples/workflows/estimate-predict/workflow.yaml > "$WF/workflow.yaml"
"$PREFIX/bin/praenora" run "$WF/workflow.yaml" --module-path "$MODULE/build" --ticks 3
```

## ABI rules

The ABI is specified in [specs/module-abi.md](specs/module-abi.md); the C++ adapter follows these
rules for you, and a module written in C follows them itself.

**Entry point and table.** The library exports `praenora_module_get_api(uint32_t abi_major)`. For
major 0 it returns a pointer to a static `praenora_module_api_v0` whose header says ABI 0.0, its
`struct_size` and `reserved` 0, with the required functions `describe`, `create`, `initialize`,
`invoke`, `finalize` and `destroy` set; `diagnostics` and `self_test` are optional (NULL). For any
other major it returns NULL. Both the entry point and `describe` must be thread-safe and free of
side effects.

**Lifecycle.** For each step, the runtime calls `create` with the create document (step,
capability, module, the validated parameters, defaults filled in, and the step's directories:
[Files a module reads and writes](#files-a-module-reads-and-writes)), then `initialize` with the
initialize document (run fingerprint, the step's seed, the time base), `invoke` once per tick with
the invocation document (tick, logical time, the inputs as envelopes; absent optional inputs left
out), `finalize` once at the end if `initialize` succeeded, and `destroy` exactly once for every
instance `create` returned. A result document is `{"outputs": {"<port>": {"data": ...}},
"diagnostics": {...}}`: the runtime builds the envelopes, so a module returns only the data of each
output port. Every required output must be present, and only declared ports may appear
([specs/protocol.md](specs/protocol.md#module-abi-documents)).

**Ownership.** Inputs (`praenora_bytes`, the host API pointer) belong to the runtime: copy what you
keep beyond the call (the host API stays valid until `destroy` returns). Outputs go through sinks:
call `sink->write` as often as needed; the runtime copies the bytes before `write` returns, so your
buffers stay yours. A sink is valid only during its call. An instance is allocated by `create` and
freed by `destroy` with your own allocator. Nothing else crosses: no `malloc`/`free` pairs across
the boundary, no `FILE*`, no C++ objects, no exceptions, no `longjmp`. A result may be at most
256 MiB; beyond that the sink refuses the write with `PRAENORA_STATUS_RESOURCE_EXHAUSTED`, which the
module should return.

**Threading.** The runtime makes every call for one instance, from `create` to `destroy`, on one
thread of its own (`praenora:<step>`), never two at once. When the manifest's
`features.concurrency` is `"module"` (the default), different instances of a library are never
called concurrently anywhere in the process: two workflows that run at the same time and use your
library take turns calling it, and so do the contract checks. `"instance"` declares instances
independent; only `self_test` then waits for the other calls. While a call into your library that
became unresponsive may still be running, the runtime makes no call that would have to wait for it
(with `"module"`, no call into the library at all) and does not load the library for such calls
([specs/threading-and-ownership.md](specs/threading-and-ownership.md#concurrency-across-instances)).
Global state of a `"module"` library is still shared by the runs of a process, so keep results
independent of it, or expect them to depend on the order of the runs' calls. The host callbacks
(`log`, `log_enabled`, `cancel_requested`, `get_service`) are thread-safe and may be called from
any thread of the module while the instance exists. A module that starts threads must join them
before `destroy` returns.

**Deadlines and cancellation.** Each call has a deadline (`invoke` 300 s and other calls 60 s by
default, set by the configuration). When it passes, `cancel_requested()` returns nonzero for that
call: a module with long loops should poll it and return `PRAENORA_STATUS_CANCELLED` soon. A call
that still has not returned after the cancellation grace makes the instance unresponsive: the
runtime abandons it, never destroys it and keeps its library loaded, and an unresponsive `create`,
`initialize` or `invoke` fails the run, while an unresponsive `finalize` or `destroy` is its step's
last error (`MODULE_UNRESPONSIVE`, naming the call in `details.phase`). The time a call waits for
its turn at the library is not part of its deadline.

**Errors.** A failing call returns a status: a general code from 1 to 99 (`PRAENORA_STATUS_*`, 1 to
12 defined) or a code of the module's own from `PRAENORA_STATUS_MODULE_BASE` (10000) up, never one
from 100 to 9999. It should write an error document to its error sink:
`{"code": <int>, "message": "<text>", "details": {...}}`. The runtime reports the failure as
`STEP_FAILED` (or `STEP_TIMEOUT`, `OUTPUT_INVALID`) with the module's document as its `cause`.

| Status | Use it for |
|---|---|
| `PRAENORA_STATUS_INVALID_ARGUMENT` (2) | A document the module cannot read (the contract checks send `{` and expect an error). |
| `PRAENORA_STATUS_UNSUPPORTED` (5) | A capability, parameter or host feature the module does not support. |
| `PRAENORA_STATUS_RESOURCE_EXHAUSTED` (6) | Out of memory, or a sink that refused a write. |
| `PRAENORA_STATUS_CANCELLED` (7) | A call that stopped because `cancel_requested()` said so. |
| `PRAENORA_STATUS_FAILED` (11) | A computation that failed. |
| `PRAENORA_STATUS_DATA_INVALID` (12) | Input data with the wrong form or values. |

**Host API.** `log(level, message)` writes to the step's logger (`module.<step>`), which adds the
step, module, tick and run fingerprint; `log_enabled(level)` saves formatting messages nobody reads.
`get_service(name, major)` returns a runtime service's function table, or NULL: only the services
of service providers that the manifest declares ([Requiring services](#requiring-services)), and
the runtime's built-in ones, of which this version has no production one (and which a module host
does not offer). Read `host->struct_size` before using a callback added in a later ABI minor
version.

## The C++ adapter

`praenora/sdk/module.hpp` implements the table for a C++ class. Derive from
`praenora::sdk::Module`, give the class a constructor taking `const praenora::sdk::CreateContext&`,
and expand `PRAENORA_SDK_DEFINE_MODULE(ClassName)` once in the library, at namespace scope.

| Name | What it is |
|---|---|
| `Module` | The base class: `invoke(std::string_view invocation_json)` returns the result document (required); `initialize(const InitializeContext&)`, `finalize()` and `diagnostics()` have defaults. The constructor is `create`, the destructor `destroy`. |
| `CreateContext` | `host` (valid until the instance is destroyed) and `create_json` (valid during the constructor), the create document with the parameters and the step's directories. |
| `InitializeContext` | `initialize_json`, which holds the run fingerprint, the step's seed and the time base. |
| `Host` | `log()`, `log_enabled()`, `cancel_requested()` and `service()`; each checks the host's `struct_size` first. `api()` gives the host API itself, for service functions that take it. |
| `LogLevel` | `trace`, `debug`, `info`, `warn`, `error`, `critical`. |
| `Error` | `Error(code, message, details_json = "{}")`: throw it to fail a call with a status of your choice. |
| `PRAENORA_SDK_DEFINE_MODULE(ClassName)` | The exported entry point and the static table. |
| `PRAENORA_SDK_DEFINE_MODULE_GETTER(ClassName, getter)` | A getter for the table without an exported entry point, for in-process tests. |

- Every exception is caught at the boundary: `sdk::Error` becomes its code (or `INTERNAL` for a code
  outside 1 to 99 and below 10000), `std::bad_alloc` becomes `RESOURCE_EXHAUSTED`, and anything else
  `INTERNAL` with `what()` as the message. The adapter writes the error document, except for
  `diagnostics()`, which has no error sink: there the status is all that the host receives, and the
  runtime leaves the diagnostics out of the failure's details.
- `describe()` reports `PRAENORA_MODULE_NAME`, `PRAENORA_MODULE_VERSION` and
  `PRAENORA_MODULE_CAPABILITIES`, which `praenora_add_module()` defines from its arguments, and the
  SDK's ABI version (`abi.h`), `PRAENORA_SDK_VERSION_STRING` and `PRAENORA_PMP_VERSION_STRING`, the
  versions `praenora_add_module()` writes into the manifest, so the library and its manifest cannot
  disagree.
- The adapter parses no JSON: parse the create and initialize documents yourself for the parameters
  and the seed ([specs/protocol.md](specs/protocol.md#create-document)).
- Outputs are written to the sinks in pieces of 4096 bytes; a refused write ends the call with the
  sink's status.

A module may also implement the table in C. The fixture module `fx-minimal-c` is a complete C99
module: its table and entry point are in
[`fx-minimal-c/fx_minimal_c.c`](../tests/fixtures/modules/fx-minimal-c/fx_minimal_c.c) and its
functions in [`common/c_fixture.c`](../tests/fixtures/modules/common/c_fixture.c), both under
`tests/fixtures/modules/`. `PRAENORA_MODULE_IMPLEMENTATION`, which `praenora_add_module()` defines,
makes `abi.h` declare the entry point. Its `describe()` reports `PRAENORA_MODULE_NAME`,
`PRAENORA_MODULE_VERSION` and `PRAENORA_MODULE_CAPABILITIES`, ABI 0.0, and
`PRAENORA_SDK_VERSION_STRING` and `PRAENORA_PMP_VERSION_STRING` (`praenora/sdk/version.h`) as its
`sdk_version` and `pmp_version`, as
[`common/c_fixture.h`](../tests/fixtures/modules/common/c_fixture.h) does. `praenora_add_module()`
writes the ABI, SDK and PMP versions of the SDK it builds with into the manifest, and `describe()`
must report the same ones: when a later SDK raises the ABI minor (`PRAENORA_ABI_MINOR`), a C module
that writes its ABI version by hand must be updated, or it is refused when it is loaded. Update the
`abi_minor` of its table's header with it (the C fixtures write `0u`; `PRAENORA_ABI_MINOR` keeps it
current): the host does not compare it, so nothing refuses a stale one.

## Files a module reads and writes

The create document gives each step three directories in `directories`, each an absolute,
lexically normal UTF-8 path ([specs/protocol.md](specs/protocol.md#create-document)):

| Member | What it is |
|---|---|
| `base` | The directory against which the module resolves the relative paths in its parameters: in a run, the configuration file's directory, against which the runtime resolves the configuration's own relative paths ([configuration.md](configuration.md#paths)); in the contract checks, the directory of the test vectors file, or the manifest's without one. The runtime never reads parameters as paths. |
| `work` | The step's own work directory, `<work_root>/<step>`, which exists when the instance is created. The module may write anything below it, and should write nowhere else: under the restricted sandbox profile it can write only there and in its module host's temporary directory ([In a module host](#in-a-module-host)). The runtime does not empty it. |
| `work_root` | The directory that holds every step's work directory: `work/` in the run's output directory, kept after the run, or, without an output directory, a private temporary directory, removed once the run has ended. The contract checks use a private temporary directory too, removed when they end ([Contract checks](#contract-checks)). In a run with `model-files` inputs it also holds `inputs/`, the copies of the files of those inputs, which the `href`s of their model sets name ([configuration.md](configuration.md#model-files)): read them, and do not write them. |

A module that hands a file to a later step writes it below its own work directory and names it in
its output's data by an `href` relative to the work root, `<step>/<file>`: `a/session.rr` is the
file `session.rr` that step `a` wrote. The receiving module reads `<work_root>/<href>`. An absolute
path would make the outputs of two otherwise identical runs into different output directories
differ; a relative `href` keeps them, and the trace, the same bytes. The runtime never resolves an
`href`, and every step can read what another wrote.

The `href` of a model, in a `pmp.model-set` or a `pmp.candidate-set`, takes one of two forms
([protocol.md](specs/protocol.md#documents-and-schemas),
[ADR-0052](adr/ADR-0052-model-hrefs-and-model-files.md)): such a path relative to the work root,
in UTF-8 and not percent-encoded (`a/model 1.xml` names the file `model 1.xml`), or a `data:` URI
that holds the model itself, in base64 (`data:;base64,PHNibWwvPg==`) or as text with percent
escapes (`data:,model%20m`). A `data:` URI suits small models and test vectors, a file the others.
The runtime refuses an `href` of another form where it validates message data. An `href` never
names a remote resource: neither the runtime nor the SDK's helpers fetch one, and a module that
needs a published model is given it as a file ([open-questions.md](open-questions.md), OQ-34).
Beside the `href` is its `sha256`, the SHA-256 in lower-case hex of the bytes the `href` yields
(for a `data:` URI, the decoded bytes). The writer computes it over the bytes it wrote; a module
that reads the `href` computes it over the bytes it obtained and compares the two before it uses
them, and fails the call with `PRAENORA_STATUS_DATA_INVALID` when they differ. A module that only
passes an `href` on, as a curating step that keeps a candidate does, need not read it.

The run fingerprint covers a parameter as a value, not the file it names: a run that reads a file
named by its parameters has the same fingerprint when the file's content changes. Data whose every
byte must count is a workflow input, which the runtime reads, checks and hashes
([specs/reproducibility.md](specs/reproducibility.md#run-fingerprint)).

The C++ adapter parses no JSON; a module reads the directories from `context.create_json`, here
with nlohmann/json, as UTF-8 paths (`std::filesystem::u8path()` reads them as UTF-8 on every
platform):

```cpp
#include <praenora/sdk/module.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace fs = std::filesystem;

struct Directories {
    fs::path base, work, work_root;
};

Directories directories_of(const praenora::sdk::CreateContext& context) {
    const auto create =
        nlohmann::json::parse(context.create_json.begin(), context.create_json.end());
    const auto& directories = create.at("directories");
    const auto path = [&](const char* name) {
        return fs::u8path(directories.at(name).get<std::string>());
    };
    return {path("base"), path("work"), path("work_root")};
}
```

With them, `base / fs::u8path(text)` resolves a path from the parameters as the runtime resolves
the configuration's own ([configuration.md](configuration.md#paths)): an absolute `text` replaces
`base`, and on Windows a `text` such as `/data` that names no drive takes `base`'s drive.
`fs::u8path()` reads `/` as a separator on every platform and `\` only on Windows, so a
configuration's parameters are best written with `/`. A file the step writes is
`work / "session.rr"`, with `href` `"<step>/session.rr"`.

`praenora/sdk/href.hpp` (header-only, C++17 standard library only) reads what the `href` of a model
names in one call. `praenora::sdk::read_href(href, sha256, work_root)` checks the form of the
`href` and of the `sha256`, decodes the `data:` URI or reads the file `<work_root>/<href>` whole,
and returns the bytes, in a `std::string`, once their SHA-256 is `sha256`. It throws
`praenora::sdk::Error`, which the adapter turns into the call's status: `INVALID_ARGUMENT` for an
`href` of neither form or a `sha256` that is not 64 lower-case hexadecimal digits, `DATA_INVALID`
for a `data:` URI that does not decode or bytes of another digest, `RESOURCE_EXHAUSTED` for more
bytes than its limit (64 MiB, `praenora::sdk::href_max_bytes`, or its fourth argument),
`NOT_FOUND` for no such file and `IO_ERROR` for one that is not a regular file or cannot be read.
It follows symbolic links: it checks the form of the path, not where the path leads.
`praenora::sdk::sha256_hex(bytes)` gives the digest of a model the step writes. A Python module
has the same helper, `praenora.sdk.read_href` ([Modules in Python](#modules-in-python)), and
`hashlib.sha256(data).hexdigest()` gives the digest.

```cpp
#include <praenora/sdk/href.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

// The models of a pmp.model-set input, invocation.at("inputs").at(<port>).at("data"), each
// checked against its sha256.
std::vector<std::string> models_of(const nlohmann::json& model_set,
                                   const std::filesystem::path& work_root) {
    std::vector<std::string> models;
    for (const auto& model : model_set.at("models")) {
        models.push_back(praenora::sdk::read_href(model.at("href").get<std::string>(),
                                                  model.at("sha256").get<std::string>(),
                                                  work_root));
    }
    return models;
}
```

## The manifest

`praenora_add_module()` generates the manifest beside the library, from a template or, without
one, with the required fields and a parameter schema that accepts any object. A template is a JSON
file in which `@...@` variables stand for what the build knows, such as `@PRAENORA_MODULE_NAME@`;
the variables are listed in [specs/manifest.md](specs/manifest.md#generating-manifests).

Besides the variables, a template sets what only the module knows:

- `module.summary`, `authors`, `repository` and extension fields `x-...`.
- `parameters_schema`: a JSON Schema for the step's `parameters`, draft-07 (the default) or 2020-12
  (declare `"$schema": "https://json-schema.org/draft/2020-12/schema"`). Draft-07 ignores keywords
  beside a `$ref`, a `default` among them; `praenora check module` notes it. The runtime validates the
  configuration's parameters against it (`PARAMETERS_INVALID`) and fills in its `default`s before
  `create`. Give every parameter a default where one makes sense: the contract checks use the
  defaults when no test vectors are given.
- `features`: `concurrency` (`"module"` or `"instance"`), `diagnostics` (whether a failure's details
  include the instance's `diagnostics()`), `self_test` (whether the contract checks require a
  `self_test` function) and `cancellation` (informational).
- `tests.vectors`: the test vectors' file name, relative to the manifest.
- `library.sha256`: an optional pin of the library's digest, checked before loading; and
  `library.dependency_paths`: directories, relative to the manifest, where the module's own DLLs
  live (honored on Windows only; on Linux and macOS use an RPATH of `$ORIGIN` or `@loader_path`).
- `"requires": @PRAENORA_MODULE_REQUIRES_JSON@`, when the module declares services
  ([Requiring services](#requiring-services)); without a template the manifest gets it by itself.

The template must not contain `$<` otherwise: the result is evaluated for generator expressions.
Every field and rule is in [specs/manifest.md](specs/manifest.md), and
`praenora validate --document <manifest>` checks a manifest against its schema.

## `praenora_add_module()`

```cmake
praenora_add_module(<target>
    NAME <name> VERSION <semver> CAPABILITIES <id@version>... SOURCES <source>...
    [REQUIRES_SERVICES <name>@<major>.<minor>...] [OPTIONAL_SERVICES <name>@<major>.<minor>...]
    [MANIFEST_TEMPLATE <file>] [TEST_VECTORS <file>] [OUTPUT_DIRECTORY <dir>]
    [INSTALL_DESTINATION <dir> [INSTALL_COMPONENT <component>] [INSTALL_EXCLUDE_FROM_ALL]]
    [LINK_LIBRARIES <library>...])
```

| Argument | Meaning |
|---|---|
| `NAME` | The module name: lower-case words of letters, digits and `-`, separated by dots. It is also the library's file name, without a `lib` prefix. |
| `VERSION` | The module's semantic version. |
| `CAPABILITIES` | Each implemented capability as `<id>@<version>`, as the catalog names it. |
| `SOURCES` | The sources. |
| `REQUIRES_SERVICES`, `OPTIONAL_SERVICES` | The runtime services the module requires, and those it can use when they are there, each as `<name>@<major>.<minor>` with the lowest minor it accepts ([Requiring services](#requiring-services)). |
| `MANIFEST_TEMPLATE` | The manifest template, relative to the current source directory. |
| `TEST_VECTORS` | A test vectors file, copied beside the manifest at build time. |
| `OUTPUT_DIRECTORY` | Where the library and manifest go (default `<current binary dir>/<name>`), and on Windows the import library and export file the linker writes beside them; multi-configuration generators get a directory per configuration. |
| `INSTALL_DESTINATION` | Install the library, the manifest and the vectors together into this directory; `<libdir>/praenora/modules/<name>` inside an installation's prefix is where the runtime looks by itself. |
| `INSTALL_COMPONENT`, `INSTALL_EXCLUDE_FROM_ALL` | Put the installed files in a component, and leave them out of a full installation. |
| `LINK_LIBRARIES` | More libraries to link privately, such as a JSON library. |

The manifest it writes has format 0.2.0, which a runtime 0.2 or later reads. The target is always an
`add_library(MODULE)` target, whatever `BUILD_SHARED_LIBS` says, compiled with hidden symbol
visibility so that only the entry point is exported, and linked to `Praenora::ModuleSDK`. The target
properties `PRAENORA_MODULE_DIR`, `PRAENORA_MODULE_MANIFEST` and `PRAENORA_MODULE_TEST_VECTORS_PATH`
give the output directory, the manifest and the copied vectors for rules of your own. With a
multi-config generator, such as Visual Studio's, they hold `$<CONFIG>`, which
`$<TARGET_PROPERTY>` leaves as it is in a property of its own: read them with
`$<GENEX_EVAL:$<TARGET_PROPERTY:<target>,PRAENORA_MODULE_MANIFEST>>`, in `add_test()` or a
target's compile definitions, for example. The helper's reference is the comment at the top of
[`cmake/PraenoraModule.cmake`](../cmake/PraenoraModule.cmake).

## Requiring services

Some services come with a heavy engine, a simulation engine for example, that a module should not
link itself. The runtime offers them through service providers, separately built libraries shipped
with it, which it loads only when a run needs them
([specs/runtime-services.md](specs/runtime-services.md)). A module that uses such a service declares
it, and gets it only then:

```cmake
praenora_add_module(simulating_module
    NAME simulating-module VERSION 0.1.0 CAPABILITIES example.estimate@0.1.0
    SOURCES src/module.cpp
    REQUIRES_SERVICES praenora.simulation@0.0)
```

- `REQUIRES_SERVICES` lists the services the module cannot work without, `OPTIONAL_SERVICES` those
  it uses when the run has them. Each is `<name>@<major>.<minor>`: its name, the major version whose
  table the module uses, and the lowest minor it needs (a later minor only appends to the table). A
  name and major appears once in both lists together.
- `praenora_add_module()` writes them into the manifest's `requires.services`; a template takes them
  with `"requires": @PRAENORA_MODULE_REQUIRES_JSON@`.
- Validation resolves each one to a usable provider on the provider search paths (`--provider-path`
  or `RuntimeOptions::provider_paths`, then `PRAENORA_PROVIDER_PATH`, then the installation's
  `lib/praenora/providers`; `praenora providers list` shows what is found there). A required service
  that does not resolve fails validation with `SERVICE_UNAVAILABLE`, located at
  `/requires/services/<i>` of the manifest, whose details list the searched paths and every provider
  that came close and why it does not serve. An optional one that does not resolve is simply not
  there.
- A run loads and starts the providers before the module that uses them is loaded. The module then
  asks for each service with `get_service(name, major)` (`host.service(name, major)` in the C++
  adapter), usually once, in `create`, and keeps the table: tables live until the process ends. It
  gets the table of every declared service that resolved, NULL for an optional one that did not,
  and NULL for any provider service it did not declare. Check for NULL, and that the table's
  `header.struct_size` covers the fields you use. A traced run (`--trace`) lists the lookups each
  call made, and whether they got a table, in its message trace
  ([specs/observability.md](specs/observability.md#message-trace)).
- The run record names each service with its provider and engine, so the run fingerprint changes
  when the engine does ([specs/reproducibility.md](specs/reproducibility.md)).
- A step that runs in a module host (isolation mode `process`,
  [specs/process-isolation.md](specs/process-isolation.md#service-providers)) has the providers of
  its module's services loaded and started in that process, before its library. Nothing changes
  for the module: it asks for the same services and gets the same tables, its lookups are traced
  the same way, and the services give the same results. The one difference a module can meet is
  that the runtime's built-in services (test services such as `test.gate`, which tests register)
  are not offered there; a module should use only the services its manifest declares.
- `praenora modules check` resolves the services and loads their providers as part of its
  `library.load` check, and serves them to the module as a run does; test vectors can then exercise
  the module with the real service.
- A service's own specification says what its table does, which objects it hands out and who frees
  them, and which threads may use them.

## Using the simulation service

The simulation service `praenora.simulation@0` simulates a model with an engine that a service
provider brings, for example an SBML model with libRoadRunner; its normative specification is
[specs/simulation-service.md](specs/simulation-service.md), and its table is declared in
`praenora/sdk/simulation.h`. Require it with `REQUIRES_SERVICES praenora.simulation@0.0` (above),
then use it in three steps: a **session** opens a model; a module that runs the model many times
**prepares** a **plan** and runs it with numbers; a module with an integrator of its own opens a
**kernel**, the compiled model's C functions.

```cpp
#include <praenora/sdk/module.hpp>
#include <praenora/sdk/simulation.h>

namespace sdk = praenora::sdk;

// A sink that keeps what the service writes.
struct Text {
    std::string text;
    praenora_sink sink{this, [](void* self, const char* data, std::size_t size) -> praenora_status {
        if (data == nullptr && size != 0) {
            return PRAENORA_STATUS_INVALID_ARGUMENT;
        }
        try { // no exception may reach the provider
            static_cast<Text*>(self)->text.append(data == nullptr ? "" : data, size);
            return PRAENORA_STATUS_OK;
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
    }};
};

// In the constructor (create): the table, once.
table_ = static_cast<const praenora_simulation_v0*>(
    host_.service(PRAENORA_SIMULATION_SERVICE, PRAENORA_SIMULATION_SERVICE_MAJOR));
if (table_ == nullptr || table_->header.abi_major != PRAENORA_SIMULATION_SERVICE_MAJOR ||
    table_->header.reserved != 0 || table_->header.struct_size < PRAENORA_SIMULATION_V0_BASE_SIZE) {
    throw sdk::Error(PRAENORA_STATUS_UNSUPPORTED, "no usable praenora.simulation@0");
}

// In initialize: open the model and prepare a plan; the plan outlives the session.
Text info, error;
praenora_simulation_session* session = nullptr;
praenora_status status = table_->open_session(table_->context, host_.api(), model, options,
                                              &session, &error.sink);
if (status != PRAENORA_STATUS_OK) throw sdk::Error(status, "open_session failed", error.text);
status = table_->prepare(session, host_.api(), plan_json, &plan_, &info.sink, &error.sink);
table_->close_session(session);
if (status != PRAENORA_STATUS_OK) throw sdk::Error(status, "prepare failed", error.text);

// In invoke: one run with this tick's numbers (inputs: the plan's parameters, then its initial
// conditions); out has rows * columns values, as info says.
std::int32_t outcome = PRAENORA_SIMULATION_RUN_OK;
Text failure;
status = table_->run(plan_, host_.api(), values.data(), values.size(), out.data(), out.size(),
                     &outcome, &failure.sink, &error.sink);

// In the destructor (destroy): close what is still open.
table_->close_plan(plan_);
```

The fixture module `simulating-module`
([`simulating_module.cpp`](../tests/fixtures/modules/simulating-module/simulating_module.cpp)) is a
complete module that does this, kernel included, and ships test vectors that run it.

- **Sessions.** `open_session(context, host, model, options, &session, error)` takes the model's
  text (never a path) and `{"format": "<model format>"}`; `describe()` lists the formats and solver
  methods the provider offers and its engine. Opening may compile the model, which takes time:
  open sessions and prepare plans in `create` or `initialize`, not in `invoke`.
  `describe_model` lists the model's `states`, `parameters` and `quantities`.
- **SBML models.** The provider `roadrunner` (built with `PRAENORA_WITH_ROADRUNNER`) offers the
  format `sbml`: the text of an SBML document of Level 1, 2 or 3. It refuses document type
  declarations, Level 3 documents that require a package or declare `comp`, and models
  libRoadRunner cannot simulate; which SBML elements become states, parameters and quantities, and
  how its one method, `cvode`, maps the solver settings, is in
  [specs/simulation-service.md](specs/simulation-service.md#the-roadrunner-provider).
- **One time course.** `simulate(session, host, request, result, error)` takes a JSON request with
  the field names of `ode-uq-spec`'s simulation configuration (`time_domain`,
  `initial_conditions`, `parameter_values`, `solver`, `output`) and writes
  `{"ok": true, "columns", "rows", "solver"}`. Every run starts from the model's original state.
  Fields the service does not know are `INVALID_ARGUMENT` and features it does not map
  `UNSUPPORTED`, with a JSON pointer in the error document's `details`; nothing is ignored.
- **Many runs.** `prepare` fixes the time domain, solver, output and which parameters and initial
  conditions are inputs, and writes the plan's `inputs`, `columns` and `rows`. `run` takes one set
  of input values and fills `out` (`rows * columns` doubles, row-major); `run_batch` takes
  `set_count` sets and fills `set_count` outputs and outcomes, in order. The counts must match
  exactly. The numbers are those `simulate` would give for the same settings.
- **Numerical failures are data.** A run that diverges, hits `max_steps` or produces a value that
  is not finite does not fail the call: the status is OK, the outcome is
  `PRAENORA_SIMULATION_RUN_FAILED`, the run's output is NaN, and `run` writes the failure document
  (`details.reason` `integrator`, `step_limit` or `nonfinite`) to `failure_json` (which may be
  NULL). A module fitting many parameter sets can treat such sets as data.
- **Parameters and events.** Parameter values you set (`parameter_values`, a plan's parameter
  inputs, `set_parameters`) take effect as the model's initial values: initial values defined from
  parameters follow them, and initial conditions you set then replace state values. Level A applies
  the model's events; `describe_model` says whether a model has any.
- **Kernels.** For an integrator of your own, `open_kernel(session, host, {"parameters": [...],
  "quantities": [...]}, &kernel, error)`: set `kernel.struct_size = sizeof kernel` first. Then
  `kernel.rhs(kernel.model, t, y, dydt)`, `set_parameters`, `initial_state` and `quantities` work
  on the compiled model, in the orders you chose, without logging or polling; their results depend
  only on their arguments and the parameters you set. A kernel is the continuous right-hand side
  only, so a model with events has none (`UNSUPPORTED`, `details.reason` `"events"`). Close it with
  `close_kernel(&kernel)`.
- **Lifetime.** You close every session, plan and kernel exactly once, before your `destroy`
  returns. Plans and kernels keep the compiled model alive on their own, so a session can be closed
  as soon as its plans and kernels exist.
- **Threads.** A session or plan serves one call at a time; a call on one that is busy returns
  `INVALID_STATE`. Different sessions, plans and kernels can be used at the same time from threads
  of your own (joined before `destroy` returns); call a kernel's functions from one thread at a
  time.
- **Host, cancellation and logging.** Pass your host API (`host.api()` in the C++ adapter) to every
  call that takes one: the service logs through it, with your step's attributes, and returns
  `CANCELLED` when your call's deadline passes or a stop is requested; return then, too.
- **Reproducibility.** The run record names the provider and its engine, so the fingerprint changes
  with the engine. Record the `solver` settings the service reports with your results, and derive a
  stochastic method's `seed` from your step's seed.
- **Testing.** In this repository, the fixture provider `test-simulation` offers the service for
  the toy model format `test-decay`, without an engine: `praenora modules check
  <manifest> --provider-path <build>/test-providers/test-simulation` (with `--catalog-path` for
  capabilities outside the built-in catalog) runs a module's vectors against it.

## Using the model conversion service

The model conversion service `praenora.model-conversion@0` translates a model source from one
format to another with an engine that a service provider brings, for example an Antimony model to
SBML; its normative specification is
[specs/model-conversion-service.md](specs/model-conversion-service.md), and its table is declared in
`praenora/sdk/model_conversion.h`. Require it in the manifest, and look it up once, as any service
([Requiring services](#requiring-services)):

```cmake
praenora_add_module(converting_module
    NAME converting-module VERSION 0.1.0 CAPABILITIES example.estimate@0.1.0
    SOURCES src/module.c
    REQUIRES_SERVICES praenora.model-conversion@0.0
    OPTIONAL_SERVICES praenora.simulation@0.0)
```

A module that converts a model and then simulates it, as here, requires the conversion service and
can use the simulation service, or requires both. The table has two functions, `describe` and
`convert`, and hands out no objects. In C:

```c
#include <praenora/sdk/model_conversion.h>

#include <stdlib.h>
#include <string.h>

/* A sink that keeps what the service writes, in memory of its own. */
typedef struct text {
    char* data;
    size_t size;
} text;

static praenora_status PRAENORA_CALL text_write(void* context, const char* data, size_t size) {
    text* out = (text*)context;
    char* grown = realloc(out->data, out->size + size + 1);
    if (grown == NULL) {
        return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
    }
    if (size != 0) {
        memcpy(grown + out->size, data, size);
    }
    out->data = grown;
    out->size += size;
    out->data[out->size] = '\0';
    return PRAENORA_STATUS_OK;
}

/* In create: the table, once. */
const praenora_model_conversion_v0* conversion =
    (const praenora_model_conversion_v0*)host->get_service(
        host->context, PRAENORA_MODEL_CONVERSION_SERVICE, 25,
        PRAENORA_MODEL_CONVERSION_SERVICE_MAJOR);
if (conversion == NULL || conversion->header.abi_major != PRAENORA_MODEL_CONVERSION_SERVICE_MAJOR ||
    conversion->header.reserved != 0 ||
    conversion->header.struct_size < PRAENORA_MODEL_CONVERSION_V0_BASE_SIZE) {
    return PRAENORA_STATUS_UNSUPPORTED; /* no usable praenora.model-conversion@0 */
}

/* In initialize: translate the Antimony source `model` (model_size bytes) to SBML. */
static const char options[] = "{\"from\":\"antimony\",\"to\":\"sbml\"}";
const praenora_bytes options_json = {options, sizeof options - 1};
const praenora_bytes source = {model, model_size};
text sbml = {NULL, 0}, report = {NULL, 0}, error = {NULL, 0};
praenora_sink sbml_sink = {&sbml, text_write};
praenora_sink report_sink = {&report, text_write};
praenora_sink error_sink = {&error, text_write};
const praenora_status status = conversion->convert(conversion->context, host, options_json, source,
                                                   &sbml_sink, &report_sink, &error_sink);
/* OK: sbml holds the SBML text, report {"from", "to", "module", "warnings"}. Otherwise error holds
   the error document; free all three buffers when done. */
```

- **Options.** `{"from": <format>, "to": <format>}`, and optionally `"module": <name>` to translate
  a module other than the source's main one. `describe` lists the pairs of formats the provider
  converts, and its engine.
- **Sources.** The source is the model's text, never a path: UTF-8, without NUL bytes, at most
  16 MiB. A source that is empty or only white space is refused in every format (`DATA_INVALID`,
  `details.rule` `"empty"`), and so is a source that one of the provider's rules refuses, for
  example an Antimony `import`, which would read another file: `details.rule` names the rule. A
  source the engine cannot read is `DATA_INVALID` with `details.engine_error`, and a module the
  source does not have is `NOT_FOUND`.
- **Threads and cancellation.** `convert` may be called from any thread; a provider whose engine
  has process-wide state serializes conversions, so a call may wait for others. Pass your host API:
  the wait returns `CANCELLED` when your call's deadline passes or a stop is requested. Convert in
  `create` or `initialize`, not in `invoke`.
- **Antimony and SBML.** The provider `antimony` (built with `PRAENORA_WITH_ANTIMONY`) converts
  the format `antimony`, Antimony text, to `sbml` and back with libAntimony: SBML Level 3 Version 2,
  flattened, of the source's main module or of the module the options name, and Antimony with its
  function definitions kept. It refuses an Antimony source that imports another file or leaves a
  comment, a string or a block open, Antimony text that is an XML document, and SBML that holds a
  document type declaration, declares `comp` or, at Level 3, requires a package; the details are in
  [specs/model-conversion-service.md](specs/model-conversion-service.md#the-antimony-provider).
  An Antimony source that asks for a layout (`model.layout = on`, positions, colors) is refused
  with `UNSUPPORTED` and `details.reason` `"layout"`, because the layout libAntimony makes depends
  on the clock. Such a request, and SBML that holds a layout, reseed the C library's `rand()` for
  the whole process: a module that needs random numbers uses a generator of its own, seeded from
  its step's seed.
- **Simulating what you converted.** Open a session of the simulation service with the converted
  text and `{"format": <to>}` ([Using the simulation service](#using-the-simulation-service)).
- **Reproducibility.** The run record names the provider and its engine, so the fingerprint changes
  with the engine; record the report, or a digest of the converted text, with your results.
- **Testing.** In this repository, the fixture provider `test-conversion` offers the service for
  two toy formats, `test-decay` and `test-decay-text`, without an engine, and the fixture module
  `converting-module`
  ([`converting_module.cpp`](../tests/fixtures/modules/converting-module/converting_module.cpp))
  converts with it and simulates the result with `test-simulation`.

## Using the simulation core service

The simulation core service `praenora.sim-core@0` runs one simulation of a model, with its
verification, on an engine that a service provider brings: the module passes a whole request and
gets a whole result. Its normative specification is
[specs/sim-core-service.md](specs/sim-core-service.md), and its table is declared in
`praenora/sdk/sim_core.h`. Require it in the manifest, and look it up once, as any service
([Requiring services](#requiring-services)):

```cmake
praenora_add_module(sim_core_module
    NAME sim-core-module VERSION 0.1.0 CAPABILITIES example.estimate@0.1.0
    SOURCES src/module.c
    REQUIRES_SERVICES praenora.sim-core@0.0)
```

The table has two functions, `describe` and `simulate`, and hands out no objects. In C, with the
sink `text` of [Using the model conversion service](#using-the-model-conversion-service):

```c
#include <praenora/sdk/sim_core.h>

/* In create: the table, once. */
const praenora_sim_core_v0* sim_core =
    (const praenora_sim_core_v0*)host->get_service(
        host->context, PRAENORA_SIM_CORE_SERVICE, 17, PRAENORA_SIM_CORE_SERVICE_MAJOR);
if (sim_core == NULL || sim_core->header.abi_major != PRAENORA_SIM_CORE_SERVICE_MAJOR ||
    sim_core->header.reserved != 0 ||
    sim_core->header.struct_size < PRAENORA_SIM_CORE_V0_BASE_SIZE) {
    return PRAENORA_STATUS_UNSUPPORTED; /* no usable praenora.sim-core@0 */
}

/* Later: simulate the SBML model `model` (model_size bytes) for 600 time units, every 60, with
   the observable S1, which must not become negative. */
static const char request[] =
    "{\"model\":{\"kind\":\"sbml\"},\"duration\":600,\"interval\":60,"
    "\"observables\":[\"S1\"],\"bounds\":{\"S1\":[0,null]}}";
const praenora_bytes request_json = {request, sizeof request - 1};
const praenora_bytes model_bytes = {model, model_size};
text result = {NULL, 0}, error = {NULL, 0};
praenora_sink result_sink = {&result, text_write};
praenora_sink error_sink = {&error, text_write};
const praenora_status status = sim_core->simulate(sim_core->context, host, request_json,
                                                  model_bytes, &result_sink, &error_sink);
/* OK: result holds {"engine", "results", "settings", "verification"}. Otherwise error holds the
   error document; free both buffers when done. */
```

- **Request.** A strict JSON object in which only `model` is required: `duration` and `interval`
  (3600 and 60 by default), `observables`, `engine`, `parameters`, `verify`, `bounds`,
  `cross_engine` and `tolerance` take their defaults when left out. An unknown member is refused
  (`INVALID_ARGUMENT` with `details.pointer`), and no member takes `null`. The text of an `sbml` or
  `antimony` model is the call's `model` bytes, never a path; a `composite` or `curated` model is
  named by `model.id` (a curated one may name a `scenario`), with empty `model` bytes. `describe`
  lists the kinds and engines the provider offers and its default engine: take another engine from
  it, not from a list of your own.
- **Result.** `results` holds `time` and one array per observable, `null` where the engine gave no
  values and for each value that is not finite; `verification` says whether the engine ran, the
  values are finite and within their `bounds`, and a `cross_engine` agreed, and sums it up in
  `passed`; `settings` records what the run used. A check that fails is part of the result, not an
  error of the call, so read `verification.passed`. Name the observables you need: a provider may
  have none by default (`sim-core` has none for SBML and Antimony models), and then the result
  holds `time` alone.
- **Errors.** A model kind, an engine or a request member the provider does not offer is
  `UNSUPPORTED`; a model the engine refuses is `DATA_INVALID` with `details.engine_error`; a model's
  text that would make an engine read a file or an address (an SBML text that is not the document,
  an Antimony text that imports a file, an SBML document that uses comp) is `DATA_INVALID` with
  `details.reason` `"model"` and `details.rule`; a request
  over 1 MiB, a model over 8 MiB or a grid of more than 1,000,000 points is `RESOURCE_EXHAUSTED`;
  another engine for SBML models than the one that already ran in the process is `INVALID_STATE`,
  `details.reason` `"engine-clash"`.
- **Threads, time and isolation.** `simulate` may be called from any thread; a provider may run one
  simulation at a time, so a call may wait. It polls cancellation once, before the simulation, and a
  simulation in progress is not interrupted: give the step a timeout for its calls and run it in a
  module host (`isolation: process`, [In a module host](#in-a-module-host)), where a call past its
  deadline ends the module host. A step that needs another engine for SBML models than one that ran
  in its process, or runs beside the providers `roadrunner` or `antimony`, needs a module host.
  Windows has no module hosts in this version.
- **The provider `sim-core`** (built with `PRAENORA_WITH_PYTHON_ENVIRONMENT`) runs the Python
  environment's library inflect-sim-core in the process's interpreter. It offers the kinds `sbml`,
  `antimony` and, when the environment has their database, `curated`, but not `composite`; it
  translates `antimony` and `curated` models with the engine `tellurium`, so such a request with
  another engine is an engine clash; and it runs a `cross_engine` in a child process, which a module
  host with the restricted sandbox profile does not allow (the result then has a note and does not
  pass). Its details are in
  [specs/sim-core-service.md](specs/sim-core-service.md#the-provider-sim-core).
- **Reproducibility.** The run record names the provider and its engine object, which for
  `sim-core` names the library's version and commit, so the fingerprint changes with the library;
  record the result, or a digest of it, with your results.
- **Testing.** In this repository, the fixture provider `test-sim-core` offers the service without
  an engine: the kinds `sbml`, whose text it checks but does not interpret (each observable is a
  toy decay), and
  `composite` (`test.decay`, `test.blowup`), with the engines `test-exact` and `test-alternate`.
  The fixture module `sim-core-module`
  ([`sim_core_module.cpp`](../tests/fixtures/modules/sim-core-module/sim_core_module.cpp))
  simulates with it in `invoke`.

## Using the array store service

Messages are JSON, which suits documents and not arrays of millions of numbers. The array store
service `praenora.array-store@0` hands large arrays from step to step in Zarr v3 stores: a module
opens a store, reads its arrays into memory that is its own, works on them with the library it
likes, and publishes new arrays as another store. The message carries a short *store reference* that
names the store. Neither the module nor its build needs a Zarr library: a service provider brings
the engine. The normative specification is
[specs/array-store-service.md](specs/array-store-service.md), and the table is declared in
`praenora/sdk/array_store.h`. Require it in the manifest as any service
([Requiring services](#requiring-services)):

```cmake
find_package(Praenora 0.4 REQUIRED COMPONENTS ModuleSDK)
find_package(nlohmann_json 3.11 REQUIRED)
find_package(Eigen3 CONFIG REQUIRED)  # only for a module that uses eigen.hpp

praenora_add_module(anomaly
    NAME anomaly VERSION 0.1.0 CAPABILITIES example.anomaly@0.1.0 SOURCES src/module.cpp
    REQUIRES_SERVICES praenora.array-store@0.0
    LINK_LIBRARIES nlohmann_json::nlohmann_json Eigen3::Eigen)
```

A module in Python gives the same `REQUIRES_SERVICES` to
[`praenora_add_python_module()`](#praenora_add_python_module), and needs neither library.

A C++ module uses the classes of `praenora/sdk/array_store.hpp`, a Python module those of
`praenora.sdk`. The two modules below do the same: they read the array `concentration`, compute how
far each element is from its cell's mean over time, and publish the result.

In C++, with Eigen:

```cpp
#include <praenora/sdk/array_store.hpp>
#include <praenora/sdk/eigen.hpp>
#include <praenora/sdk/module.hpp>

#include <Eigen/Core>
#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace sdk = praenora::sdk;
using nlohmann::json;
using Field = Eigen::Array<double, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>;
using Row = Eigen::Array<double, 1, Eigen::Dynamic>;

class AnomalyModule final : public sdk::Module {
public:
    explicit AnomalyModule(const sdk::CreateContext& context) : stores_(context) {}

    std::string invoke(std::string_view invocation_json) override {
        const json invocation = json::parse(invocation_json);
        const json& input = invocation.at("inputs").at("in").at("data");

        // Zarr to Eigen: one copy, from the chunks into the buffer that `field` maps.
        const sdk::StoreReader source = stores_.open(input.at("store").dump());
        const sdk::ArrayBuffer buffer = source.read("concentration"); // [time, cell]
        const auto field = sdk::as_eigen<const double>(buffer.view());

        // Ordinary Eigen on that memory. Stores are row-major, so add up row by row.
        const auto times = static_cast<double>(field.rows());
        Row mean = Row::Zero(field.cols());
        for (Eigen::Index t = 0; t < field.rows(); ++t) {
            mean += field.row(t);
        }
        mean /= times;
        Row deviation = Row::Zero(field.cols());
        for (Eigen::Index t = 0; t < field.rows(); ++t) {
            deviation += (field.row(t) - mean).square();
        }
        deviation = (deviation / times).sqrt();
        const Field anomaly = (field.rowwise() - mean).rowwise() / deviation;

        // Eigen to Zarr: written from Eigen's own memory.
        const std::string name = "anomaly-" + std::to_string(invocation.at("tick").get<int>());
        sdk::StoreWriter result = stores_.create(name + ".zarr");
        result.write("mean", sdk::view_of(mean), {"cell"}, R"({"units":"mM"})");
        result.write("deviation", sdk::view_of(deviation), {"cell"}, R"({"units":"mM"})");
        result.write("anomaly", sdk::view_of(anomaly), {"time", "cell"});

        // {"href": "<step>/anomaly-0.zarr", "directory_sha256": "..."}: what the next step opens.
        json output;
        output["outputs"]["out"]["data"]["store"] = json::parse(result.commit());
        return output.dump();
    }

private:
    sdk::ArrayStores stores_; // this instance's session; nothing is shared between instances
};

PRAENORA_SDK_DEFINE_MODULE(AnomalyModule)
```

In Python, with numpy:

```python
from praenora import sdk

class Anomaly(sdk.Module):
    def __init__(self, context):
        super().__init__(context)
        service = context.host.get_service("praenora.array-store", 0)
        self.stores = service.session(context)  # this instance's session; nothing is shared

    def invoke(self, document):
        # Zarr to numpy: one copy, from the chunks into the memory of the numpy.ndarray.
        with self.stores.open(document["inputs"]["in"]["data"]["store"]) as source:
            field = source.read("concentration")          # [time, cell]

        # Ordinary numpy on that memory.
        mean = field.mean(axis=0)
        deviation = field.std(axis=0)
        anomaly = (field - mean) / deviation

        # numpy to Zarr: written from the memory of the arrays.
        with self.stores.create("anomaly-%d.zarr" % document["tick"]) as result:
            result.write("mean", mean, ("cell",), {"units": "mM"})
            result.write("deviation", deviation, ("cell",), {"units": "mM"})
            result.write("anomaly", anomaly, ("time", "cell"))
            reference = result.commit()

        # {"href": "<step>/anomaly-0.zarr", "directory_sha256": "..."}: what the next step opens.
        return {"outputs": {"out": {"data": {"store": reference}}}}
```

- **The message.** A store reference is an object that `commit` returns and `open` takes, both as
  they are. No message type of the built-in catalog has a member for it: give a message type of your
  own one, such as `store` here, or put it in an `x-` property of a built-in type
  ([specs/protocol.md](specs/protocol.md#store-references)). Put in the message, beside the
  reference, the few numbers that a reader of the trace wants to see.
- **Sessions.** The class `ArrayStores` in C++ and `ArraySession` in Python is a session: an
  instance opens one in its constructor and keeps it. All state belongs to it, so two instances
  share only the stores that they published. Its options are the number of threads (8 that decode
  and encode, with as many again for files and for digests) and the size of the largest array that
  one read may return (8 GiB); neither changes a result.
- **Reading.** `read(name)` returns the whole array, and with an origin and a shape a region of it.
  The memory is the module's: change it, keep it after the reader is closed, and free it by letting
  go of the object, in C++ the `ArrayBuffer`, which must outlive the views and Eigen maps made from
  it. An array larger than memory is read region by region. `info` tells what a store holds, without
  reading an array. Nothing is converted: in C++ the type that you ask of a view (`double` in
  `as_eigen<const double>`) must be the array's, or the call fails.
- **Writing.** `write` adds an array and all of its values; `create_array` and `write_region` do the
  two apart ([Chunks, and arrays written in parts](#chunks-and-arrays-written-in-parts)). The values
  may lie in memory with any strides (a transposed or sliced array), and are not converted: the
  array gets their data type. Name every axis: xarray opens a store only then.
- **Stores are published once.** A store appears under its name when `commit` succeeds, complete,
  and never changes afterwards. A writer that is not committed removes its files when it is closed;
  a process that is killed first (a module host at a deadline) leaves them in the step's work
  directory, under a name that no reference can hold. After a call on a writer failed, start another
  store. A name is taken for the rest of the run: a module that publishes a store in each tick puts
  the tick in it, as above. All of these stores stay in the run's output directory; a run without
  one removes them when it ends.
- **A store that the parameters name** is opened with `open_path`, which takes a path, absolute or
  relative to the step's `base`
  ([Files a module reads and writes](#files-a-module-reads-and-writes)). Never pass it a path from a
  message. The run fingerprint covers the parameter and not the store's files, unless the parameters
  give its `directory_sha256` too: have your parameter schema offer it, and pass it on. A shell
  command computes it for any store ([The directory
  digest](specs/python-service.md#the-directory-digest)).
- **Row by row.** Arrays are row-major, the last axis contiguous, in C++ and Python alike. Eigen's
  own default is column-major: use `Eigen::RowMajor` for an array that you write, and avoid Eigen's
  column-wise reductions (`field.colwise().mean()`), which jump over a row for each element.
- **Eigen** is the module's own dependency, pinned in its build as its JSON library is: the SDK
  neither ships Eigen nor looks for it. Its `eigen.hpp` needs 3.4 or later and stops the compilation
  with an older one. Name no version in `find_package(Eigen3)`: Eigen 3.4 and Eigen 5 each answer
  only to requests for their own major version. `as_eigen` maps an array of two axes,
  `as_eigen_vector` one of one axis, and `slice` fixes the index of one axis, so that a matrix of an
  array of three axes can be mapped (with `as_eigen_strided` when the last axis is the one fixed).
  Without Eigen, an `ArrayView` gives the pointer, the shape and the strides.
- **xarray**, in Python: `StoreReader.to_xarray()` returns the store as an `xarray.Dataset`, and
  `ArraySession.publish_dataset(name, dataset)` publishes one, with times, coordinates and missing
  values. `xarray.open_zarr(path, consolidated=False)` opens a published store in a notebook.
- **Errors.** A call that fails raises the service's error (`sdk::Error`, `sdk.Error`), with its
  code, message and details; let it end the call unless you expect it. `DATA_INVALID` with
  `details.reason` `"digest"` means that the store's files changed after it was published.
- **Threads and cancellation.** Threads of a module may share a session and a reader; calls on one
  writer take turns. A call that reads, writes or publishes polls the step's cancel flag while it
  works, and then ends with `CANCELLED`. In Python it does so only on the thread of the runtime's
  call: on a thread that the module started, nothing cancels it
  ([Runtime services from Python](#runtime-services-from-python)).

### Chunks, and arrays written in parts

A store keeps an array in *chunks*: blocks of one shape, each compressed by itself and stored in a
file of its own. A read decodes every chunk that its region touches, the whole of it, and a write of
a part of a chunk reads that chunk first. So the shape of the chunks decides how fast a part of an
array is read or written, and never what is read.

By default a chunk covers whole rows, as many as make at most 8 MiB. That suits steps that take an
array whole or some rows at a time. Give a shape of your own (`chunks`) when the steps that read the
array take small parts along another axis, such as the whole series of a few cells, or when you
write the array in parts: then each part should be whole chunks. Chunks of some megabytes are a good
size, since each costs an operation on a file; for smaller ones, `shards` puts several in one file.

An array that is computed in parts need not be in memory as a whole. In C++:

```cpp
sdk::StoreWriter result = stores_.create("field.zarr");
sdk::ArrayOptions options;
options.chunks = {100, 5000}; // 100 times of 5000 cells: 4 MB
result.create_array("field", PRAENORA_DTYPE_FLOAT64, {times, 5000}, {"time", "cell"}, options);
for (std::uint64_t first = 0; first < times; first += 100) {
    const Field part = compute(first, std::min<std::uint64_t>(100, times - first));
    result.write_region("field", sdk::view_of(part), {first, 0}); // where the part begins
}
const std::string reference = result.commit();
```

In Python:

```python
with self.stores.create("field.zarr") as result:
    result.create_array("field", "float64", (times, 5000), ("time", "cell"), chunks=(100, 5000))
    for first in range(0, times, 100):
        part = compute(first, min(100, times - first))
        result.write_region("field", part, (first, 0))  # where the part begins
    reference = result.commit()
```

The parts must have the array's data type. What is never written reads as the array's fill value, by
default NaN for floating-point numbers, so that a gap shows. The defaults and limits, compression
and shards included, are in
[specs/array-store-service.md](specs/array-store-service.md#create_store-create_array-and-write).

### Performance or reproducibility: the digest

By default `commit` reads the store's files once more, computes one SHA-256 over all of them, and
puts these 64 characters in the reference as `directory_sha256`. A step that opens the store by that
reference computes it again and refuses a store that differs. No array data goes into messages,
traces or logs, with the digest or without. You may turn it off for a store, and which is right
depends on what the store is for:

| | With the digest (default) | Without |
|---|---|---|
| Two runs whose arrays differ | have different messages, so comparing their traces or outputs shows it | can have equal traces and outputs: nothing shows it |
| A file of the store that changed, was truncated or lost | makes the next step fail with `DATA_INVALID` | gives wrong values or fill values, or an error where a chunk cannot be decoded |
| Publishing | reads and hashes all files once: writing and publishing took about 1.8 times as long | costs nothing more |
| Opening | reads and hashes all files, about 1.5 GB per second, in each step that opens the store, also to read a small region | took 2 milliseconds |
| Runs on two platforms, or with two versions of the engine | can have different digests though the values agree, since the digest covers the compressed files | have equal messages when the values in them are equal |

The figures were measured on one Linux machine, with 8 threads, for 0.27 GB whose files the system
had in memory ([specs/array-store-service.md](specs/array-store-service.md#the-digest)); on a
network file system the second reading weighs more.

- **Keep it** for a store that is a result, that other steps' results rest on, that is copied or
  kept after the run, or that is small beside the work of the steps. When in doubt, keep it: a step
  that is slower is noticed, a trace that hides a difference is not.
- **Leave it out** for large intermediate stores that are written and read once within a run, for
  stores from which many steps read a small part each, and for outputs that are compared between
  platforms.
- **Let the workflow's author decide.** Make it a parameter of your module, `true` by default, and
  pass it on: `sdk::StoreOptions` with `digest` in C++, `create(name, digest=...)` in Python.
- **Without it, say something about the data.** Put a value in the output that changes when the
  arrays do, such as a norm, a sum or a few statistics, so that the trace still shows a difference.
  It costs one pass over memory rather than over files. It shows less than the digest does, and
  protects no file.
- **A reader can skip the check** without changing the message: remove `directory_sha256` from the
  reference before you pass it to `open`. The trace keeps the digest, and this step gives up only
  its own check. This suits a step that reads a small part of a large store.

### Testing a module that uses stores

In a Python module's tests, `praenora.sdk.testing.MemoryStores` stands for the service, without
files or an engine. One object holds the stores of all steps, so the test publishes what an earlier
step would, and reads what the module published. For the class `Anomaly` above, in a package
`anomaly`:

```python
import unittest
import numpy
from anomaly.module import Anomaly
from praenora.sdk import testing

class AnomalyTest(unittest.TestCase):
    def test_anomaly(self):
        stores = testing.MemoryStores()
        with stores.session().create("fields.zarr") as fields:      # as an earlier step does
            values = numpy.array([[1.0, 2.0], [3.0, 6.0]])
            fields.write("concentration", values, ("time", "cell"))
            reference = fields.commit()

        host = testing.FakeHost(services={"praenora.array-store@0": stores})
        driver = testing.ModuleDriver(Anomaly, step="analysis", host=host)
        driver.create()
        driver.initialize()
        result = driver.invoke({"in": {"store": reference}}, tick=0)

        output = result["outputs"]["out"]["data"]["store"]
        with stores.session().open(output) as store:                # as a later step does
            self.assertEqual(store.read("mean").tolist(), [2.0, 4.0])
            self.assertEqual(store.read("anomaly").tolist(), [[-1.0, -1.0], [1.0, 1.0]])
```

`open_path` finds the stores that the test names in `stores.paths`, a dict from the path, as the
module gives it, to a store's reference (`stores.paths["field.zarr"] = reference`). The digests are
not those of a provider: never write one in a test as a constant. The other differences from a run
are in the class's documentation string.

A C++ module is tested with a provider, in a run or by the contract checks of an installation that
has `tensorstore`, as the archive of a release after v0.4.1 does
([user-guide.md](user-guide.md#getting-the-tool)): test the module's own computation apart from it,
as a function on views.

Test vectors give a module its inputs as JSON, and no earlier step publishes a store for it. Let the
module read a store that a parameter names, with `open_path`, when its input has none; keep a small
store beside the vectors, and name it by a relative path ([Test vectors](#test-vectors)). An
expected output with a digest holds on one platform with one version of the engine only: give the
vectors the parameter that leaves the digest out, and expect numbers, which have a tolerance.

`TEST_VECTORS` copies the vectors file beside the module's manifest, and not the store. Either name
the vectors of your source tree when you check the module (`--vectors <source>/vectors.json`), or
copy the store as well, and install it where the module goes, so that anyone can check it:

```cmake
add_custom_command(TARGET anomaly POST_BUILD VERBATIM
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/field.zarr" "$<TARGET_FILE_DIR:anomaly>/field.zarr")
install(DIRECTORY field.zarr DESTINATION <the module's INSTALL_DESTINATION>)
```

The modules above are fixture modules of the repository:
[`anomaly-eigen-module`](../tests/fixtures/modules/anomaly-eigen-module/anomaly_eigen_module.cpp)
and [`fx-py-anomaly`](../tests/fixtures/modules/python/fx-py-anomaly/fx_py_anomaly.py). The latter,
and [`anomaly-module`](../tests/fixtures/modules/anomaly-module/anomaly_module.cpp), the same in C++
without Eigen, also have the parameters `path`, `directory_sha256` and `digest`, and pass the
contract checks with the vectors
[`anomaly-vectors.json`](../tests/fixtures/stores/anomaly-vectors.json).

## The test kit

`praenora/sdk/testing.hpp` drives a module in process, with no library loaded, from any test
framework:

- `FakeHost` implements the host API for tests: it records every log message (`logs()`), raises and
  clears the cancel flag on demand (`request_cancel()`, `reset_cancel()`), serves service tables
  (`register_service()`), can report a smaller `struct_size` to act as an older host, and can refuse
  sink writes (`refuse_sink_writes(true)`).
- `DirectModule` takes the module's getter (or any `praenora_module_get_api_fn`, also one found
  with `dlsym` in a built library), checks the table as the runtime does, and calls `describe()`,
  `create(host, json)`, `initialize(json)`, `invoke(json)`, `finalize()`, `diagnostics()` and
  `destroy()`. Each returns a `CallResult`: the `status` and what the module wrote to its output
  sink (`output`) and its error sink (`error`).
- `PRAENORA_SDK_DEFINE_MODULE_GETTER(ClassName, getter)` defines the getter in the test; the test
  defines `PRAENORA_MODULE_NAME`, `PRAENORA_MODULE_VERSION` and `PRAENORA_MODULE_CAPABILITIES`
  itself, as `last_value_test.cpp` above does.

## Modules in Python

A module can be written in Python: a class derived from `praenora.sdk.Module`, its Python sources,
and a module library that `praenora_add_python_module()` generates. The library forwards the ABI's
table to the class through the runtime service `praenora.python@0`, which the provider `python`
offers. Building a Python module needs no Python: a C++17 compiler and the SDK build its library,
as for any module. Running it needs the provider `python`, which a build with
`PRAENORA_WITH_PYTHON_ENVIRONMENT=ON` holds in its build tree (the local preset `dev-python`) and
in its installation, with the Python environment it runs
([user-guide.md](user-guide.md#the-python-environment-in-an-installation)). The specification is
[python-service.md](specs/python-service.md#python-modules). The example predictor in Python,
[`examples/modules/predictor-python`](../examples/modules/predictor-python), is a module of this
repository built that way, with numpy; it gives the outputs of the C++ example predictor
([user-guide.md](user-guide.md#running-the-example-workflow)).

### The class

`praenora.sdk` is pure Python, standard library only, in `python/praenora/sdk/` of this repository
and in the `praenora-runtime` wheel. The class MUST derive from `sdk.Module`: the runtime creates
its object through a class method that `sdk.Module` defines, and a class of its own fails `create`
(`INTERNAL`, an `AttributeError` that names `_praenora_adapter`).

```python
from praenora import sdk

class Estimator(sdk.Module):
    def __init__(self, context):          # context.host (sdk.Host), context.document (create doc)
        super().__init__(context)
        self.gain = context.document["parameters"]["gain"]

    def initialize(self, document):       # the run's fingerprint and seed, and the time settings
        self.seed = document["run"]["seed"]

    def invoke(self, document):           # the invocation document in, the result document out
        host = self.context.host
        if host.log_enabled(sdk.LogLevel.DEBUG):
            host.log(sdk.LogLevel.DEBUG, "estimating")
        if host.cancel_requested():
            raise sdk.Cancelled()
        x = document["inputs"]["x"]["data"]   # inputs are envelopes by port; data is the payload
        return {"outputs": {"estimate": {"data": self.gain * x}}}

    def finalize(self):
        pass
```

Documents are the PMP documents as dicts of JSON values ([protocol.md](specs/protocol.md)); the
input of port `x` is an envelope, and its payload is `document["inputs"]["x"]["data"]`.
The step's directories are in the create document, `context.document["directories"]`, a dict with
`base`, `work` and `work_root`
([Files a module reads and writes](#files-a-module-reads-and-writes)):
`os.path.join(directories["base"], path)` resolves a path of the parameters as `base / text` does
in C++ (an absolute `path` replaces the base; `\` separates only on Windows),
`directories["work"]` is where the module writes, and
`sdk.read_href(href, sha256, directories["work_root"])` returns the bytes of a model that an
input's data names by an `href` and its `sha256`: the file `os.path.join(directories["work_root"],
href)` read whole, or the `data:` URI decoded, once their SHA-256 is `sha256`, with the rules and
status codes of the C++ `read_href`
([python-service.md](specs/python-service.md#the-python-package-praenorasdk)).
`diagnostics()` returns `{}` unless you override it. Raise
`sdk.Error(sdk.Status.INVALID_ARGUMENT, "message", {"detail": 1})` to fail a call with a status
code and details; any other exception fails it with `INTERNAL`, the message `"<Type>: <message>"`
and its traceback in the details (`details.traceback`, a list of lines). Poll
`host.cancel_requested()` in long loops and raise `sdk.Cancelled`: cancellation is cooperative, as
for native modules. `print()`, `sys.stderr` and `logging` become log records of the step (levels
info, warn, and `logging`'s own); nothing reaches the tool's standard output, which carries its
`--json` documents.

**Threads.** The runtime makes every call of an instance on one thread, the instance's own, in its
process and in a module host alike, so what Python keeps per thread lasts from one call to the
next, as in a Python program: a context variable, numpy's error state (`numpy.seterr()`),
`decimal`'s context or a `threading.local` value set in `__init__` or `initialize` holds in each
`invoke`. `host` acts for the call that runs on the calling thread. On a thread that the module
starts (`threading`, `concurrent.futures.ThreadPoolExecutor`), `host.log()` records go to the
provider's log rather than the step's, `host.cancel_requested()` is always false,
`host.get_service()` raises `sdk.Error` `INVALID_STATE`, and the thread has context variables of
its own: log, poll and get services on the thread of the call, and have workers report back to
it. The test kit's `FakeHost` answers alike on every thread, so a test cannot show this.

### A complete Python module

This example implements `example.estimate@0.1.0` as [A first module](#a-first-module) does, in
Python, with a self test. Install `praenora-runtime` somewhere, as there (`PREFIX`), and create the
module's directory, for example `${TMPDIR:-/tmp}/last-value-py`, with these files.

`CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.24)
project(last_value_py VERSION 0.1.0 LANGUAGES CXX)

find_package(Praenora 0.4 REQUIRED COMPONENTS ModuleSDK)

praenora_add_python_module(last_value_py
    NAME last-value-py
    VERSION 0.1.0
    CAPABILITIES example.estimate@0.1.0
    CLASS last_value_py.estimator:LastValue
    PYTHON_SOURCES last_value_py
    SELF_TEST
    TEST_VECTORS vectors.json)
```

`last_value_py/__init__.py`, which makes `last_value_py` a package:

```python
"""last-value-py: the capability example.estimate@0.1.0, in Python."""
```

`last_value_py/estimator.py`, the class:

```python
"""Each tick, every series and variable is estimated by its latest usable observation in the
tick's batch."""

from praenora import sdk


def latest_estimates(batch):
    """The latest usable observation of each series and variable, as estimates, sorted by key."""
    latest = {}
    for row in batch["observations"]:
        if row.get("missing", False) or row.get("censoring", "none") != "none":
            continue
        if not isinstance(row.get("value"), (int, float)):
            continue
        # Rows arrive sorted by time, so the last usable row of a key is its latest.
        latest[(row["series_id"], row["variable_id"])] = row
    return [{"series_id": series, "variable_id": variable, "time": row["time"],
             "value": row["value"], "basis": "observation"}
            for (series, variable), row in sorted(latest.items())]


class LastValue(sdk.Module):
    def invoke(self, document):
        try:
            batch = document["inputs"]["observations"]["data"]
            estimates = latest_estimates(batch)
            state = {"time_unit": batch["time_unit"], "estimates": estimates}
        except (KeyError, TypeError) as error:
            raise sdk.Error(sdk.Status.DATA_INVALID, "bad observation batch: %r" % (error,))
        host = self.context.host
        if host.log_enabled(sdk.LogLevel.DEBUG):
            host.log(sdk.LogLevel.DEBUG, "%d estimates" % len(estimates))
        return {"outputs": {"state": {"data": state}}}

    @classmethod
    def self_test(cls, host):
        batch = {"observations": [
            {"series_id": "S", "variable_id": "v", "time": 0.0, "value": 1.0},
            {"series_id": "S", "variable_id": "v", "time": 1.0, "value": 2.0},
        ]}
        latest = latest_estimates(batch)
        passed = len(latest) == 1 and latest[0]["value"] == 2.0
        return {"passed": passed, "checks": [
            {"name": "latest-wins", "passed": passed, "message": "the later row is the estimate"}]}
```

`vectors.json`: the vectors of [A first module](#a-first-module), unchanged.

`test_estimator.py`, a unit test of the class with the test kit ([The Python test
kit](#the-python-test-kit)), no runtime involved:

```python
import unittest

from praenora.sdk import testing

from last_value_py.estimator import LastValue


class LastValueTest(unittest.TestCase):
    def test_latest_observation_wins(self):
        driver = testing.ModuleDriver(LastValue, {}, step="estimate", seed=7)
        driver.create()
        driver.initialize()
        batch = {"window": {"start": 0.0, "end": 1.0}, "time_unit": "d", "observations": [
            {"series_id": "S01", "variable_id": "population", "time": 0.25, "value": 10.0},
            {"series_id": "S01", "variable_id": "population", "time": 0.75, "value": 12.5}]}
        result = driver.invoke({"observations": batch}, tick=0)
        driver.finalize()
        state = result["outputs"]["state"]["data"]
        self.assertEqual([e["value"] for e in state["estimates"]], [12.5])

    def test_self_test(self):
        self.assertTrue(LastValue.self_test(testing.FakeHost())["passed"])


if __name__ == "__main__":
    unittest.main()
```

Test the class, build the library, then check and run the module with a tree that holds the
provider `python` (here the build tree of `dev-python`):

```bash
MODULE="${TMPDIR:-/tmp}/last-value-py"
PYTHONPATH="$PWD/python" python3 -B -m unittest discover -s "$MODULE" -p "test_*.py"
cmake -S "$MODULE" -B "$MODULE/build" -G Ninja -DCMAKE_PREFIX_PATH="$PREFIX"
cmake --build "$MODULE/build"
./build/dev-python/bin/praenora modules check \
    "$MODULE/build/last-value-py/last-value-py.pmm.json"
```

`PYTHONPATH` names the checkout's `python/` directory, which holds `praenora.sdk`; the wheel's
`praenora-runtime` holds it too, and so does an installation with the Python environment, in
`<prefix>/lib/praenora/providers/python/python` (`lib64` or the like where the build named another
library directory), which may be named instead. The build writes `build/last-value-py/`: the library
`last-value-py.so` (`.dll` on Windows), its manifest, a copy of the vectors and the copy of the
sources, `last-value-py.python/last_value_py/`. The check ends with
`17 checks: 17 passed, 0 failed, 0 skipped`. The module runs in the example workflow in place of
the example estimator, as the C++ one does, in the runtime's process or in module hosts:

```bash
WF="${TMPDIR:-/tmp}/last-value-py-workflow"
mkdir -p "$WF/data"
cp examples/workflows/estimate-predict/data/observations.csv "$WF/data/"
sed -e 's/name: example-estimator/name: last-value-py/' \
    -e 's/parameters: { gain: 0.6 }/parameters: {}/' \
    examples/workflows/estimate-predict/workflow.yaml > "$WF/workflow.yaml"
./build/dev-python/bin/praenora run "$WF/workflow.yaml" --module-path "$MODULE/build" \
    --module-path build/dev-python/modules --ticks 3 --isolation process
```

### `praenora_add_python_module()`

```cmake
praenora_add_python_module(<target>
    NAME <name> VERSION <semver> CAPABILITIES <id@version>... CLASS <package.module:Class>
    PYTHON_SOURCES <file-or-directory>... [PYTHON_ROOT <dir>] [SELF_TEST]
    [REQUIRES_SERVICES <name>@<major>.<minor>...] [OPTIONAL_SERVICES <name>@<major>.<minor>...]
    [MANIFEST_TEMPLATE <file>] [TEST_VECTORS <file>] [OUTPUT_DIRECTORY <dir>]
    [INSTALL_DESTINATION <dir> [INSTALL_COMPONENT <component>] [INSTALL_EXCLUDE_FROM_ALL]])
```

`find_package(Praenora COMPONENTS ModuleSDK)` loads it (`PraenoraPythonModule.cmake`); it needs
CMake 3.21 or later. The arguments it shares with [`praenora_add_module()`](#praenora_add_module)
mean what they mean there. The others:

- `CLASS` names the class, `package.module:Class` (the attribute may be dotted), each part an ASCII
  Python identifier. Its top-level package (`package/` or `package.py`) must be among the sources,
  and nothing may lie beside it: the sources' one top-level entry below `PYTHON_ROOT` is that
  package, or the configuration stops. The Python modules of a process share one import path, on
  which a `helpers.py` or a directory beside the package (a namespace package) could be another
  module's: put such files into the package.
- `PYTHON_SOURCES` are files and directories (every file below a directory, but those below
  `__pycache__`), relative to `PYTHON_ROOT` (by default the current source directory) or absolute
  below it. Their paths below `PYTHON_ROOT` are their paths in the import path: with `PYTHON_ROOT`
  `src` and the source `src/mypkg`, the package is `mypkg`.
- `SELF_TEST`: the table's `self_test` calls the class method `self_test(host)`, which returns
  `{"passed": bool, "checks": [{"name", "passed", "message"}]}`. Without a `MANIFEST_TEMPLATE` the
  generated manifest declares `"features": {"self_test": true}`; with one, the template must
  declare it, and without `SELF_TEST` it must not: the configuration stops otherwise, and for a
  configured template that is not JSON. Without `SELF_TEST` the table has no `self_test`, and the
  contract checks skip it.
- The manifest requires `praenora.python@0.0`, first in `requires.services`;
  `REQUIRES_SERVICES` and `OPTIONAL_SERVICES` add others but must not name `praenora.python`. Of
  those, the module's Python code can call only `praenora.sim-core@0`,
  `praenora.model-conversion@0` and `praenora.array-store@0`, through `Host.get_service`
  ([Runtime services from Python](#runtime-services-from-python)).

The layout, in the output directory (`<current binary dir>/<name>` by default):

```text
<name>.pmm.json      the manifest
<name>.so            the library (<name>.dll on Windows)
<name>.python/       a copy of the sources, made by the build, holding them and nothing else
vectors.json         a copy of TEST_VECTORS, when given
```

With `INSTALL_DESTINATION` all four are installed there, side by side. The target property
`PRAENORA_PYTHON_MODULE_DIR` names the copy of the sources and
`PRAENORA_PYTHON_MODULE_SOURCES_SHA256` their digest.

### The sources' digest

The configuration computes the directory digest of the sources
([python-service.md](specs/python-service.md#the-directory-digest)) and compiles it into the
generated library, `<target>_python_module.cpp` in the binary directory. Editing a source
configures the project again (the files of a directory are globbed with `CONFIGURE_DEPENDS`), and
the build copies the sources again. So the library's SHA-256, which the run fingerprint records,
changes with every byte of the Python sources, and a run's fingerprint names the Python code it
runs.

When it creates the module's object, the runtime checks the files in `<name>.python/` against the
digest: sources edited after the build fail `create` with `DATA_INVALID` ("the Python sources below
... differ from those the module was built with"); build again instead. The code below a path is
fixed for the life of a process: once imported, it is never imported again, and another build at
the same path in the same process fails `create` with `DATA_INVALID`, which says to use a new
process. Two modules that ship a top-level package of the same name cannot run in one process
(`INVALID_ARGUMENT`: "package ... is already loaded from ..."), nor can a module that would shadow a
package of the environment: give each module's package a name of its own, or run the steps in
module hosts. The runtime checks the location of that one package; `praenora_add_python_module()`
keeps every other name off the import path, since the sources hold nothing beside the package.

### Runtime services from Python

A Python module calls three runtime services through its host: the simulation core service
`praenora.sim-core@0` ([Using the simulation core service](#using-the-simulation-core-service)) and
the model conversion service `praenora.model-conversion@0`
([Using the model conversion service](#using-the-model-conversion-service)), with documents as dicts
and models as text, and the array store service `praenora.array-store@0`
([Using the array store service](#using-the-array-store-service)), with numpy arrays and xarray
datasets. No other service is reachable from Python
([specs/python-service.md](specs/python-service.md#the-python-package-praenorasdk)). Declare each
service as a native module does ([Requiring services](#requiring-services)), with
`REQUIRES_SERVICES` or `OPTIONAL_SERVICES`:

```cmake
praenora_add_python_module(simulating_module
    NAME simulating-module VERSION 0.1.0 CAPABILITIES example.estimate@0.1.0
    CLASS simulating.module:Simulating PYTHON_SOURCES simulating
    REQUIRES_SERVICES praenora.sim-core@0.0
    OPTIONAL_SERVICES praenora.model-conversion@0.0)
```

Get each service once, in `__init__`, and keep it on `self`:

```python
from praenora import sdk

REQUEST = {"model": {"kind": "sbml"}, "duration": 600, "interval": 60,
           "observables": ["S1"], "bounds": {"S1": [0, None]}}

class Simulating(sdk.Module):
    def __init__(self, context):
        super().__init__(context)
        self.model = context.document["parameters"]["model"]     # the SBML text
        self.sim_core = context.host.get_service("praenora.sim-core", 0)
        self.conversion = context.host.get_service("praenora.model-conversion", 0)  # or None

    def invoke(self, document):
        result = self.sim_core.simulate(REQUEST, self.model)     # a dict in, a dict out
        if not result["verification"]["passed"]:
            raise sdk.Error(sdk.Status.DATA_INVALID, "the simulation did not pass its checks",
                            {"verification": result["verification"]})
        series = result["results"]
        state = {"time_unit": "s", "estimates": [      # the port state of example.estimate@0.1.0
            {"series_id": "S1", "variable_id": "S1", "time": series["time"][-1],
             "value": series["S1"][-1], "basis": "prior"}]}
        return {"outputs": {"state": {"data": state}}}
```

- **`get_service(name, major)`** returns a `sdk.SimCore` for `("praenora.sim-core", 0)`, a
  `sdk.ModelConversion` for `("praenora.model-conversion", 0)` and a `sdk.ArrayStore` for
  `("praenora.array-store", 0)`. It returns `None` when the host has no table for the service: an
  optional service that did not resolve for the run, a service the manifest does not declare, or one
  withdrawn from the instance; check an optional service for `None` before you use it. Another name
  or major raises `sdk.Error` `UNSUPPORTED`, as does a table that cannot be used (its reason in the
  message); a `name` that is not a `str`, or a `major` that is not an `int` (a `bool` included),
  raises `TypeError`, a negative `major` `ValueError`.
- **The calls.** `SimCore.describe()` and `ModelConversion.describe()` return the service's
  description. `simulate(request, model=None)` takes the request as a dict and the model's text as
  a `str` (written as UTF-8) or a bytes-like object (passed as it is), or `None` for the kinds
  `composite` and `curated`, and returns the result document. `convert(options, source)` takes the
  options as a dict (`{"from": "antimony", "to": "sbml"}`) and the source as a `str` or a
  bytes-like object, and returns `(text, report)`: the translated text, a `str`, and the report, a
  dict. The documents mean what they mean for a native module.
- **Errors.** A call the service fails raises `sdk.Error` with the service's code, message and
  details (`details.service` names the service), or `sdk.Cancelled` when the run cancelled the call.
  Let it propagate unless you handle a refusal you expect: the step then fails with the service's
  code, message and details as its module's error, as when a native module returns them. Before
  the call, a request or options that JSON cannot hold (NaN, a numpy integer, a set), or a `str`
  with a lone surrogate, raises `sdk.Error` `INVALID_ARGUMENT`, and a model or source of another
  type `TypeError`.
- **Threads.** Each call acts for the call that runs on its thread: the provider's records become
  the step's, and its polls of the cancel flag are that call's. Get the service on the thread of a
  call, as `__init__` above does; on a thread that the module starts, `get_service` raises
  `sdk.Error` `INVALID_STATE`. A service got earlier may be called there, but the call then
  has no host: its records do not reach the step and nothing cancels it. A provider may run one
  simulation at a time (`sim-core` does), so calls from several threads wait for each other. A
  service object never pickles (`TypeError`), so it does not reach a child process; hand it to no
  other module's code.
- **Time and reproducibility.** The calls are timed as the service's, in the status and the timing
  profile, and the run record names the service with its provider and engine, as for a native
  module; the time of a call inside the module's call counts once
  ([specs/runtime-services.md](specs/runtime-services.md#timing)). The provider `sim-core` runs in
  the interpreter of the module's process, on the module's thread; run the step in a module host,
  as [Using the simulation core service](#using-the-simulation-core-service) advises.
- **Testing.** The test kit's `FakeHost(services=...)` serves fakes of the services, by the keys
  `"praenora.sim-core@0"` and `"praenora.model-conversion@0"`: objects with the methods the module
  calls. For `"praenora.array-store@0"` it takes the kit's `MemoryStores`, which keeps stores in
  memory and checks requests as a provider does. `get_service` returns `None` for a key the dict
  lacks, as for a service that did not resolve. Each call reaches the fake as the runtime makes it:
  the request or options written as JSON and read back, and the model or source as the bytes the
  provider gets (`b""` for a model of `None`); the fake's results go through JSON too, and an
  exception it raises, an `sdk.Error` among them, reaches the module as it is.

```python
import unittest
from praenora.sdk import testing

class FakeSimCore:
    def __init__(self):
        self.calls = []

    def simulate(self, request, model):          # model: the bytes the provider gets
        self.calls.append((request, model))
        return {"engine": "fake", "results": {"time": [0.0, 600.0], "S1": [1.0, 0.5]},
                "settings": {}, "verification": {"passed": True}}

class SimulatingTest(unittest.TestCase):
    def test_simulates(self):
        sim_core = FakeSimCore()
        host = testing.FakeHost(services={"praenora.sim-core@0": sim_core})
        driver = testing.ModuleDriver(Simulating, {"model": "<sbml/>"}, host=host)
        driver.create()
        driver.initialize()
        result = driver.invoke({})
        estimate = result["outputs"]["state"]["data"]["estimates"][0]
        self.assertEqual((estimate["time"], estimate["value"]), (600.0, 0.5))
        self.assertEqual(sim_core.calls[0][1], b"<sbml/>")
```

The repository's fixture `fx-py-service`
([`fx_py_service.py`](../tests/fixtures/modules/python/fx-py-service/fx_py_service.py)) calls
`praenora.sim-core@0` and `praenora.model-conversion@0` in runs, and `fx-py-anomaly` calls
`praenora.array-store@0`.

### Determinism and seeds

The runtime's interpreter has the hash seed 0, so the iteration order of a set of strings is the
same in every run. Take randomness from the run's seed, in the initialize
document, never from the clock or the operating system:

```python
import numpy
from praenora import sdk

class Noisy(sdk.Module):
    def initialize(self, document):
        self.generator = numpy.random.default_rng(document["run"]["seed"])
```

The seed of the initialize document is the step's own, derived from the run's seed, so two steps
of one module draw different numbers and a run with the same seed draws the same ones
([reproducibility.md](specs/reproducibility.md#seeds)).

### Child processes and `finalize()`

A module may start more interpreters: `multiprocessing` and `subprocess` with `sys.executable`.

- The default start method is `spawn`: the runtime's process is never forked, and `fork` is not
  supported. A child runs the environment's interpreter, isolated and without writing bytecode,
  with the import path of the module's process, so it finds the module's package and
  `praenora.sdk`. The runtime's interpreter reads no cached bytecode, but a child does read a
  `.pyc` that lies in a `__pycache__` directory beside a source: ship sources without them. The
  runtime's interpreter has no cache path to write bytecode to: `py_compile.compile()` without
  `cfile=` raises `NotADirectoryError` and `compileall` without `legacy=True` reports every file
  as failed.
- A child of `multiprocessing` runs isolated and so ignores `PYTHONHASHSEED`: its hash seed is
  random. Code that runs in a child MUST NOT depend on the iteration order of a set of strings (or
  of anything else ordered by string hashes); sort what it returns.
- What a child prints goes to the runtime's standard error, not to the step's log records, and
  never to standard output. A child has no host: it cannot log through the runtime or see a cancel
  request. A process started with `subprocess` is the module's own: pass `stdout=`.
- Stop the children in `finalize()`. The runtime's process never shuts its interpreter down, so the
  exit handlers of `multiprocessing` never run there, and a pool left open outlives the run. A
  module host's children end with it, also when it is killed.

```python
import multiprocessing
from praenora import sdk

def square(x):
    return x * x

class Pooled(sdk.Module):
    def initialize(self, document):
        self.pool = multiprocessing.get_context("spawn").Pool(2)

    def invoke(self, document):
        squares = self.pool.map(square, document["inputs"]["values"]["data"]["values"])
        return {"outputs": {"squares": {"data": {"values": squares}}}}

    def finalize(self):
        self.pool.close()
        self.pool.join()
```

The function a child runs must be importable by name, so it lives at the top level of a module of
the package, as `square` does here.

### Process isolation

Run Python steps in module hosts (`isolation: { mode: process }`,
[In a module host](#in-a-module-host)) unless there is a reason not to:

- a crash of the module or of a package it uses (a segmentation fault, `os.abort()`) ends only its
  module host, and fails only its step (`MODULE_CRASHED`);
- a call that never returns is ended by killing the module host at its deadline plus the
  cancellation grace; in the runtime's process such a call is abandoned and keeps running Python
  code until the process exits;
- each module host imports its module's code afresh, so two modules with a package of the same
  name can run in one run, and a rebuilt module needs no new runtime process;
- a process holds one Python interpreter: a program that runs another one (the Python front end,
  `praenora.runtime`) runs its Python steps in module hosts only ([python.md](python.md)).

Under the restricted sandbox profile (macOS, `sandbox: restricted`,
[In a module host](#in-a-module-host)) a module host may read files and load libraries, and the
interpreter runs; but it may start no process, so a `multiprocessing` pool fails (a Python
exception, which fails the step as any exception does), and it may write only below its own
temporary directory and below the step's work directory (a `PermissionError` elsewhere).

### The Python test kit

`praenora.sdk.testing` drives the class without the runtime, from `unittest` or any test framework,
as `test_estimator.py` above does:

```python
import unittest
from praenora.sdk import testing

class EstimatorTest(unittest.TestCase):
    def test_gain(self):
        driver = testing.ModuleDriver(Estimator, {"gain": 2.0}, step="estimate", seed=7)
        driver.create()
        driver.initialize()
        result = driver.invoke({"x": 3.0}, tick=0)    # payloads by port, wrapped in envelopes
        driver.finalize()
        self.assertEqual(result["outputs"]["estimate"]["data"], 6.0)
```

The driver builds the create, initialize and invocation documents with the fields the runtime sends;
pass `capability=`, `module=` or `time=` to change the defaults. The create document holds the
step's `directories`, as in a run: unless you pass `directories=`, a dict of `base`, `work` and
`work_root`, which the driver then uses as it is, it makes them when the create document is first
built, with `base` the current directory, `work_root` a new temporary directory (`praenora-driver-*`
in the system's) that lasts as long as the driver and is removed with it, and `work` its
subdirectory named for the step, which it creates. `driver.directories` gives the dict in use, for a
test that looks in the work directory or puts a file in `base` or `work_root` before `create()`.
The driver drives the class as the runtime
does: it creates the module through the class method that `sdk.Module` defines (a class of its own
fails here as it fails `create` in a run), and it writes every document and every result as JSON
and reads it back, as the runtime does. A result that the runtime cannot write fails the call here
as in a run, with `sdk.Error` `INVALID_ARGUMENT` and the runtime's message: a numpy integer,
`float32` or `bool_`, or an array (`counts.sum()` of an integer array, `(values > 0).all()`), NaN
or an infinity, a set. (A `float64`, such as `values.sum()` of a float array, is a `float` and
passes, as does the `bool` of `values.size > 0`.) Convert the others first (`float()`, `int()`,
`bool()`, `.tolist()`); a tuple comes back as a list, as a run gives it.
`driver.diagnostics()` returns the diagnostics document and `driver.self_test()` runs the class's
self test as the runtime runs it, on the class alone. `FakeHost(cancel_after=N)` reports
cancellation after `N` polls, and records every log record in `logs`; pass it as `host=` to the
driver to inspect or to cancel. `FakeHost(services={...})` serves fakes of the runtime services
([Runtime services from Python](#runtime-services-from-python)), and `testing.MemoryStores` in place
of the array store service ([Testing a module that uses
stores](#testing-a-module-that-uses-stores)). The driver makes every call on
the test's thread; the runtime makes an instance's calls on one thread too
([The class](#the-class)).

### C and C++ modules that use Python

A module in C or C++ may use `praenora.python@0` itself
([python.h](../include/praenora/sdk/python.h), [python-service.md](specs/python-service.md)): it
declares the service (`REQUIRES_SERVICES praenora.python@0.0`), gets the table from its host API,
creates objects from Python sources it ships and calls their methods with JSON documents.
`praenora::sdk::library_directory()` of `praenora/sdk/python_module.hpp` gives the directory of the
library that holds an address (pass one of the module's own objects), beside which the module
installs its sources; pass their digest as `path_sha256`, so the module's library carries it, as a
Python module's does. The build then needs three pieces, which `praenora_add_python_module()` makes
for a Python module but not for a C or C++ one:

- **the digest**, compiled in: `praenora_python_directory_digest()` of the installed
  `PraenoraPythonDigest.cmake` over the files, which runs when the project is configured, so the
  project must be configured again when a file changes: glob the files with `CONFIGURE_DEPENDS` and
  add them to the directory's `CMAKE_CONFIGURE_DEPENDS`, or a rebuilt library carries the digest of
  older sources and its `create_object` fails with `DATA_INVALID` ("differ from those the module
  was built with");
- **a copy of the sources beside the library**, made by the build (a custom command), which holds
  exactly the files of the digest and nothing beside the package;
- **its install** beside the installed library, from that copy.

The repository's fixture `fx-python-call` (`tests/fixtures/modules/python/CMakeLists.txt`) shows the
first; the other two use a helper that is internal to this repository. Such a module gets only the
service's check of its callable's top-level package
([python-service.md](specs/python-service.md#create_object)): keep its sources to one package too.

## Test vectors

A test vectors document (`kind: module-test-vectors`, schema
[`module-test-vectors.0.1.schema.json`](../spec/schemas/module-test-vectors.0.1.schema.json)) holds
cases. Each case names a `capability` the module implements and gives `parameters` (validated and
completed with the defaults, as in a run), a `seed`, a `time` base and a list of `ticks`. Each tick
gives the `data` of each input port, from which the checks build the envelopes, and optionally an
`expect`ed `outputs` object with a `tolerance` (`relative`, `absolute`, both 0 by default). Numbers
match when `|a - b| <= max(absolute, relative * max(|a|, |b|))`; everything else must be equal, and
the expected and actual outputs must have the same ports.

A relative path in a case's `parameters` resolves against the directory of the vectors file, the
`base` that the checked instance's create document gives
([Files a module reads and writes](#files-a-module-reads-and-writes)): ship the files a case reads
beside the vectors, and write such a path relative to them.

The contract checks have no configuration, so no `model-files` input copies model files into their
work root: a case gives a model set's models as `data:` URIs, each with the `sha256` of its decoded
bytes ([Files a module reads and writes](#files-a-module-reads-and-writes)).

Good vectors come from real runs: the example modules' vectors are the envelopes they received and
produced in the first two ticks of the example workflow, taken from its message trace
([`examples/modules/estimator/vectors.json`](../examples/modules/estimator/vectors.json)). Ship the
vectors with the module (`TEST_VECTORS`, `tests.vectors`), so anyone can check it.

## Contract checks

`praenora modules check <manifest> [--vectors F]` loads the module and runs checks with stable ids,
each `pass`, `fail` or `skip` with a message. It exits with 0 when no check failed and with 1
otherwise. With `--json` it prints `{"ok": true, "result": <the module-check-report document>}`, or,
when a check failed, `{"ok": false, "error": ..., "diagnostics": []}`, an error `FAILED` that holds
the report in its `details`. `--catalog-path` adds the catalog that defines the module's
capabilities when they are not in the built-in catalog.

| Check | Passes when |
|---|---|
| `manifest.schema` | The manifest satisfies the `module-manifest` schema. |
| `manifest.semantics` | Its paths are relative, its capabilities unique, its parameter schema compiles, it fits this runtime (platform, ABI major, PMP version) and the catalog defines its capabilities. |
| `library.digest` | The library exists and matches `library.sha256` when the manifest pins one. |
| `library.load` | The library loads, and no abandoned (unresponsive) call that its calls would have to wait for may still be running in it. |
| `library.entry_point` | It exports `praenora_module_get_api`. |
| `api.header` | The table's header is valid for ABI 0. Its ABI minor, which the message shows, is not checked. |
| `api.required_functions` | Every required function is set. |
| `describe.schema` | `describe()` writes a valid `pmp-describe` document. |
| `describe.identity` | It agrees with the manifest: name, version, ABI major and minor, SDK version, PMP version, capabilities. |
| `lifecycle.create_destroy` | An instance can be created and destroyed. |
| `lifecycle.full` | An instance can be created, initialized, finalized and destroyed. |
| `invoke.result_schema` | Every result of the vectors is valid: declared ports only, every required one, each datum valid for its message type. |
| `invoke.expected_outputs` | The outputs match the vectors' expectations within their tolerance. |
| `invoke.determinism` | A second run of the vectors on a new instance gives byte-identical results. |
| `invoke.malformed_input` | `invoke("{")` returns an error status, in time. |
| `self_test` | The module's `self_test` reports `passed` (skipped when it has none and the manifest does not declare it). |
| `unload` | Every instance was destroyed and the library released. |

A check runs only when the one it depends on passed; otherwise it is skipped with the reason.
Without test vectors the lifecycle checks use the first capability and the parameter schema's
defaults, and the checks that need inputs are skipped, so a module should ship vectors. The checks
and their order are specified in [ADR-0024](adr/ADR-0024-contract-checks-and-test-vectors.md).

Each instance the checks create gets its `directories` in the create document, as a step of a run
does ([Files a module reads and writes](#files-a-module-reads-and-writes)). `base` is the directory
of the test vectors file in use, or of the manifest without one. `work_root` is a private temporary
directory that the checks make and remove when they end, and `work` is `check` in it, which the
checks remove and make again before they create each instance: an instance never finds what an
earlier one wrote, and a module that writes a file in it can be checked, though the checks create
several instances of a case (the lifecycle checks, then two runs of its ticks). When the temporary
directory cannot be made, the checks that create an instance fail with the reason.

**The acceptance gate.** Before this project adopts a module version, the module's own test suite
passes, `praenora modules check` passes on its manifest, and its test vectors are part of the module
([testing.md](testing.md#the-module-acceptance-gate)).

## In a module host

A step can run its module instance in a module host, a process of its own (isolation mode
`process`, [specs/process-isolation.md](specs/process-isolation.md)). Nothing changes for the
module: the ABI, the documents, the host API and the threading rules are those above, and the
results are the same. What a module can meet there:

- Its process is the module host's: the process id differs, and standard output and error are the
  runtime's, shared with it. A crash ends the module host and fails the step (`MODULE_CRASHED`),
  not the runtime; a call that does not return after its deadline and grace is ended with its
  module host.
- The stdio buffers are the module host's own: what you write through `stdout` or `std::cout`
  reaches the runtime's standard output only when the module host flushes it, at the latest as it
  exits at the end of the run, and is lost when the module host is killed or crashes (a call that
  does not return, a crash, a stop that ends it). Its order among the runtime's own output can
  differ from a run in the runtime's process. Flush what must arrive (`fflush(stdout)`,
  `std::flush`), or write diagnostics to standard error, which is unbuffered; better still, log
  through the host API.
- The library loads on a thread with a main thread's stack (8 MiB unless `RLIMIT_STACK` says
  otherwise), as it does in the runtime's process on its caller's thread; the calls run on a thread
  with the stack of the instance's worker thread, a main thread's too, as they do there.
- The runtime's built-in services are not offered; the services the manifest declares are
  ([Requiring services](#requiring-services)).
- **Under the restricted sandbox profile** (`sandbox: restricted`, macOS,
  [specs/process-isolation.md](specs/process-isolation.md#the-restricted-profile)) the module, its
  static initializers included, may not use the network, may not start processes (`fork`, `exec`,
  `posix_spawn`, `system()`, nor through launchd, LaunchServices or Apple events), and may not
  write files anywhere but below its temporary directory (`TMPDIR`,
  `std::filesystem::temp_directory_path()`), which is its module host's own, below the step's work
  directory (`directories.work` of the create document,
  [Files a module reads and writes](#files-a-module-reads-and-writes)), and to `/dev/null`; not in
  the work root itself, nor in another step's work directory, which it may read. Links do not get
  around it: a hard link to a file outside cannot be made there, and a symbolic link to one cannot
  be written through. Write to standard output and error through descriptors
  1 and 2 (`stdout`, `stderr`, `std::cerr`): opening `/dev/stdout`, `/dev/stderr`, `/dev/tty` or
  `/dev/fd/<n>` by its path for writing is refused. What it may not do fails with `EPERM`
  ("Operation not permitted"): return an error then (`PRAENORA_STATUS_UNSUPPORTED` or
  `PRAENORA_STATUS_FAILED`, with a message that says what was refused). Reading files, loading
  libraries, threads, and generating code at run time work. A module that keeps the rules below
  (files only through the step's directories and the `href`s of its inputs) needs nothing the
  profile refuses.
- The temporary directory is removed when the module host ends, with everything in it; leave
  nothing there that cannot be removed (the runtime warns about what is left). Do not rely on it
  between runs.
- The profile keeps a module from doing these things by accident or by a library's habit; it is
  not a boundary against a module meant to do harm (system services it can reach over Mach IPC
  may act for it).

## Determinism and portability

The runtime makes runs reproducible: same fingerprint, same platform and same binaries give
byte-identical outputs. That holds only if modules keep these rules, which the `invoke.determinism`
check tests in part:

- **No global mutable state.** Keep all state in the instance: two instances of a module, in one
  run or in two, must not influence each other. Statics are for constant data only.
- **Files only through the step's directories and the `href`s of its inputs.** Everything a module
  computes from comes through its documents (parameters, inputs and the initialize document) and
  the files they name: those its parameters name, relative to `base`, and those an input's `href`
  names, relative to `work_root`, read and checked against their `sha256`. Data a step needs is
  best a workflow input, which the runtime reads, checks and covers with the fingerprint; the files
  that parameters name are not hashed. Write only below the step's `work` directory, and report
  through outputs, diagnostics and the log callback
  ([Files a module reads and writes](#files-a-module-reads-and-writes)).
- **No wall-clock time.** Use the tick's `logical_time` and the time base; never the system clock,
  timers or the process id.
- **Randomness only from the seed.** Seed every generator from the step's seed in the initialize
  document, which the runtime derives from the run seed and the step id.
- **Deterministic order.** Never let the iteration order of a hash table, or of anything keyed by
  pointers, reach an output. Sort, or use ordered C++ containers such as `std::map`.
- **Threads are yours to join.** Threads a module starts must not race on shared data, must not
  call into the instance after `destroy`, and must be joined before `destroy` returns.
- **No uninitialized memory**, and no undefined behavior: the sanitizer builds of the runtime run
  module code too.
- **Floating point.** Results agree across platforms only within a tolerance. Compile with
  `-ffp-contract=off` (GCC and Clang) to stop fused multiply-adds from changing results, as the
  example modules do, and parse and format numbers without the process's locale.
- **Text and paths.** Every document is UTF-8 JSON, the paths in it included: the step's
  directories, which are absolute, and the paths in its parameters. A file a module names in its
  outputs is named by an `href` relative to `work_root`, in UTF-8 with `/` between its segments,
  never by an absolute path; a model may instead be embedded as a `data:` URI.

## Versioning

| Version | Rule |
|---|---|
| The module's (`VERSION`) | Semantic versioning: before 1.0, a change of the minor may break users and a change of the patch must not. Configurations pin an exact version, so a new version is adopted by editing configurations. |
| The runtime's (`find_package(Praenora ...)`) | Decides which installations a module builds against, not which runtimes load it: one version, such as `0.4`, accepts that major and minor alone, and a range, such as `0.4...<1.0`, every version in it ([The SDK](#the-sdk)). |
| ABI (`abi`) | The module's ABI major must equal the runtime's; any minor is accepted. A module built with this SDK declares ABI 0.0. The manifest and `describe()` must report the same major and minor. |
| PMP (`pmp_version`) | Must be in the runtime's compatibility class (0.1.x) and not newer than the runtime's. The manifest and `describe()` must report the same version (build metadata aside). |
| SDK (`sdk_version`) | Decides no compatibility. The manifest and `describe()` must report the same version (build metadata aside), or the module is refused when it is loaded; the run record holds the manifest's. |
| Capabilities | Exact: a module implements `example.estimate@0.1.0` or it does not. A new capability version means a new module version that declares it. |

`praenora_add_module()` writes the ABI, PMP and SDK versions of the SDK it builds with, so
rebuilding against a newer SDK updates them. The policy is in
[specs/compatibility-policy.md](specs/compatibility-policy.md).
