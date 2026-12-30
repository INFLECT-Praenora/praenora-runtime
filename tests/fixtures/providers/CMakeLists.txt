# Fixture service providers for the provider tests. Each is built with praenora_add_provider()
# into ${PRAENORA_TEST_PROVIDERS_DIR}/<name>/ (the library and its generated <name>.provider.json).
# test-echo is the correct provider of the test service test.echo@0.0 (tests/support/test_echo.h).
# test-simulation is the reference provider of the simulation service praenora.simulation@0.0
# (include/praenora/sdk/simulation.h) for the toy model format "test-decay"; the service checks
# (tests/contract/simulation_service_checks.hpp) run against it. test-conversion is the reference
# provider of the model conversion service praenora.model-conversion@0.0
# (include/praenora/sdk/model_conversion.h) for the toy formats "test-decay" and "test-decay-text";
# its service checks (tests/contract/model_conversion_service_checks.hpp) run against it.
# test-sim-core is the reference provider of the simulation core service praenora.sim-core@0.0
# (include/praenora/sdk/sim_core.h) for the model kinds "sbml" and "composite" and the engines
# "test-exact" and "test-alternate"; its service checks
# (tests/contract/sim_core_service_checks.hpp) run against it. test-array-store is the reference
# provider of the array store service praenora.array-store@0.0 (include/praenora/sdk/array_store.h)
# for stores with raw chunks; its service checks (tests/contract/array_store_service_checks.hpp) run
# against it. test-store offers test.echo@0.0 and drives the shared compiled models of its provider
# host (test-store/test_store_provider.cpp). The others are built from variants/variant_provider.c:
# those with a FIXTURE_* definition, all but test-reordered and test-negative-zero, break one rule
# of the provider interface on purpose; test-conflict, test-retry and test-order have none and are
# correct. test-simulation, test-conversion, test-sim-core, test-array-store and test-store are
# C++17 (with nlohmann/json); the others are C99. All are compiled with the project's warnings. With
# PRAENORA_WITH_PYTHON_ENVIRONMENT, test-python-echo offers test.echo@0.0 too, its echo
# implemented by a Python class (below).

# praenora_add_fixture_provider(<name> SOURCES <source>... [SERVICES <service>@<major>.<minor>...]
#                               [DEFINITIONS <definition>...] [LINK_LIBRARIES <library>...])
# Target <name> with '-' replaced by '_', version 0.1.0, engine {"name":"<name>-engine",
# "version":"1.0.0"}. The services default to test.echo@0.0.
function(praenora_add_fixture_provider name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;SERVICES;DEFINITIONS;LINK_LIBRARIES")
    string(REPLACE "-" "_" target "${name}")
    set(services test.echo@0.0)
    if(DEFINED arg_SERVICES)
        set(services ${arg_SERVICES})
    endif()
    set(options "")
    if(DEFINED arg_LINK_LIBRARIES)
        list(APPEND options LINK_LIBRARIES ${arg_LINK_LIBRARIES})
    endif()
    praenora_add_provider(${target}
        NAME ${name}
        VERSION 0.1.0
        SERVICES ${services}
        ENGINE_JSON "{\"name\": \"${name}-engine\", \"version\": \"1.0.0\"}"
        SOURCES ${arg_SOURCES} common/provider_fixture.h common/provider_fixture.c
        OUTPUT_DIRECTORY "${PRAENORA_TEST_PROVIDERS_DIR}/${name}"
        ${options})
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/common"
        "${PROJECT_SOURCE_DIR}/tests/support") # test_echo.h
    if(DEFINED arg_DEFINITIONS)
        target_compile_definitions(${target} PRIVATE ${arg_DEFINITIONS})
    endif()
    praenora_target_warnings(${target})
    add_dependencies(praenora_test_providers ${target})
endfunction()

# praenora_test_providers builds every fixture provider; test executables that load them depend on
# it.
add_custom_target(praenora_test_providers)

praenora_add_fixture_provider(test-echo SOURCES test-echo/test_echo_provider.c)
praenora_add_fixture_provider(test-simulation
    SOURCES test-simulation/test_simulation_provider.cpp
    SERVICES praenora.simulation@0.0
    LINK_LIBRARIES nlohmann_json::nlohmann_json)
praenora_add_fixture_provider(test-conversion
    SOURCES test-conversion/test_conversion_provider.cpp
    SERVICES praenora.model-conversion@0.0
    LINK_LIBRARIES nlohmann_json::nlohmann_json)
# Its lock and the cancellable wait for it are the antimony provider's
# (src/providers/common/cancellable_lock.hpp).
target_include_directories(test_conversion PRIVATE "${PROJECT_SOURCE_DIR}/src/providers/common")
praenora_add_fixture_provider(test-sim-core
    SOURCES test-sim-core/test_sim_core_provider.cpp
    SERVICES praenora.sim-core@0.0
    LINK_LIBRARIES nlohmann_json::nlohmann_json)
