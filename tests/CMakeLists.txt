include(GoogleTest)

# Eigen, which nothing but the tests of the SDK's eigen.hpp uses: with version 3.4 or later found
# (CMAKE_PREFIX_PATH or Eigen3_DIR), the fixture module anomaly-eigen-module and the executable
# praenora_sdk_eigen_tests are built; without it they are left out. It is never downloaded, and
# nothing that is installed uses it.
find_package(Eigen3 CONFIG QUIET)
set(PRAENORA_TEST_EIGEN OFF)
if(TARGET Eigen3::Eigen AND Eigen3_VERSION VERSION_GREATER_EQUAL 3.4)
    set(PRAENORA_TEST_EIGEN ON)
    message(STATUS "Praenora: the tests of praenora/sdk/eigen.hpp use Eigen ${Eigen3_VERSION}")
else()
    message(STATUS "Praenora: no Eigen 3.4 or later (Eigen3_DIR), so the tests of "
        "praenora/sdk/eigen.hpp are left out")
endif()

add_subdirectory(support)
# Fixture modules, built into ${PRAENORA_TEST_MODULES_DIR}/<name>/ for the tests to load.
add_subdirectory(fixtures/modules)
# Fixture service providers, built into ${PRAENORA_TEST_PROVIDERS_DIR}/<name>/.
add_subdirectory(fixtures/providers)

# praenora_add_module() records where it generates each manifest, and where it copies a module's
# test vectors; stop early if it did not.
foreach(_praenora_property IN ITEMS PRAENORA_MODULE_MANIFEST PRAENORA_MODULE_DIR)
    get_target_property(_praenora_value fx_echo ${_praenora_property})
    if(NOT _praenora_value)
        message(FATAL_ERROR "praenora_add_module() did not set ${_praenora_property} on fx_echo")
    endif()
endforeach()
get_target_property(_praenora_value fx_nondeterministic PRAENORA_MODULE_TEST_VECTORS_PATH)
if(NOT _praenora_value MATCHES "/fx-nondeterministic/vectors\\.json$")
    message(FATAL_ERROR "praenora_add_module() set PRAENORA_MODULE_TEST_VECTORS_PATH of "
        "fx_nondeterministic to '${_praenora_value}', not the path of its copied vectors.json")
endif()

# Search-path layouts for the discovery tests: the manifest templates below
# tests/fixtures/manifests/layouts/ are generated into PRAENORA_TEST_LAYOUTS_DIR, keeping their
# directory structure. Each describes fx-echo; library.path is the relative path from the generated
# manifest to fx-echo's library. The variables of a template are the versions of the build
# (@PRAENORA_ABI_MAJOR@, ...), @PRAENORA_LAYOUT_LIBRARY@, the platform being built for
# (@PRAENORA_LAYOUT_OS@, @PRAENORA_LAYOUT_ARCH@) and another platform (@PRAENORA_LAYOUT_OTHER_OS@,
# @PRAENORA_LAYOUT_OTHER_ARCH@).
set(PRAENORA_TEST_LAYOUTS_DIR "${PROJECT_BINARY_DIR}/test-layouts")
get_property(_praenora_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_praenora_multi_config)
    string(APPEND PRAENORA_TEST_LAYOUTS_DIR "/$<CONFIG>")
endif()
set(PRAENORA_LAYOUT_OS "${PRAENORA_PLATFORM_OS}")
set(PRAENORA_LAYOUT_ARCH "${PRAENORA_PLATFORM_ARCH}")
if(PRAENORA_PLATFORM_OS STREQUAL "windows")
    set(PRAENORA_LAYOUT_OTHER_OS "linux")
else()
    set(PRAENORA_LAYOUT_OTHER_OS "windows")
endif()
set(PRAENORA_LAYOUT_OTHER_ARCH "x86_64")
set(_praenora_layouts_source "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/manifests/layouts")
file(GLOB_RECURSE _praenora_layout_templates CONFIGURE_DEPENDS
    RELATIVE "${_praenora_layouts_source}"
    "${_praenora_layouts_source}/*.pmm.json.in")
foreach(_praenora_template IN LISTS _praenora_layout_templates)
    string(REGEX REPLACE "\\.in$" "" _praenora_relative "${_praenora_template}")
    set(_praenora_output "${PRAENORA_TEST_LAYOUTS_DIR}/${_praenora_relative}")
    get_filename_component(_praenora_output_dir "${_praenora_output}" DIRECTORY)
    set(PRAENORA_LAYOUT_LIBRARY
        "$<PATH:RELATIVE_PATH,$<TARGET_FILE:fx_echo>,${_praenora_output_dir}>")
    set(_praenora_configured "${CMAKE_CURRENT_BINARY_DIR}/praenora-layouts/${_praenora_template}")
    configure_file("${_praenora_layouts_source}/${_praenora_template}" "${_praenora_configured}"
        @ONLY NEWLINE_STYLE UNIX)
    file(GENERATE OUTPUT "${_praenora_output}" INPUT "${_praenora_configured}"
        NEWLINE_STYLE UNIX)
endforeach()

# praenora_add_gtest(<name> LABEL <label> [WHITEBOX] [SANDBOX_SKIP] [LISTENER_SKIP]
#                    [EMBEDS_PYTHON] [LIBRARY_PATH <directory>] [TIMEOUT <seconds>]
#                    SOURCES <source>... [LINK <library>...])
# praenora_add_gtest(<name> NO_TESTS [WHITEBOX] [EMBEDS_PYTHON] SOURCES <source>...
#                    [LINK <library>...])
#
# Adds a GoogleTest executable whose tests are discovered when CTest runs (CTest names
# Suite.Case) and carry the CTest label <label>.
# - NO_TESTS: the executable is built, so its sources compile in every build, but none of its
#   tests is registered: the caller registers them (gtest_discover_tests()) when they can run,
#   adding ${_praenora_test_environment} if they load module libraries, and giving each property
#   one value (as for the official AsyncAPI schema below).
# - WHITEBOX: links the runtime's object library and dependencies directly, so tests can use
#   internal headers (praenora::detail). PRAENORA_RUNTIME_STATIC_DEFINE is defined because the
#   objects are linked into the executable rather than imported from the shared library.
# - SANDBOX_SKIP: its tests of the restricted sandbox profile skip, saying so, in a process that
#   runs in a sandbox already; CTest shows them as skipped (_praenora_sandbox_skip_text below).
# - LISTENER_SKIP: its tests open local listeners (tests/support/listener_support.hpp) and skip,
#   saying so, where a listener is refused; CTest shows them as skipped
#   (_praenora_listener_skip_text below).
# - EMBEDS_PYTHON: its tests run the Python environment in the test's process, so on Windows the
#   executable gets the application manifest of the praenora tool, which allows long paths
#   (praenora_add_long_path_manifest() below).
# - TIMEOUT: the CTest timeout of each of its tests, in seconds (CTest's own default otherwise),
#   for tests that each start something slow, such as a provider that imports a Python library.
# - LIBRARY_PATH: a directory with a shared library that the executable needs (through a library
#   of LINK) and that the dynamic loader must take from there. On Linux the loader looks in the
#   caller's LD_LIBRARY_PATH before the RUNPATH of the build tree, so a library of the same name
#   (the libpython3.12.so.1.0 that actions/setup-python puts on LD_LIBRARY_PATH) wins over the one
#   the build was linked against; its tests therefore run with LD_LIBRARY_PATH set to the directory
#   alone. Windows copies the DLLs next to the executable, and macOS finds them through the rpath:
#   there it does nothing.
# - Otherwise the executable links only the shared library Praenora::Runtime.
# Either way it links praenora_test_support, GTest::gtest_main and the LINK libraries. An
# executable never links both the object library and the shared library, so LINK cannot add the
# other one. On Windows the DLLs the executable needs are copied next to it.
# AddressSanitizer on macOS keeps the globals of an unloaded (dlclose'd) instrumented library
# registered, and their redzones poisoned in its shadow memory. A library loaded later at an
# overlapping address then trips false reports, and describing them reads the unloaded library's
# metadata, which crashes the sanitizer. Tests of such builds therefore keep module libraries
# loaded (PRAENORA_DEBUG_KEEP_LIBRARIES=1); every other build still unloads them.
set(_praenora_test_environment "")
if(APPLE AND "address" IN_LIST PRAENORA_SANITIZERS)
    set(_praenora_test_environment ENVIRONMENT "PRAENORA_DEBUG_KEEP_LIBRARIES=1")
