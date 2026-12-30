# praenora_find_tensorstore()
#
# Makes TensorStore's static libraries available to the tensorstore service provider
# (src/providers/tensorstore), when PRAENORA_WITH_TENSORSTORE is ON. Nothing is ever downloaded:
# TensorStore comes from an installation given to CMake (docs/platforms.md).
#
# TensorStore itself installs no CMake package. This one is written by praenora-runtime-deps for
# the libraries it builds (find_package(tensorstore CONFIG), searched on CMAKE_PREFIX_PATH): its
# target tensorstore::all_drivers is the library with the zarr3 driver, its codecs and the
# key-value store of local files, which register themselves in static initializers, so it links them
# whole. The provider uses parts of TensorStore's interface and of its behavior that no release
# promises to keep, so exactly the version it was verified with is taken. The package needs
# nlohmann/json 3.12.0, whose types are part of TensorStore's interface, as a package too, and the
# runtime must have found the same one (praenora_find_dependencies()): the headers of another
# version give those types other names, which TensorStore's libraries do not have.
#
# On macOS, the system library m is removed from the target's link interface, as for the other
# providers' engines (cmake/PraenoraEngineDependencies.cmake).
#
# Afterwards these exist:
#   tensorstore::all_drivers       what the provider's engine library links; it needs C++20
#   PRAENORA_TENSORSTORE_VERSION   TensorStore's version
# One status line reports the version and where it came from.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/PraenoraEngineDependencies.cmake")

macro(praenora_find_tensorstore)
    set(PRAENORA_TENSORSTORE_VERSION 0.1.87)
    # The package finds its own nlohmann/json, but not a second target for it: the first one stays.
    if(nlohmann_json_FOUND AND NOT nlohmann_json_VERSION VERSION_EQUAL 3.12.0)
        message(FATAL_ERROR "PRAENORA_WITH_TENSORSTORE is ON, which needs nlohmann/json 3.12.0, "
            "but nlohmann/json ${nlohmann_json_VERSION} was found first, in ${nlohmann_json_DIR}. "
            "Put the dependency bundle's directory json-schema-validator before it in "
            "CMAKE_PREFIX_PATH (docs/platforms.md).")
    endif()
    find_package(tensorstore ${PRAENORA_TENSORSTORE_VERSION} CONFIG QUIET)
    if(NOT TARGET tensorstore::all_drivers)
        # A package that was found and gave up says why.
        set(_praenora_ts_why "")
        if(tensorstore_NOT_FOUND_MESSAGE)
            set(_praenora_ts_why " The package in ${tensorstore_DIR} says: \
${tensorstore_NOT_FOUND_MESSAGE}")
        elseif(tensorstore_CONSIDERED_VERSIONS)
            set(_praenora_ts_why " Other versions were found: ${tensorstore_CONSIDERED_VERSIONS} \
(${tensorstore_CONSIDERED_CONFIGS}).")
        endif()
        praenora_engine_dependency_missing(PRAENORA_WITH_TENSORSTORE tensorstore
            "the CMake package tensorstore ${PRAENORA_TENSORSTORE_VERSION} (target \
tensorstore::all_drivers)" "Add the directory tensorstore of the dependency bundle, and that of \
nlohmann/json 3.12.0 (its json-schema-validator), to CMAKE_PREFIX_PATH.${_praenora_ts_why}")
    endif()
    praenora_engine_drop_system_libraries(tensorstore::tensorstore)
    praenora_engine_dependency_found(TensorStore "${PRAENORA_TENSORSTORE_VERSION}"
        "${tensorstore_DIR}")
endmacro()
