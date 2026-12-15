# Performance probe (label perf; report-only). praenora_perf (perf_probe.cpp) runs the test
# workflow test.noop-chain, four test.echo steps in a chain, each bound to the fixture module
# fx-noop, for a number of ticks, and prints one JSON object with what the runtime costs per
# module invocation and per tick. CTest runs it for 2000 ticks, with payload validation
# (perf.validation_strict) and without (perf.validation_off), so the two reports show what
# validation costs, and, where module hosts are built (POSIX), with validation and every step in a
# module host (perf.process_isolation), which shows what a call through a module host costs; and
# with validation and the timing profile written (perf.timings), which shows what the profile
# costs within the ticks: formatting each tick's spans into the writer's buffer, and a line of the
# workflow's output per tick, which the profile's output directory brings; not the tick's own span
# or the write of the profile's lines of the tick, which follow the engine's measurement of the
# tick (perf_probe.cpp says what a tick's duration holds).
# run_perf.cmake fails a test only when the probe exits with a nonzero code or does not print its
# JSON object; timings never fail it, since shared machines are noisy.
# Turning validation off is an internal engine setting, so the probe links the runtime's object
# library, as the white-box tests do, and praenora_test_support for the locations of the fixture
# modules and the test catalog and for its scratch directory.
add_executable(praenora_perf perf_probe.cpp)
target_link_libraries(praenora_perf PRIVATE
    praenora_runtime_objects
    praenora_runtime_deps
    praenora_test_support)
target_compile_definitions(praenora_perf PRIVATE PRAENORA_RUNTIME_STATIC_DEFINE)
praenora_target_warnings(praenora_perf)
praenora_copy_runtime_dlls(praenora_perf)
add_dependencies(praenora_perf fx_noop)
if(TARGET praenora_module_host)
    add_dependencies(praenora_perf praenora_module_host)
endif()

# Each run is <validation>:<isolation>:<timings>.
set(_praenora_perf_runs strict:in-process:off off:in-process:off strict:in-process:on)
if(NOT WIN32)
    list(APPEND _praenora_perf_runs strict:process:off)
endif()
foreach(_praenora_run IN LISTS _praenora_perf_runs)
    string(REPLACE ":" ";" _praenora_run "${_praenora_run}")
    list(GET _praenora_run 0 _praenora_validation)
    list(GET _praenora_run 1 _praenora_isolation)
    list(GET _praenora_run 2 _praenora_timings)
    set(_praenora_test perf.validation_${_praenora_validation})
    if(_praenora_isolation STREQUAL "process")
        set(_praenora_test perf.process_isolation)
    elseif(_praenora_timings STREQUAL "on")
        set(_praenora_test perf.timings)
    endif()
    add_test(NAME ${_praenora_test}
        COMMAND "${CMAKE_COMMAND}"
            "-DPROBE=$<TARGET_FILE:praenora_perf>"
            -DTICKS=2000
            -DVALIDATION=${_praenora_validation}
            -DISOLATION=${_praenora_isolation}
            -DTIMINGS=${_praenora_timings}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/run_perf.cmake")
    # _praenora_test_environment (tests/CMakeLists.txt): what every test of a macOS
    # AddressSanitizer build needs.
    set_tests_properties(${_praenora_test} PROPERTIES
        LABELS perf
        TIMEOUT 600
        ${_praenora_test_environment}
        ${_praenora_no_telemetry})
endforeach()