endif()
# For executables with tests of the restricted sandbox profile (SANDBOX_SKIP): CTest shows as
# skipped GoogleTest's skips (its own expression) and, by the full start of its message, a test of
# the profile in a process that runs in a sandbox already, where macOS applies no second one
# (kNestedSandboxSkip, tests/support/sandbox_support.hpp).
set(_praenora_sandbox_skip_text
    "nested sandbox: this process runs in a sandbox already, and macOS applies")
# For executables with listener tests (LISTENER_SKIP): a test where a local listener is refused, as
# in a sandbox that allows none, skips with the start of this message (kListenerRefused,
# tests/support/listener_support.hpp); with PRAENORA_TESTS_REQUIRE_LISTENERS=1 it fails in other
# words instead, which this expression does not match.
set(_praenora_listener_skip_text "local listener refused: ")
# No test exports telemetry to a collector that the caller's environment names: OTLP export is
# off (OTEL_SDK_DISABLED) for every test that can run the runtime with the environment, also
# without a test preset: the GoogleTest tests here, the CLI, install and perf tests
# (tests/cli, tests/install, tests/perf) and python.unittest. The test presets of
# CMakePresets.json set it for every test. A test of the export sets the variables it reads
# itself.
set(_praenora_no_telemetry ENVIRONMENT_MODIFICATION "OTEL_SDK_DISABLED=set:true")

# praenora_add_long_path_manifest(<target>)
#
# On Windows, adds the praenora tool's application manifest (src/cli/praenora.manifest:
# longPathAware) to the sources of the executable <target>, which the linker embeds: a test
# program that runs the Python environment in its process opens files below the environment's
# directory, whose paths may pass 260 characters. Elsewhere it does nothing.
function(praenora_add_long_path_manifest target)
    if(WIN32)
        target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src/cli/praenora.manifest")
    endif()
endfunction()

function(praenora_add_gtest name)
    cmake_parse_arguments(PARSE_ARGV 1 arg
        "WHITEBOX;NO_TESTS;SANDBOX_SKIP;LISTENER_SKIP;EMBEDS_PYTHON" "LABEL;LIBRARY_PATH;TIMEOUT"
        "SOURCES;LINK")
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR
            "praenora_add_gtest(${name}): unexpected arguments: ${arg_UNPARSED_ARGUMENTS}")
    endif()
    if(arg_NO_TESTS AND arg_LABEL)
        message(FATAL_ERROR "praenora_add_gtest(${name}): NO_TESTS registers no test to label; "
            "the caller labels the tests it registers")
    endif()
    if(NOT arg_NO_TESTS AND NOT arg_LABEL)
        message(FATAL_ERROR "praenora_add_gtest(${name}): LABEL is required")
    endif()
    if(NOT arg_SOURCES)
        message(FATAL_ERROR "praenora_add_gtest(${name}): SOURCES is required")
    endif()
    if(arg_WHITEBOX)
        set(forbidden Praenora::Runtime praenora_runtime)
    else()
        set(forbidden praenora_runtime_objects)
    endif()
    foreach(library IN LISTS arg_LINK)
        if(library IN_LIST forbidden)
            message(FATAL_ERROR "praenora_add_gtest(${name}): LINK must not contain ${library}; "
                "a test executable links either the runtime's object library (WHITEBOX) or the "
                "shared library Praenora::Runtime, never both.")
        endif()
    endforeach()

    add_executable(${name} ${arg_SOURCES})
    if(arg_WHITEBOX)
        target_link_libraries(${name} PRIVATE
            praenora_runtime_objects
            praenora_runtime_deps
            praenora_whitebox_support
            praenora_test_support)
        target_compile_definitions(${name} PRIVATE PRAENORA_RUNTIME_STATIC_DEFINE)
    else()
        target_link_libraries(${name} PRIVATE Praenora::Runtime praenora_test_support)
    endif()
    target_link_libraries(${name} PRIVATE ${arg_LINK} GTest::gtest_main)
    praenora_target_warnings(${name})
    praenora_copy_runtime_dlls(${name})
    if(arg_EMBEDS_PYTHON)
        praenora_add_long_path_manifest(${name})
    endif()

    # GoogleTest's own skips, and the messages of the skips the options name; one value.
    set(skip_texts "\\[  SKIPPED \\]")
    if(arg_SANDBOX_SKIP)
        string(APPEND skip_texts "|${_praenora_sandbox_skip_text}")
    endif()
    if(arg_LISTENER_SKIP)
        string(APPEND skip_texts "|${_praenora_listener_skip_text}")
    endif()
    set(skip "")
    if(arg_SANDBOX_SKIP OR arg_LISTENER_SKIP)
        set(skip SKIP_REGULAR_EXPRESSION "${skip_texts}")
    endif()
    # LIBRARY_PATH: where the loader finds the executable's shared library first (see above). The
    # path is one value: gtest_discover_tests() writes it into brackets, and a ';' would split it.
    set(library_path "")
    if(arg_LIBRARY_PATH AND UNIX AND NOT APPLE)
        if(arg_LIBRARY_PATH MATCHES "[];[]" OR NOT IS_DIRECTORY "${arg_LIBRARY_PATH}")
            message(FATAL_ERROR "praenora_add_gtest(${name}): LIBRARY_PATH must be an existing "
                "directory without ';', '[' or ']'; it is '${arg_LIBRARY_PATH}'")
        endif()
        if(NOT "${_praenora_test_environment}" STREQUAL "")
            message(FATAL_ERROR "praenora_add_gtest(${name}): LIBRARY_PATH and the sanitizer's "
                "ENVIRONMENT cannot both be one property")
        endif()
        set(library_path ENVIRONMENT "LD_LIBRARY_PATH=${arg_LIBRARY_PATH}")
    endif()
    set(timeout "")
    if(arg_TIMEOUT)
        set(timeout TIMEOUT ${arg_TIMEOUT})
    endif()
    if(NOT arg_NO_TESTS)
        gtest_discover_tests(${name}
            DISCOVERY_MODE PRE_TEST
            PROPERTIES LABELS ${arg_LABEL} ${_praenora_test_environment} ${library_path} ${skip}
                ${_praenora_no_telemetry} ${timeout})
    endif()
endfunction()

praenora_add_gtest(praenora_unit_tests LABEL unit WHITEBOX
    SOURCES
        unit/version_test.cpp
        unit/sdk_abi_test.cpp
        unit/sdk_abi_c99_check.c
        unit/provider_abi_test.cpp
        unit/provider_abi_c99_check.c
        unit/simulation_abi_test.cpp
        unit/simulation_c99_check.c
        unit/model_conversion_abi_test.cpp
        unit/model_conversion_c99_check.c
        unit/sim_core_abi_test.cpp
        unit/sim_core_c99_check.c
        unit/sim_core_request_test.cpp
        ../src/providers/common/sim_core_request.hpp
        unit/sim_core_documents_test.cpp
        ../src/providers/sim-core/sim_core_documents.hpp
        ../src/providers/sim-core/sim_core_documents.cpp
        unit/python_abi_test.cpp
        unit/python_c99_check.c
        unit/array_store_abi_test.cpp
        unit/array_store_c99_check.c
        unit/array_store_cells_test.cpp
        unit/array_store_documents_test.cpp
        unit/array_store_failure_test.cpp
        unit/array_store_files_test.cpp
        unit/array_store_metadata_test.cpp
        unit/array_store_service_test.cpp
        unit/array_store_view_test.cpp
        unit/antimony_source_checks_test.cpp
        ../src/providers/antimony/source_checks.hpp
        ../src/providers/antimony/source_checks.cpp
        ../src/providers/common/antimony_import_check.hpp
        unit/sdk_adapter_test.cpp
        unit/sdk_array_store_test.cpp
        unit/sdk_href_test.cpp
        unit/sdk_testkit_test.cpp
        unit/sdk_windows_macros_test.cpp
        unit/python_module_adapter_test.cpp
        unit/error_test.cpp
        unit/core_test.cpp
        unit/document_test.cpp
        unit/schema_test.cpp
        unit/logging_test.cpp
        unit/config_test.cpp
        unit/csv_test.cpp
        unit/input_source_test.cpp
        unit/target_descriptor_test.cpp
        unit/descriptor_source_test.cpp
        unit/fingerprint_test.cpp
        unit/metrics_test.cpp
        unit/status_file_test.cpp
        unit/locale_test.cpp
        unit/runtime_context_test.cpp
        unit/run_record_test.cpp
        unit/timing_writer_test.cpp
        unit/path_anchors_test.cpp
        unit/library_gate_test.cpp
        unit/channel_test.cpp
        unit/timing_report_test.cpp
        unit/compiled_model_store_test.cpp
        unit/output_sink_test.cpp
        unit/service_timing_test.cpp
        unit/sandbox_test.cpp
        unit/otlp_settings_test.cpp
        unit/otlp_json_test.cpp
        unit/otlp_exporter_test.cpp
        unit/otlp_runtime_test.cpp
    LINK Praenora::ModuleSDK praenora_array_store_common)
