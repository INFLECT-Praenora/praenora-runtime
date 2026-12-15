# The provider sim-core: praenora.sim-core@0.0 (include/praenora/sdk/sim_core.h) with the Python
# environment's library inflect-sim-core, which runs in the process's one embedded interpreter
# (docs/specs/sim-core-service.md, its section on the provider sim-core). Built only with
# PRAENORA_WITH_PYTHON_ENVIRONMENT, after src/providers/python made the Python core and the support
# library of the providers that run Python, with praenora_add_python_provider()
# (cmake/PraenoraPythonProvider.cmake): its table is implemented in Python.
#
# - sim_core_provider.cpp, the glue: the provider interface and the table, whose simulate checks
#   each request with the checks that every provider of the service shares
#   (src/providers/common/sim_core_request.hpp) and calls the provider's Python object; and
#   sim_core_documents.cpp, the glue's documents, which need no Python (the unit tests compile it
#   too).
# - python/praenora_sim_core, the Python object's package (praenora_sim_core:Service), which
#   imports the library when the provider starts. Its files are copied beside the library and
#   installed there, and their digest is compiled into it.
# - The engine object names the library, the version of its distribution simulation-core and the
#   commit it was built from, read from the environment's manifest
#   (cmake/PraenoraPythonEnvironment.cmake), and the environment, which
#   praenora_add_python_provider() adds.
#
# The library and its manifest go where the build tree's runtime library looks for the providers of
# its installation (<directory of the runtime library>/praenora/providers/sim-core; on Windows
# <runtime DLL directory>/../lib/praenora/providers/sim-core), so the build tree's praenora tool and
# runtime find the provider without a provider path, as an installation does. They are installed
# to ${CMAKE_INSTALL_LIBDIR}/praenora/providers/sim-core, with the environment file of the
# installation, which names ../../python-environment and the Python core in ../python.

praenora_build_tree_provider_dir(_praenora_sim_core_providers_dir)

set(_praenora_sim_core_install "")
if(PRAENORA_INSTALL_RULES)
    set(_praenora_sim_core_install
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/praenora/providers/sim-core")
endif()

praenora_add_python_provider(praenora_provider_sim_core
    NAME sim-core
    VERSION "${PRAENORA_RUNTIME_VERSION}"
    SERVICES praenora.sim-core@0.0
    ENGINE_JSON "{\"name\": \"inflect-sim-core\",
        \"version\": \"${PRAENORA_PYTHON_SIM_CORE_VERSION}\",
        \"commit\": \"${PRAENORA_PYTHON_SIM_CORE_COMMIT}\"}"
    SOURCES
        sim_core_provider.cpp
        sim_core_documents.hpp
        sim_core_documents.cpp
        ../common/sim_core_request.hpp
    PYTHON_SOURCES praenora_sim_core
    PYTHON_ROOT python
    OUTPUT_DIRECTORY "${_praenora_sim_core_providers_dir}/sim-core"
    ${_praenora_sim_core_install})
target_include_directories(praenora_provider_sim_core PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/src/providers/common")
target_link_libraries(praenora_provider_sim_core PRIVATE nlohmann_json::nlohmann_json)
praenora_target_warnings(praenora_provider_sim_core)
