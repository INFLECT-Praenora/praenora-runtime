# What every provider of praenora.array-store@0 (include/praenora/sdk/array_store.h) shares: the
# checks of the documents, names, views, regions and limits, the metadata and the files of a store,
# its digest, and the service's table over an engine (docs/specs/array-store-service.md). Linked
# statically into each provider and into the unit tests, and never installed.
add_library(praenora_array_store_common STATIC
    cancel.hpp
    cells.hpp
    digest.cpp
    digest.hpp
    documents.cpp
    documents.hpp
    engine.hpp
    failure.cpp
    failure.hpp
    fill_value.cpp
    fill_value.hpp
    metadata.cpp
    metadata.hpp
    names.cpp
    names.hpp
    parse.cpp
    parse.hpp
    redact.cpp
    redact.hpp
    service.cpp
    service.hpp
    shape.cpp
    shape.hpp
    store.cpp
    store.hpp
    view.cpp
    view.hpp
    # The runtime's SHA-256, which needs no other part of the runtime.
    "${PROJECT_SOURCE_DIR}/src/runtime/core/sha256.cpp")
target_include_directories(praenora_array_store_common
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/.."
    PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime")
find_package(Threads REQUIRED)
target_link_libraries(praenora_array_store_common
    PUBLIC Praenora::ModuleSDK nlohmann_json::nlohmann_json Threads::Threads)
set_target_properties(praenora_array_store_common PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
praenora_target_warnings(praenora_array_store_common)
