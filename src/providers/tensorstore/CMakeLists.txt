# The tensorstore service provider: praenora.array-store@0.0 (include/praenora/sdk/array_store.h)
# for stores in the format Zarr v3, read and written with TensorStore
# (docs/specs/array-store-service.md, its section on the tensorstore provider). Built only with
# PRAENORA_WITH_TENSORSTORE, after praenora_find_tensorstore() (cmake/PraenoraTensorstore.cmake)
# made TensorStore available.
#
# TensorStore's headers need C++20, which the rest of the build does not use. What includes them is
# one static library, praenora_tensorstore_engine, whose own header is C++17; it links TensorStore
# PRIVATE, so that neither C++20 nor TensorStore's compile options reach what links it.
#
# TensorStore and the libraries it holds are linked statically into the provider library, whose only
# exported symbol is the provider entry point (praenora_add_provider(),
# cmake/PraenoraProvider.cmake). Everything that does not depend on the engine is
# praenora_array_store_common (src/providers/common/array_store).
#
# The library and its manifest go where the build tree's runtime library looks for the providers of
# its installation (<directory of the runtime library>/praenora/providers/tensorstore; on Windows
# <runtime DLL directory>/../lib/praenora/providers/tensorstore), so the build tree's praenora tool
# and runtime find the provider without a provider path, as an installation does. They are
# installed to ${CMAKE_INSTALL_LIBDIR}/praenora/providers/tensorstore.

add_library(praenora_tensorstore_engine STATIC
    tensorstore_engine.cpp
    tensorstore_engine.hpp)
target_include_directories(praenora_tensorstore_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(praenora_tensorstore_engine
    PUBLIC praenora_array_store_common
    PRIVATE tensorstore::all_drivers)
set_target_properties(praenora_tensorstore_engine PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
praenora_target_warnings(praenora_tensorstore_engine)
# MSVC's code generator reports C4702 (unreachable code) where the templates of a header are
# instantiated, so the warning level of external headers does not reach it, as with libRoadRunner's
# (cmake/PraenoraRoadrunner.cmake). /bigobj: the templates of TensorStore may take more sections
# than an object file has without it.
target_compile_options(praenora_tensorstore_engine PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/wd4702>
    $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

# Where the build tree's runtime library looks for its providers (cmake/PraenoraProvider.cmake).
praenora_build_tree_provider_dir(_praenora_ts_providers_dir)

set(_praenora_ts_install "")
if(PRAENORA_INSTALL_RULES)
    set(_praenora_ts_install
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/praenora/providers/tensorstore")
endif()

praenora_add_provider(praenora_provider_tensorstore
    NAME tensorstore
    VERSION "${PRAENORA_RUNTIME_VERSION}"
    SERVICES praenora.array-store@0.0
    ENGINE_JSON "{\"name\": \"tensorstore\", \"version\": \"${PRAENORA_TENSORSTORE_VERSION}\"}"
    SOURCES tensorstore_provider.cpp
    OUTPUT_DIRECTORY "${_praenora_ts_providers_dir}/tensorstore"
    LINK_LIBRARIES praenora_tensorstore_engine
    ${_praenora_ts_install})
praenora_target_warnings(praenora_provider_tensorstore)
