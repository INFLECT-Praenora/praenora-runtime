# The tests of the Python adapter of the provider sim-core, praenora_sim_core (label python): the
# unittest module test_adapter.py, against the adapter's sources in the source tree and the stub
# libraries of stubs/ (the two shapes the simulation library has had), run isolated (-I, so
# PYTHONPATH and the user site are ignored), without the site module (-S, so that nothing but the
# standard library can be imported) and without writing bytecode (-B). The interpreter finds
# praenora.sdk and the adapter through the variables below, which support.py reads itself; the
# tests put the stub of each shape on the import path as they need it.
#   python.sim_core_adapter_environment  with the Python environment's interpreter (with
#                                        PRAENORA_WITH_PYTHON_ENVIRONMENT);
#   python.sim_core_adapter              with the interpreter of the Python bindings (with them,
#                                        and without sanitizers, as python.unittest).
set(_praenora_sim_core_adapter_environment
    "PRAENORA_SDK_PYTHON_DIR=${PROJECT_SOURCE_DIR}/python"
    "PRAENORA_SIM_CORE_PYTHON_DIR=${PROJECT_SOURCE_DIR}/src/providers/sim-core/python")
set(_praenora_sim_core_adapter_tests "")
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    add_test(NAME python.sim_core_adapter_environment
        COMMAND "${PRAENORA_PYTHON_ENVIRONMENT_EXECUTABLE}" -I -S -B -m unittest discover
            -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_adapter.py" -v)
    list(APPEND _praenora_sim_core_adapter_tests python.sim_core_adapter_environment)
endif()
if(TARGET praenora_python_bindings AND NOT PRAENORA_SANITIZERS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME python.sim_core_adapter
        COMMAND "$<TARGET_FILE:Python3::Interpreter>" -I -S -B -m unittest discover
            -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_adapter.py" -v)
    list(APPEND _praenora_sim_core_adapter_tests python.sim_core_adapter)
endif()
foreach(_praenora_sim_core_adapter_test IN LISTS _praenora_sim_core_adapter_tests)
    set_tests_properties(${_praenora_sim_core_adapter_test} PROPERTIES
        LABELS python
        TIMEOUT 120
        ENVIRONMENT "${_praenora_sim_core_adapter_environment}")
endforeach()