# sdk_abi_c99_check.c, simulation_c99_check.c, model_conversion_c99_check.c, sim_core_c99_check.c,
# python_c99_check.c, array_store_c99_check.c and provider_abi_c99_check.c prove that the SDK's C
# headers (those of the simulation, model conversion, simulation core, Python and array store
# services included) and the provider interface header are valid C99.
set_target_properties(praenora_unit_tests PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
# The antimony provider's rules that read a source's text alone need no engine: their source file
# is compiled into the unit tests of every build (unit/antimony_source_checks_test.cpp). The request
# checks that every provider of the simulation core service shares are a header, tested in every
# build (unit/sim_core_request_test.cpp), and so are the documents of the provider sim-core's glue,
# which need no Python (unit/sim_core_documents_test.cpp). What the providers of the array store
# service share is a library (src/providers/common/array_store).
target_include_directories(praenora_unit_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src/providers/antimony"
    "${PROJECT_SOURCE_DIR}/src/providers/common"
    "${PROJECT_SOURCE_DIR}/src/providers/sim-core")
# The unit tests embed two fixture schemas of their own (praenora_test_find_resource()), beside the
# runtime's embedded resources.
# The fingerprint tests resolve and hash the fixture modules and providers (without loading them).
add_dependencies(praenora_unit_tests praenora_test_modules praenora_test_providers)
praenora_embed_resources(TARGET praenora_unit_tests NAME praenora_test
    BASE_DIR "${PROJECT_SOURCE_DIR}/tests/fixtures/documents"
    FILES
        schema-registry/sample.0.1.schema.json
        schema-registry/sample.0.2.schema.json)

# The one executable compiled as C++20, which deprecates std::filesystem::u8path: the SDK's
# href.hpp compiles there without warnings, so a module built as C++20 with warnings as errors can
# include it, and its reads of a non-ASCII path work (unit/sdk_href_cxx20_test.cpp); and so does
# array_store.hpp.
praenora_add_gtest(praenora_sdk_cxx20_tests LABEL unit
    SOURCES unit/sdk_href_cxx20_test.cpp
    LINK Praenora::ModuleSDK)
set_target_properties(praenora_sdk_cxx20_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

# The SDK's eigen.hpp, in a build that finds Eigen (PRAENORA_TEST_EIGEN, above): the one test
# executable that uses it (unit/sdk_eigen_test.cpp).
if(PRAENORA_TEST_EIGEN)
    praenora_add_gtest(praenora_sdk_eigen_tests LABEL unit
        SOURCES unit/sdk_eigen_test.cpp
        LINK Praenora::ModuleSDK Eigen3::Eigen)
endif()

praenora_add_gtest(praenora_protocol_tests LABEL protocol WHITEBOX
    SOURCES
        protocol/schemas_test.cpp
        protocol/catalog_test.cpp
        protocol/cycles_test.cpp
        protocol/graph_test.cpp
        protocol/graph_export_test.cpp)
# The committed AsyncAPI documents against the official AsyncAPI 3.0.0 JSON Schema
# (protocol/asyncapi_official_schema_test.cpp), in an executable of their own that every build
# compiles. Its tests are registered, with the label protocol, only when PRAENORA_ASYNCAPI_SCHEMA
# names a local copy of that schema, which the build never downloads; CTest then gives them the
# copy's path in the environment variable PRAENORA_TEST_ASYNCAPI_SCHEMA. They load no module
# library, so they need no PRAENORA_DEBUG_KEEP_LIBRARIES.
praenora_add_gtest(praenora_asyncapi_official_schema_tests NO_TESTS WHITEBOX
    SOURCES protocol/asyncapi_official_schema_test.cpp)
if(NOT PRAENORA_ASYNCAPI_SCHEMA STREQUAL "")
    # cmake_path() reads the value as one path (file(TO_CMAKE_PATH) reads it as a search path and
    # splits it at ':' on Linux and macOS); on Windows it turns backslashes into '/'. A ';', '['
    # or ']' would split, or stop splitting, the CMake lists below, and gtest_discover_tests()
    # writes the values into brackets ([[...]]).
    cmake_path(SET _praenora_asyncapi_schema NORMALIZE "${PRAENORA_ASYNCAPI_SCHEMA}")
    if(NOT IS_ABSOLUTE "${_praenora_asyncapi_schema}" OR NOT EXISTS "${_praenora_asyncapi_schema}"
            OR IS_DIRECTORY "${_praenora_asyncapi_schema}"
            OR _praenora_asyncapi_schema MATCHES "[];[]")
        message(FATAL_ERROR "PRAENORA_ASYNCAPI_SCHEMA must be the absolute path, without ';', '[' "
            "or ']', of a copy of the official AsyncAPI 3.0.0 JSON Schema (docs/testing.md); it "
            "is '${PRAENORA_ASYNCAPI_SCHEMA}'")
    endif()
    # Each property holds one value: gtest_discover_tests() before CMake 3.31 splits a property's
    # list value into separate arguments.
    set(_praenora_asyncapi_properties LABELS protocol
        ENVIRONMENT "PRAENORA_TEST_ASYNCAPI_SCHEMA=${_praenora_asyncapi_schema}")
    gtest_discover_tests(praenora_asyncapi_official_schema_tests
        DISCOVERY_MODE PRE_TEST
        PROPERTIES ${_praenora_asyncapi_properties})
endif()
# The committed AsyncAPI documents through the official AsyncAPI parser, @asyncapi/parser, which
# Node.js runs with protocol/asyncapi_parser_check.cjs. Its two checks are registered, with the
# label protocol, only when PRAENORA_ASYNCAPI_PARSER names a directory into which that parser is
# installed (it holds node_modules/@asyncapi/parser), which the build never downloads:
# asyncapi.parser.accepts_committed_documents (each document parses, with only the diagnostics the
# script records) and asyncapi.parser.refuses_broken_copies. Both first check the parser's version.
# The path reaches Node.js as one argument, but a ';' is refused: CMake reads a PATH value given
# on the command line without a type as a list, and makes each element absolute, so such a value
# reaches this file broken. Node.js is looked for where find_program() looks, the bin directories
# of CMAKE_PREFIX_PATH before the PATH. The caller's NODE_OPTIONS and NODE_PATH cannot change what
# Node.js loads.
if(NOT PRAENORA_ASYNCAPI_PARSER STREQUAL "")
    cmake_path(SET _praenora_asyncapi_parser NORMALIZE "${PRAENORA_ASYNCAPI_PARSER}")
    if(NOT IS_ABSOLUTE "${_praenora_asyncapi_parser}" OR _praenora_asyncapi_parser MATCHES ";"
            OR NOT EXISTS
            "${_praenora_asyncapi_parser}/node_modules/@asyncapi/parser/package.json")
        message(FATAL_ERROR "PRAENORA_ASYNCAPI_PARSER must be the absolute path, without ';', of "
            "a directory into which @asyncapi/parser is installed, one that holds "
            "node_modules/@asyncapi/parser (docs/testing.md); it is '${PRAENORA_ASYNCAPI_PARSER}'")
    endif()
    find_program(PRAENORA_NODE_EXECUTABLE NAMES node nodejs
        DOC "With PRAENORA_ASYNCAPI_PARSER: the Node.js that runs the official AsyncAPI parser")
    if(PRAENORA_NODE_EXECUTABLE MATCHES "-NOTFOUND$")
        message(FATAL_ERROR "PRAENORA_ASYNCAPI_PARSER needs Node.js, and no node was found: "
            "name it with PRAENORA_NODE_EXECUTABLE (docs/testing.md)")
    elseif(NOT EXISTS "${PRAENORA_NODE_EXECUTABLE}" OR IS_DIRECTORY "${PRAENORA_NODE_EXECUTABLE}")
        message(FATAL_ERROR "PRAENORA_ASYNCAPI_PARSER needs Node.js, and PRAENORA_NODE_EXECUTABLE "
            "is '${PRAENORA_NODE_EXECUTABLE}', which names no file: name Node.js there, or unset "
            "it (-UPRAENORA_NODE_EXECUTABLE) to search again (docs/testing.md)")
    endif()
    foreach(_praenora_check IN ITEMS accepts_committed_documents refuses_broken_copies)
        add_test(NAME asyncapi.parser.${_praenora_check}
            COMMAND "${PRAENORA_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/protocol/asyncapi_parser_check.cjs"
                ${_praenora_check} "${_praenora_asyncapi_parser}"
                "${PROJECT_SOURCE_DIR}/spec/asyncapi")
        set_tests_properties(asyncapi.parser.${_praenora_check} PROPERTIES
            LABELS protocol
            TIMEOUT 120
            ENVIRONMENT_MODIFICATION "NODE_OPTIONS=unset:;NODE_PATH=unset:")
    endforeach()
endif()

praenora_add_gtest(praenora_negative_tests LABEL negative WHITEBOX
    SOURCES
        negative/graph_negative_test.cpp
        negative/manifest_negative_test.cpp
        negative/provider_manifest_negative_test.cpp
        negative/compat_test.cpp
        negative/config_negative_test.cpp
        negative/validation_test.cpp
        negative/service_validation_test.cpp
        negative/isolation_validation_test.cpp)
# The validation tests resolve and check the fixture modules and providers (without loading them);
# the provider load failures load fixture providers that break the provider interface.
add_dependencies(praenora_negative_tests praenora_test_modules praenora_test_providers)

# Contract tests: manifests and discovery, the loader, module instances, the engine and the
# contract checks, through the real loader and the fixture modules; and the service checks of the
# simulation service (contract/simulation_service_checks.hpp), of the model conversion service
# (contract/model_conversion_service_checks.hpp), of the simulation core service
# (contract/sim_core_service_checks.hpp) and of the array store service
# (contract/array_store_service_checks.hpp), one instantiation per provider.
praenora_add_gtest(praenora_contract_tests LABEL contract WHITEBOX
    SOURCES
        contract/discovery_test.cpp
        contract/loader_test.cpp
        contract/provider_discovery_test.cpp
        contract/provider_loader_test.cpp
        contract/instance_contract_test.cpp
        contract/engine_test.cpp
        contract/service_run_test.cpp
        contract/module_check_test.cpp
        contract/simulation_service_checks.hpp
        contract/simulation_service_checks.cpp
        contract/simulation_service_test.cpp
        contract/model_conversion_service_checks.hpp
        contract/model_conversion_service_checks.cpp
        contract/model_conversion_service_test.cpp
        contract/sim_core_service_checks.hpp
        contract/sim_core_service_checks.cpp
        contract/sim_core_service_test.cpp
        contract/array_store_service_checks.hpp
        contract/array_store_service_checks.cpp
        contract/array_store_service_test.cpp
        contract/sdk_array_store_test.cpp)
# The service checks compare a provider's refusals with the request checks that all providers of the
# simulation core service share (src/providers/common/sim_core_request.hpp).
target_include_directories(praenora_contract_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src/providers/common")
target_compile_definitions(praenora_contract_tests PRIVATE
    "PRAENORA_TEST_LAYOUTS_DIR=\"${PRAENORA_TEST_LAYOUTS_DIR}\"")
add_dependencies(praenora_contract_tests praenora_test_modules praenora_test_providers)
# The contract checks are also run against the example modules, when they are built.
if(PRAENORA_BUILD_EXAMPLES)
    target_compile_definitions(praenora_contract_tests PRIVATE PRAENORA_TEST_WITH_EXAMPLES)
    add_dependencies(praenora_contract_tests praenora_example_modules)
endif()
# With the roadrunner provider (PRAENORA_WITH_ROADRUNNER): the service checks against it, with two
# SBML models (contract/simulation_service_roadrunner_test.cpp), and what it does beyond them
# (contract/roadrunner_provider_test.cpp). PRAENORA_TEST_ROADRUNNER_MANIFEST names its manifest.
if(PRAENORA_WITH_ROADRUNNER)
    target_sources(praenora_contract_tests PRIVATE
        contract/simulation_service_roadrunner_test.cpp
        contract/roadrunner_provider_test.cpp)
    set(_praenora_roadrunner_manifest
        "$<GENEX_EVAL:$<TARGET_PROPERTY:praenora_provider_roadrunner,PRAENORA_PROVIDER_MANIFEST>>")
    target_compile_definitions(praenora_contract_tests PRIVATE
        "PRAENORA_TEST_ROADRUNNER_MANIFEST=\"${_praenora_roadrunner_manifest}\"")
    add_dependencies(praenora_contract_tests praenora_provider_roadrunner)
    # The provider's engine code itself, compiled into a test of its own with the provider's
    # definitions (contract/roadrunner_engine_test.cpp): models loaded from their saved states, as
    # the shared compiled models keep them, are the models compiled from their texts.
    praenora_add_gtest(praenora_roadrunner_engine_tests LABEL contract
        SOURCES
            contract/roadrunner_engine_test.cpp
            ../src/providers/roadrunner/engine.cpp
            ../src/providers/roadrunner/documents.cpp
        LINK praenora_provider_interface praenora_roadrunner_engine nlohmann_json::nlohmann_json)
    target_include_directories(praenora_roadrunner_engine_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/src/providers/roadrunner")
    target_compile_definitions(praenora_roadrunner_engine_tests PRIVATE
        "$<TARGET_PROPERTY:praenora_provider_roadrunner,COMPILE_DEFINITIONS>")
endif()
# With the antimony provider (PRAENORA_WITH_ANTIMONY): the service checks of the model conversion
# service against it, with the models of fixtures/models/antimony and fixtures/models/sbml
# (contract/model_conversion_service_antimony_test.cpp), and what it does beyond them
# (contract/antimony_provider_test.cpp). PRAENORA_TEST_ANTIMONY_MANIFEST names its manifest; the
# versions are those the build's probe had the libraries report (cmake/PraenoraAntimony.cmake).
if(PRAENORA_WITH_ANTIMONY)
    target_sources(praenora_contract_tests PRIVATE
        contract/model_conversion_service_antimony_test.cpp
        contract/antimony_provider_test.cpp)
    set(_praenora_antimony_manifest
        "$<GENEX_EVAL:$<TARGET_PROPERTY:praenora_provider_antimony,PRAENORA_PROVIDER_MANIFEST>>")
    target_compile_definitions(praenora_contract_tests PRIVATE
        "PRAENORA_TEST_ANTIMONY_MANIFEST=\"${_praenora_antimony_manifest}\""
        "PRAENORA_TEST_ANTIMONY_VERSION=\"${PRAENORA_ANTIMONY_VERSION}\""
        "PRAENORA_TEST_ANTIMONY_LIBSBML_VERSION=\"${PRAENORA_ANTIMONY_LIBSBML_VERSION}\""
        "PRAENORA_TEST_SBMLNETWORK_VERSION=\"${PRAENORA_SBMLNETWORK_VERSION}\"")
    add_dependencies(praenora_contract_tests praenora_provider_antimony)
endif()
# With the tensorstore provider (PRAENORA_WITH_TENSORSTORE): the service checks of the array store
# service against it (contract/array_store_service_tensorstore_test.cpp), and what it does beyond
# them (contract/tensorstore_provider_test.cpp). PRAENORA_TEST_TENSORSTORE_MANIFEST names its
# manifest.
if(PRAENORA_WITH_TENSORSTORE)
    target_sources(praenora_contract_tests PRIVATE
        contract/array_store_service_tensorstore_test.cpp
        contract/tensorstore_provider_test.cpp)
    set(_praenora_tensorstore_manifest
        "$<GENEX_EVAL:$<TARGET_PROPERTY:praenora_provider_tensorstore,PRAENORA_PROVIDER_MANIFEST>>")
    target_compile_definitions(praenora_contract_tests PRIVATE
        "PRAENORA_TEST_TENSORSTORE_MANIFEST=\"${_praenora_tensorstore_manifest}\""
        "PRAENORA_TEST_TENSORSTORE_VERSION=\"${PRAENORA_TENSORSTORE_VERSION}\"")
    add_dependencies(praenora_contract_tests praenora_provider_tensorstore)
endif()

# Lifecycle tests: call order, cleanup, timeouts and cancellation of module instances, calls into
# one library from instances of several loads of it, and the runtime services an instance is
# served.
praenora_add_gtest(praenora_lifecycle_tests LABEL lifecycle WHITEBOX
    SOURCES
        lifecycle/instance_test.cpp
        lifecycle/library_sharing_test.cpp
        lifecycle/service_visibility_test.cpp)
add_dependencies(praenora_lifecycle_tests praenora_test_modules praenora_test_providers)

# Isolation tests (label isolation): child processes, the module host and module instances in it
# (tests/isolation).
add_subdirectory(isolation)

# Integration tests: the public API through the shared library only, with the fixture modules and
# the test catalog (integration/api_test.cpp), steps in module hosts
# (integration/isolation_test.cpp), where the time of a run goes (integration/timings_test.cpp),
# runs that use the simulation core service (integration/sim_core_run_test.cpp) or the array store
# service (integration/array_store_run_test.cpp) and, when the examples are built, the example
# workflow end to end (integration/example_test.cpp), in module hosts too
# (integration/isolation_example_test.cpp).
set(_praenora_integration_sources integration/api_test.cpp integration/isolation_test.cpp
    integration/timings_test.cpp integration/sim_core_run_test.cpp
    integration/array_store_run_test.cpp)
if(PRAENORA_BUILD_EXAMPLES)
    list(APPEND _praenora_integration_sources integration/example_test.cpp
        integration/isolation_example_test.cpp)
endif()
# Without PRAENORA_WITH_PYTHON_ENVIRONMENT, a Python fixture module's step has no provider of
# praenora.python@0, which validation refuses (integration/python_module_validation_test.cpp); with
# it, the build tree's provider python is always found, and praenora_python_module_tests below has
# the Python modules' tests.
if(NOT PRAENORA_WITH_PYTHON_ENVIRONMENT)
    list(APPEND _praenora_integration_sources integration/python_module_validation_test.cpp)
endif()
# The tests of the timing profile check its SHA-256 with the runtime's own implementation
# (core/sha256.cpp, which needs no other part of the runtime), compiled into the executable: only
# those two sources see the runtime's internal headers.
list(APPEND _praenora_integration_sources ../src/runtime/core/sha256.cpp)
praenora_add_gtest(praenora_integration_tests LABEL integration SANDBOX_SKIP
    SOURCES ${_praenora_integration_sources})
set_source_files_properties(integration/timings_test.cpp ../src/runtime/core/sha256.cpp
    PROPERTIES INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/src/runtime")
# The build's document formats, "<kind>=<version>" pairs separated by ','.
list(JOIN PRAENORA_FORMAT_VERSIONS "," _praenora_format_versions)
target_compile_definitions(praenora_integration_tests PRIVATE
    "PRAENORA_TEST_RUNTIME_VERSION=\"${PRAENORA_RUNTIME_VERSION}\""
    "PRAENORA_TEST_FORMAT_VERSIONS=\"${_praenora_format_versions}\""
    "PRAENORA_TEST_PLATFORM=\"${PRAENORA_PLATFORM}\""
    "PRAENORA_TEST_BUILD_TYPE=\"$<CONFIG>\""
    "PRAENORA_EXAMPLE_WORKFLOW_DIR=\"${PROJECT_SOURCE_DIR}/examples/workflows/estimate-predict\""
    "PRAENORA_TEST_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/fixtures/golden\"")
add_dependencies(praenora_integration_tests praenora_test_modules praenora_test_providers)
if(PRAENORA_BUILD_EXAMPLES)
    add_dependencies(praenora_integration_tests praenora_example_modules)
endif()
if(NOT PRAENORA_WITH_PYTHON_ENVIRONMENT)
    target_compile_definitions(praenora_integration_tests PRIVATE
        "PRAENORA_TEST_PYTHON_MODULES_DIR=\"${PRAENORA_TEST_PYTHON_MODULES_DIR}\"")
    add_dependencies(praenora_integration_tests praenora_test_python_modules)
endif()
# The module host, which the runtime starts for the steps in process mode.
if(TARGET praenora_module_host)
    add_dependencies(praenora_integration_tests praenora_module_host)
endif()
# With the roadrunner provider, the build tree's runtime finds it without a provider path; so it
# does the antimony provider and the tensorstore provider.
if(PRAENORA_WITH_ROADRUNNER)
    target_compile_definitions(praenora_integration_tests PRIVATE PRAENORA_TEST_WITH_ROADRUNNER)
    add_dependencies(praenora_integration_tests praenora_provider_roadrunner)
endif()
if(PRAENORA_WITH_ANTIMONY)
    target_compile_definitions(praenora_integration_tests PRIVATE PRAENORA_TEST_WITH_ANTIMONY)
    add_dependencies(praenora_integration_tests praenora_provider_antimony)
endif()
if(PRAENORA_WITH_TENSORSTORE)
    target_compile_definitions(praenora_integration_tests PRIVATE PRAENORA_TEST_WITH_TENSORSTORE)
    add_dependencies(praenora_integration_tests praenora_provider_tensorstore)
endif()
if(PRAENORA_TEST_EIGEN)
    target_compile_definitions(praenora_integration_tests PRIVATE PRAENORA_TEST_WITH_EIGEN)
endif()

# The control API's server core (src/server), through the shared library: addresses, scopes,
# tokens and the Host check, every route's answer over a fake run source, the HTTP statuses of
# errors, the Prometheus text, and the runs of both modes with the fixture modules (the output
# and configuration roots, deleting, shutdown, queries racing them, and the results of a run as
# `praenora run` gives them, with the example workflow when the examples are built), all without
# sockets (label unit). The OpenAPI document and its committed copy spec/openapi/ have an
# executable of their own (label protocol).
if(TARGET praenora_server)
    praenora_add_gtest(praenora_server_tests LABEL unit
        SOURCES
            server/server_fixtures.hpp
            server/address_test.cpp
            server/tokens_test.cpp
            server/prometheus_test.cpp
            server/control_api_test.cpp
            server/run_registry_test.cpp
        LINK praenora_server nlohmann_json::nlohmann_json)
    add_dependencies(praenora_server_tests praenora_test_modules)
    if(PRAENORA_BUILD_EXAMPLES)
        set(_praenora_example_workflow "${PROJECT_SOURCE_DIR}/examples/workflows/estimate-predict")
        target_compile_definitions(praenora_server_tests PRIVATE
            "PRAENORA_TEST_EXAMPLE_WORKFLOW_DIR=\"${_praenora_example_workflow}\"")
        add_dependencies(praenora_server_tests praenora_example_modules)
    endif()
    praenora_add_gtest(praenora_openapi_tests LABEL protocol
        SOURCES protocol/openapi_test.cpp
        LINK praenora_server nlohmann_json::nlohmann_json)
endif()

# Listener tests (label server): tests that open local listeners, under the rules of
# docs/testing.md#listeners, and skip where one is refused (LISTENER_SKIP). The OTLP export against
# a fake collector of the test's own (tests/telemetry): the HTTP client (statuses, headers,
# Retry-After, a refused port, a collector that never answers), the exporter's retry with it, and
# runs that export, the example workflow's when the examples are built (with a step in a module
# host where there are module hosts), a collector that fails or never answers, and the same results
# with and without the export.
praenora_add_gtest(praenora_otlp_listener_tests LABEL server WHITEBOX LISTENER_SKIP
    SOURCES telemetry/otlp_listener_test.cpp
    LINK praenora_httplib)
add_dependencies(praenora_otlp_listener_tests praenora_test_modules)
if(PRAENORA_BUILD_EXAMPLES)
    set(_praenora_example_workflow "${PROJECT_SOURCE_DIR}/examples/workflows/estimate-predict")
    target_compile_definitions(praenora_otlp_listener_tests PRIVATE
        "PRAENORA_TEST_EXAMPLE_WORKFLOW_DIR=\"${_praenora_example_workflow}\"")
    add_dependencies(praenora_otlp_listener_tests praenora_example_modules)
endif()
if(TARGET praenora_module_host)
    add_dependencies(praenora_otlp_listener_tests praenora_module_host)
endif()

# The control API's listener and client (src/server) over real connections, in the test's own
# process (server/listener_test.cpp: TCP and, on POSIX, Unix sockets, the limits, stopping, queries
# racing a DELETE and a shutdown, the client), and, on POSIX, the praenora tool as a server, end to
# end, started by the test (server/tool_listener_test.cpp: run --listen, serve, status --server,
# signals, and the same results with and without a listener, the example workflow's when the
# examples are built). Label server, as listener tests are.
if(TARGET praenora_server AND TARGET praenora_cli)
    set(_praenora_server_listener_sources
        server/server_fixtures.hpp server/listener_fixtures.hpp server/listener_test.cpp)
    if(NOT WIN32)
        list(APPEND _praenora_server_listener_sources server/tool_listener_test.cpp)
    endif()
    praenora_add_gtest(praenora_server_listener_tests LABEL server LISTENER_SKIP
        SOURCES ${_praenora_server_listener_sources}
        LINK praenora_server praenora_httplib nlohmann_json::nlohmann_json)
    target_compile_definitions(praenora_server_listener_tests PRIVATE
        "PRAENORA_TEST_TOOL=\"$<TARGET_FILE:praenora_cli>\"")
    add_dependencies(praenora_server_listener_tests praenora_cli praenora_test_modules)
    if(PRAENORA_BUILD_EXAMPLES)
        set(_praenora_example_workflow "${PROJECT_SOURCE_DIR}/examples/workflows/estimate-predict")
        target_compile_definitions(praenora_server_listener_tests PRIVATE
            "PRAENORA_TEST_EXAMPLE_WORKFLOW_DIR=\"${_praenora_example_workflow}\"")
        add_dependencies(praenora_server_listener_tests praenora_example_modules)
    endif()
endif()

# CLI tests (label cli): the praenora tool, run through tests/cli/run_cli.cmake, and that driver
# itself.
if(TARGET praenora_cli)
    add_subdirectory(cli)
endif()

# Python tests (label python): the praenora.runtime package and its extension, run by the
# interpreter (tests/python).
if(TARGET praenora_python_bindings)
    add_subdirectory(python)
endif()

# Install test (label install): the installation, used from outside the build (tests/install).
# Only a build with install rules has it.
if(PRAENORA_INSTALL_RULES)
    add_subdirectory(install)
endif()

# Provider libraries as built files (label contract): their exported symbols, and the same results
# in two processes (tests/providers).
add_subdirectory(providers)

# Performance probe (label perf): praenora_perf and its four report-only runs, three on Windows,
# which has no module host (tests/perf).
add_subdirectory(perf)

# Documentation test (label docs): the documentation checked against the source tree (tests/docs).
add_subdirectory(docs)

# Tool tests (label tools): tools/migrate_schemas_to_2020_12.py and the schemas it wrote
# (tests/tools).
add_subdirectory(tools)

# CI tooling tests (label ci): the script that fetches a pinned dependency bundle, run on fake
# archives from file:// URLs, and the workflow checked against the pin and the CI presets
# (tests/ci).
add_subdirectory(ci)

# The directory digest of the Python sources (cmake/PraenoraPythonDigest.cmake, installed with the
# package), checked against a value computed by hand. It needs no Python and no option.
add_test(NAME python.digest_cmake
    COMMAND "${CMAKE_COMMAND}"
        "-DPRAENORA_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DPRAENORA_WORK_DIR=${PROJECT_BINARY_DIR}/tests/cmake"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_python_digest.cmake")
set_tests_properties(python.digest_cmake PROPERTIES
    LABELS unit
    TIMEOUT 60)

# The version file of the installed CMake package (cmake/PraenoraConfigVersion.cmake.in and the two
# files that cmake/PraenoraInstall.cmake writes beside it, in the build tree's cmake/): a request
# for one version accepts this build's major and minor alone, a request for a version range every
# version in it, and a request for no version any; each refuses another pointer size in a consumer
# that has enabled C or C++, and none reads an uninitialized variable
# (cmake/check_package_version.cmake, which configures the tiny project cmake/package-version with
# the build's generator). Only a build with install rules writes the files.
if(PRAENORA_INSTALL_RULES)
    add_test(NAME cmake.package_version
        COMMAND "${CMAKE_COMMAND}"
            "-DPRAENORA_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
            "-DPRAENORA_WORK_DIR=${PROJECT_BINARY_DIR}/tests/cmake/package-version"
            "-DPACKAGE_DIR=${PROJECT_BINARY_DIR}/cmake"
            "-DVERSION=${PROJECT_VERSION}"
            "-DSIZEOF_VOID_P=${CMAKE_SIZEOF_VOID_P}"
            "-DGENERATOR=${CMAKE_GENERATOR}"
            "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
            "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
            "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_package_version.cmake")
    set_tests_properties(cmake.package_version PROPERTIES
        LABELS unit
        TIMEOUT 120)
endif()

# praenora_add_python_provider() (cmake/PraenoraPythonProvider.cmake, internal): the engine object
# it composes from ENGINE_JSON as written, the JSON string literals of its environment files, and
# the arguments it refuses before it builds anything; and the path at which the installed programs
# find the provider python's environment file (praenora_python_environment_file_from(),
# cmake/PraenoraProvider.cmake) (cmake/check_python_provider.cmake, in script mode). It needs no
# Python and no option.
add_test(NAME python.provider_cmake
    COMMAND "${CMAKE_COMMAND}"
        "-DPRAENORA_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_python_provider.cmake")
set_tests_properties(python.provider_cmake PROPERTIES
    LABELS unit
    TIMEOUT 120)

# praenora_add_python_module() stops the configuration when SELF_TEST and the manifest disagree,
# and for a class outside the sources (cmake/check_python_module_template.cmake, which configures
# the tiny project cmake/python-module-template with the build's generator and compiler). It needs
# no Python and no option.
add_test(NAME python.module_template_check
    COMMAND "${CMAKE_COMMAND}"
        "-DPRAENORA_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DPRAENORA_WORK_DIR=${PROJECT_BINARY_DIR}/tests/cmake/python-module-template"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
        "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_python_module_template.cmake")
set_tests_properties(python.module_template_check PROPERTIES
    LABELS unit
    TIMEOUT 300)

# The pure-Python package praenora.sdk (tests/python_sdk) and the pure-Python adapter of the
# provider sim-core (tests/python_sim_core, against stub libraries), tested with the environment's
# interpreter when the tree has the environment, and with the interpreter of the Python bindings
# when they are built.
if(PRAENORA_WITH_PYTHON_ENVIRONMENT OR TARGET praenora_python_bindings)
    add_subdirectory(python_sdk)
    add_subdirectory(python_sim_core)
endif()

# The Python core (src/providers/python), white-box, with the environment the build uses: the
# executable links the core and calls its C interface (unit/python_core_test.cpp, with the fixture
# classes of fixtures/python-core), and compiles the core's directory digest, which the core does
# not export, to compare it with the CMake function's (unit/python_digest_test.cpp). It embeds
# Python, so it exists only with the environment. It links the core, and so libpython, through the
# dynamic loader, which no provider loader (src/providers/python/common/loader.cpp) steers to the
# environment's libpython by its path, as it does for every other test: on Linux its tests run with
# LD_LIBRARY_PATH set to that library's directory (LIBRARY_PATH above). Otherwise a libpython of the
# same name on the caller's LD_LIBRARY_PATH, such as the one of actions/setup-python, is loaded
# instead, and starts the environment's standard library without the modules that the
# environment's own libpython has built in (_struct, for one). It links libpython itself too: the
# tests of service calls ask PyGILState_Check() whether the interpreter's lock is held.
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    get_filename_component(_praenora_python_library_directory
        "${PraenoraRuntimePyenv_PYTHON_LIBRARY}" DIRECTORY)
    praenora_add_gtest(praenora_python_core_tests LABEL unit EMBEDS_PYTHON
        LIBRARY_PATH "${_praenora_python_library_directory}"
        SOURCES
            unit/python_core_test.cpp
            unit/python_digest_test.cpp
            ../src/providers/python/core/digest.hpp
            ../src/providers/python/core/digest.cpp
            ../src/runtime/core/sha256.cpp
        LINK praenora_python_core praenora_provider_interface praenora_libpython)
    target_include_directories(praenora_python_core_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/src/providers/python/core"
        "${PROJECT_SOURCE_DIR}/src/runtime")
    # The digest that praenora_python_directory_digest() gives the digest fixture, which the C++
    # digest must equal.
    praenora_python_directory_digest(_praenora_python_fixture_digest
        ROOT "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/python-digest"
        GLOB_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/python-digest")
    # The environment's facts, and the build identity the core reports (a property of its target).
    set(_praenora_python_lock "${PRAENORA_PYTHON_ENVIRONMENT_LOCK_SHA256}")
    set(_praenora_python_build_id
        "$<TARGET_PROPERTY:praenora_python_core,PRAENORA_PYTHON_CORE_BUILD_ID>")
    target_compile_definitions(praenora_python_core_tests PRIVATE
        PRAENORA_PYTHON_CORE_LINKED
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_DIR=\"${PRAENORA_PYTHON_ENVIRONMENT_DIR}\""
        "PRAENORA_TEST_PYTHON_EXECUTABLE=\"${PRAENORA_PYTHON_ENVIRONMENT_EXECUTABLE}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_VERSION=\"${PRAENORA_PYTHON_ENVIRONMENT_VERSION}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_PACKAGE=\"${PRAENORA_PYTHON_ENVIRONMENT_PACKAGE}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_LOCK_SHA256=\"${_praenora_python_lock}\""
        "PRAENORA_TEST_PYTHON_VERSION=\"${PRAENORA_PYTHON_VERSION}\""
        "PRAENORA_TEST_PYTHON_DIGEST_OF_FIXTURE=\"${_praenora_python_fixture_digest}\""
        "PRAENORA_TEST_PYTHON_CORE_BUILD_ID=\"${_praenora_python_build_id}\""
        "PRAENORA_TEST_PYTHON_SDK_DIR=\"$<TARGET_FILE_DIR:praenora_python_core>/python\"")
endif()

# The provider python (src/providers/python/provider) and the start of the providers that run
# Python, with the environment the build uses. praenora_python_provider_tests (label contract,
# white-box: the runtime's provider loader) loads the build tree's provider and calls the table of
# praenora.python@0, and loads the fixture provider test-python-echo, whose table of test.echo@0 is
# implemented by a Python class (contract/python_provider_test.cpp); and runs praenora.sdk's classes
# for praenora.array-store@0 against the providers of that service that the tree has
# (contract/python_array_store_test.cpp).
# praenora_python_negative_tests (label negative) starts edited copies of the provider's
# directory, each in a process of its own, with the helper program praenora_python_start_probe
# and, for a core of another build, praenora_fake_python_core, a fake with the core's interface
# built under the core's file name (negative/python_environment_test.cpp). Both exist only with
# the environment.
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    set(_praenora_python_manifest
        "$<GENEX_EVAL:$<TARGET_PROPERTY:praenora_provider_python,PRAENORA_PROVIDER_MANIFEST>>")
    string(REPLACE "\"" "\\\"" _praenora_python_engine_literal "${PRAENORA_PYTHON_ENGINE_JSON}")
    set(_praenora_python_echo_manifest
        "${PRAENORA_TEST_PROVIDERS_DIR}/test-python-echo/test-python-echo.provider.json")
    praenora_add_gtest(praenora_python_provider_tests LABEL contract WHITEBOX EMBEDS_PYTHON
        SOURCES
            contract/python_provider_test.cpp
            contract/python_array_store_test.cpp)
    target_compile_definitions(praenora_python_provider_tests PRIVATE
        "PRAENORA_TEST_PYTHON_PROVIDER_MANIFEST=\"${_praenora_python_manifest}\""
        "PRAENORA_TEST_PYTHON_ENGINE_JSON=\"${_praenora_python_engine_literal}\""
        "PRAENORA_TEST_PYTHON_VERSION=\"${PRAENORA_PYTHON_VERSION}\""
        "PRAENORA_TEST_RUNTIME_VERSION=\"${PRAENORA_RUNTIME_VERSION}\""
        "PRAENORA_TEST_PYTHON_ECHO_MANIFEST=\"${_praenora_python_echo_manifest}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_NAME=\"${PRAENORA_PYTHON_ENVIRONMENT_NAME}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_VERSION=\"${PRAENORA_PYTHON_ENVIRONMENT_VERSION}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_PACKAGE=\"${PRAENORA_PYTHON_ENVIRONMENT_PACKAGE}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_LOCK_SHA256=\"${_praenora_python_lock}\"")
    add_dependencies(praenora_python_provider_tests praenora_provider_python
        praenora_test_providers)
    if(PRAENORA_WITH_TENSORSTORE)
        target_compile_definitions(praenora_python_provider_tests PRIVATE
            "PRAENORA_TEST_TENSORSTORE_MANIFEST=\"${_praenora_tensorstore_manifest}\"")
        add_dependencies(praenora_python_provider_tests praenora_provider_tensorstore)
    endif()

    add_executable(praenora_python_start_probe negative/python_start_probe.cpp)
    target_link_libraries(praenora_python_start_probe PRIVATE
        praenora_runtime_objects
        praenora_runtime_deps)
    # text_sink.hpp
    target_include_directories(praenora_python_start_probe PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/support")
    target_compile_definitions(praenora_python_start_probe PRIVATE PRAENORA_RUNTIME_STATIC_DEFINE)
    praenora_target_warnings(praenora_python_start_probe)
    praenora_copy_runtime_dlls(praenora_python_start_probe)
    praenora_add_long_path_manifest(praenora_python_start_probe)

    # SHARED, as the core is, so that its file name is the core's.
    add_library(praenora_fake_python_core SHARED negative/fake_python_core.cpp)
    target_link_libraries(praenora_fake_python_core PRIVATE praenora_provider_interface)
    target_include_directories(praenora_fake_python_core PRIVATE
        "${PROJECT_SOURCE_DIR}/src/providers/python/core")
    get_target_property(_praenora_python_core_name praenora_python_core OUTPUT_NAME)
    set_target_properties(praenora_fake_python_core PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${_praenora_python_core_name}"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-python-core"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-python-core")
    praenora_target_warnings(praenora_fake_python_core)

    praenora_add_gtest(praenora_python_negative_tests LABEL negative EMBEDS_PYTHON
        SOURCES negative/python_environment_test.cpp
        LINK praenora_module_sdk)
    set(_praenora_python_sdk_digest
        "$<TARGET_PROPERTY:praenora_python_core,PRAENORA_PYTHON_SDK_DIGEST>")
    target_compile_definitions(praenora_python_negative_tests PRIVATE
        "PRAENORA_TEST_PYTHON_PROVIDER_MANIFEST=\"${_praenora_python_manifest}\""
        "PRAENORA_TEST_PYTHON_START_PROBE=\"$<TARGET_FILE:praenora_python_start_probe>\""
        "PRAENORA_TEST_FAKE_PYTHON_CORE=\"$<TARGET_FILE:praenora_fake_python_core>\""
        "PRAENORA_TEST_PYTHON_LIBRARY=\"$<TARGET_FILE:praenora_libpython>\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_DIR=\"${PRAENORA_PYTHON_ENVIRONMENT_DIR}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_PACKAGE=\"${PRAENORA_PYTHON_ENVIRONMENT_PACKAGE}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_LOCK_SHA256=\"${_praenora_python_lock}\""
        "PRAENORA_TEST_PYTHON_CORE_BUILD_ID=\"${_praenora_python_build_id}\""
        "PRAENORA_TEST_PYTHON_SDK_DIGEST=\"${_praenora_python_sdk_digest}\"")
    add_dependencies(praenora_python_negative_tests
        praenora_provider_python praenora_python_start_probe praenora_fake_python_core)
endif()

# Python modules (tests/fixtures/modules/python), with the build tree's provider python and the
# environment the build uses, through the shared library: praenora_python_module_tests (label
# integration; integration/python_module_test.cpp: runs in the runtime's process and in module
# hosts, the restricted profile's cases skipping in a sandbox, child processes, and the praenora
# tool run as a child process; and the fixture provider test-python-echo serving fx-service; and
# fx-py-service calling praenora.sim-core@0 and praenora.model-conversion@0, served by the fixture
# providers test-sim-core and test-conversion; and, with the roadrunner provider, a roadrunner step
# beside a Python one; integration/python_array_store_run_test.cpp: fx-py-anomaly and the C++ module
# anomaly-module handing arrays to each other in stores, through test-array-store and, in a build
# with it, the provider tensorstore; and, when the examples are built,
# integration/python_example_test.cpp: the example workflow with the Python predictor, which gives
# the C++ predictor's outputs) and
# praenora_python_module_check_tests (label contract; contract/python_module_check_test.cpp: the
# contract checks of Python modules, which run the modules in the test's own process). Both embed
# Python, so they exist only with the environment; the first runs the praenora tool too, so it
# exists only with the tool. PRAENORA_TEST_PYTHON_ECHO_SOURCES_SHA256 is the directory digest of
# test-python-echo's Python sources, computed here from the source tree.
if(PRAENORA_WITH_PYTHON_ENVIRONMENT AND TARGET praenora_cli)
    get_target_property(_praenora_python_echo_digest fx_py_echo
        PRAENORA_PYTHON_MODULE_SOURCES_SHA256)
    get_target_property(_praenora_python_variant_digest fx_py_echo_variant
        PRAENORA_PYTHON_MODULE_SOURCES_SHA256)
    set(_praenora_python_echo_sources
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/providers/test-python-echo/python")
    praenora_python_directory_digest(_praenora_python_echo_sources_digest
        ROOT "${_praenora_python_echo_sources}" GLOB_ROOT "${_praenora_python_echo_sources}")
    set(_praenora_python_module_sources
        integration/python_module_test.cpp
        integration/python_array_store_run_test.cpp)
    if(PRAENORA_BUILD_EXAMPLES)
        list(APPEND _praenora_python_module_sources integration/python_example_test.cpp)
    endif()
    praenora_add_gtest(praenora_python_module_tests LABEL integration SANDBOX_SKIP EMBEDS_PYTHON
        SOURCES ${_praenora_python_module_sources})
    target_compile_definitions(praenora_python_module_tests PRIVATE
        "PRAENORA_TEST_TOOL=\"$<TARGET_FILE:praenora_cli>\""
        "PRAENORA_TEST_PYTHON_MODULES_DIR=\"${PRAENORA_TEST_PYTHON_MODULES_DIR}\""
        "PRAENORA_TEST_PYTHON_MODULES_VARIANT_DIR=\"${PRAENORA_TEST_PYTHON_MODULES_VARIANT_DIR}\""
        "PRAENORA_TEST_PYTHON_ECHO_DIGEST=\"${_praenora_python_echo_digest}\""
        "PRAENORA_TEST_PYTHON_ECHO_VARIANT_DIGEST=\"${_praenora_python_variant_digest}\""
        "PRAENORA_TEST_PYTHON_ECHO_SOURCES_SHA256=\"${_praenora_python_echo_sources_digest}\"")
    add_dependencies(praenora_python_module_tests
        praenora_test_python_modules praenora_test_modules praenora_test_providers
        praenora_provider_python praenora_cli)
    if(PRAENORA_BUILD_EXAMPLES)
        set(_praenora_example_workflow "${PROJECT_SOURCE_DIR}/examples/workflows/estimate-predict")
        target_compile_definitions(praenora_python_module_tests PRIVATE
            "PRAENORA_EXAMPLE_WORKFLOW_DIR=\"${_praenora_example_workflow}\"")
        add_dependencies(praenora_python_module_tests praenora_example_modules)
    endif()
    if(TARGET praenora_module_host)
        add_dependencies(praenora_python_module_tests praenora_module_host)
    endif()
    # The roadrunner provider is found without a provider path, as in praenora_integration_tests.
    if(PRAENORA_WITH_ROADRUNNER)
        target_compile_definitions(praenora_python_module_tests PRIVATE
            PRAENORA_TEST_WITH_ROADRUNNER)
        add_dependencies(praenora_python_module_tests praenora_provider_roadrunner)
    endif()
    # So is the tensorstore provider.
    if(PRAENORA_WITH_TENSORSTORE)
        target_compile_definitions(praenora_python_module_tests PRIVATE
            PRAENORA_TEST_WITH_TENSORSTORE)
        add_dependencies(praenora_python_module_tests praenora_provider_tensorstore)
    endif()
endif()
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    praenora_add_gtest(praenora_python_module_check_tests LABEL contract EMBEDS_PYTHON
        SOURCES contract/python_module_check_test.cpp)
    target_compile_definitions(praenora_python_module_check_tests PRIVATE
        "PRAENORA_TEST_PYTHON_MODULES_DIR=\"${PRAENORA_TEST_PYTHON_MODULES_DIR}\"")
    add_dependencies(praenora_python_module_check_tests
        praenora_test_python_modules praenora_test_providers praenora_provider_python)
endif()

# The provider sim-core (src/providers/sim-core), with the environment the build uses and its
# library inflect-sim-core: praenora_python_sim_core_tests (label contract, white-box: the
# runtime's provider loader; contract/sim_core_provider_test.cpp: the service checks of
# contract/sim_core_service_checks.hpp instantiated for it with fixtures/models/sbml/decay.xml, and
# SimCoreProvider.*, its engine object, values, refusals and engine rule) and
# praenora_python_sim_core_run_tests (label integration; integration/sim_core_provider_run_test.cpp:
# runs of sim-core-module that the build tree's provider sim-core serves, in the runtime's process
# and in a module host, and the fingerprint's engine object; and runs of the Python fixture module
# fx-py-service that it serves, which need the provider python too, and the fixture provider
# test-echo, whose copy hides the provider antimony). The provider's start imports the library,
# seconds in the embedded interpreter, which reads no cached bytecode, and every test runs in a
# process of its own: each test gets a timeout of its own. Both exist only with the environment.
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    set(_praenora_sim_core_manifest
        "$<GENEX_EVAL:$<TARGET_PROPERTY:praenora_provider_sim_core,PRAENORA_PROVIDER_MANIFEST>>")
    set(_praenora_sim_core_definitions
        "PRAENORA_TEST_SIM_CORE_MANIFEST=\"${_praenora_sim_core_manifest}\""
        "PRAENORA_TEST_SIM_CORE_VERSION=\"${PRAENORA_PYTHON_SIM_CORE_VERSION}\""
        "PRAENORA_TEST_SIM_CORE_COMMIT=\"${PRAENORA_PYTHON_SIM_CORE_COMMIT}\""
        "PRAENORA_TEST_RUNTIME_VERSION=\"${PRAENORA_RUNTIME_VERSION}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_NAME=\"${PRAENORA_PYTHON_ENVIRONMENT_NAME}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_VERSION=\"${PRAENORA_PYTHON_ENVIRONMENT_VERSION}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_PACKAGE=\"${PRAENORA_PYTHON_ENVIRONMENT_PACKAGE}\""
        "PRAENORA_TEST_PYTHON_ENVIRONMENT_LOCK_SHA256=\"${_praenora_python_lock}\"")
    praenora_add_gtest(praenora_python_sim_core_tests LABEL contract WHITEBOX EMBEDS_PYTHON
        TIMEOUT 600
        SOURCES
            contract/sim_core_service_checks.hpp
            contract/sim_core_service_checks.cpp
            contract/sim_core_provider_test.cpp)
    # The service checks compare the provider's refusals with the shared request checks.
    target_include_directories(praenora_python_sim_core_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/src/providers/common")
    target_compile_definitions(praenora_python_sim_core_tests PRIVATE
        ${_praenora_sim_core_definitions})
    add_dependencies(praenora_python_sim_core_tests praenora_provider_sim_core)

    praenora_add_gtest(praenora_python_sim_core_run_tests LABEL integration SANDBOX_SKIP
        EMBEDS_PYTHON TIMEOUT 600
        SOURCES integration/sim_core_provider_run_test.cpp)
    target_compile_definitions(praenora_python_sim_core_run_tests PRIVATE
        ${_praenora_sim_core_definitions}
        "PRAENORA_TEST_PYTHON_MODULES_DIR=\"${PRAENORA_TEST_PYTHON_MODULES_DIR}\"")
    add_dependencies(praenora_python_sim_core_run_tests
        praenora_provider_sim_core praenora_provider_python praenora_test_modules fx_py_service
        test_echo)
    if(TARGET praenora_module_host)
        add_dependencies(praenora_python_sim_core_run_tests praenora_module_host)
    endif()
endif()