# Its request checks are the ones every provider of the service shares
# (src/providers/common/sim_core_request.hpp).
target_include_directories(test_sim_core PRIVATE "${PROJECT_SOURCE_DIR}/src/providers/common")
# All but its engine is what every provider of the service shares
# (src/providers/common/array_store).
praenora_add_fixture_provider(test-array-store
    SOURCES test-array-store/test_array_store_provider.cpp
    SERVICES praenora.array-store@0.0
    LINK_LIBRARIES praenora_array_store_common)

set(variant variants/variant_provider.c)
praenora_add_fixture_provider(test-null-table SOURCES ${variant} DEFINITIONS FIXTURE_NULL_TABLE)
praenora_add_fixture_provider(test-table-abi-major
    SOURCES ${variant} DEFINITIONS FIXTURE_TABLE_ABI_MAJOR)
praenora_add_fixture_provider(test-table-reserved
    SOURCES ${variant} DEFINITIONS FIXTURE_TABLE_RESERVED)
praenora_add_fixture_provider(test-table-short SOURCES ${variant} DEFINITIONS FIXTURE_TABLE_SHORT)
praenora_add_fixture_provider(test-table-null-start
    SOURCES ${variant} DEFINITIONS FIXTURE_TABLE_NULL_START)
praenora_add_fixture_provider(test-identity-mismatch
    SOURCES ${variant} DEFINITIONS FIXTURE_IDENTITY_MISMATCH)
praenora_add_fixture_provider(test-describe-not-json
    SOURCES ${variant} DEFINITIONS FIXTURE_DESCRIBE_NOT_JSON)
praenora_add_fixture_provider(test-start-fails SOURCES ${variant} DEFINITIONS FIXTURE_START_FAILS)
# Loaded only in module hosts: their start() or echo() ends the process that loads them.
praenora_add_fixture_provider(test-start-crashes
    SOURCES ${variant} DEFINITIONS FIXTURE_START_CRASHES)
find_package(Threads REQUIRED)
praenora_add_fixture_provider(test-echo-crashes
    SOURCES ${variant} DEFINITIONS FIXTURE_ECHO_CRASHES LINK_LIBRARIES Threads::Threads)
# For the isolation tests of the shared compiled models.
praenora_add_fixture_provider(test-store
    SOURCES test-store/test_store_provider.cpp
    LINK_LIBRARIES nlohmann_json::nlohmann_json Threads::Threads)
# Says what log_enabled() reports, for the levels of a provider's records in a module host.
praenora_add_fixture_provider(test-log-levels SOURCES ${variant} DEFINITIONS FIXTURE_LOG_LEVELS)
praenora_add_fixture_provider(test-missing-service
    SOURCES ${variant} DEFINITIONS FIXTURE_MISSING_SERVICE
    SERVICES test.echo@0.0 test.absent@0.0)
praenora_add_fixture_provider(test-reordered
    SOURCES ${variant} DEFINITIONS FIXTURE_REORDERED
    SERVICES test.echo@0.0 test.other@1.2)
praenora_add_fixture_provider(test-negative-zero
    SOURCES ${variant} DEFINITIONS FIXTURE_NEGATIVE_ZERO SERVICES test.echo@0.0)
# Correct providers, each used by one test of what a library that failed a check leaves behind;
# test-conflict also by the integration test of a provider conflict's error record.
praenora_add_fixture_provider(test-conflict SOURCES ${variant})
praenora_add_fixture_provider(test-retry SOURCES ${variant})
# A correct provider used only by the test that a run starts its providers before any module.
praenora_add_fixture_provider(test-order SOURCES ${variant})

# test-python-echo: test.echo@0.0 implemented by the Python class test_python_echo:Echo
# (test-python-echo/python/test_python_echo/), through the shared glue of the providers that run
# Python. praenora_add_provider() cannot build it: praenora_add_python_provider()
# (cmake/PraenoraPythonProvider.cmake) links the loader and the glue, copies its Python sources
# into python/ beside the library, compiles their digest into it and writes its environment file,
# python-environment.json. Its engine object is {"name": "test-python-echo-engine", "version":
# "1.0.0"} with the environment's added. It links neither the runtime nor Python, and exists only
# with the environment.
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    praenora_add_python_provider(test_python_echo
        NAME test-python-echo
        VERSION 0.1.0
        SERVICES test.echo@0.0
        ENGINE_JSON "{\"name\": \"test-python-echo-engine\", \"version\": \"1.0.0\"}"
        SOURCES test-python-echo/test_python_echo_provider.cpp
        PYTHON_SOURCES test_python_echo
        PYTHON_ROOT test-python-echo/python
        OUTPUT_DIRECTORY "${PRAENORA_TEST_PROVIDERS_DIR}/test-python-echo")
    target_include_directories(test_python_echo PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    praenora_target_warnings(test_python_echo)
    add_dependencies(praenora_test_providers test_python_echo)
endif()
