// The service praenora.array-store@0 over an engine (engine.hpp): its C table, with every rule of
// docs/specs/array-store-service.md that does not depend on the engine. A provider makes one
// Service and offers its table.
//
// Internal, C++17 with the module SDK's headers and nlohmann/json; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_SERVICE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_SERVICE_HPP

#include "array_store/documents.hpp"
#include "array_store/engine.hpp"

#include <praenora/sdk/array_store.h>

#include <memory>
#include <string>

namespace praenora::detail::array_store {

// Immutable, so that every instance and every thread may use it; what a session holds is the
// session's.
class Service {
public:
    // `engine_json`: the engine object of the provider's manifest.
    Service(Capabilities capabilities, const std::string& engine_json,
            std::unique_ptr<const Engine> engine);
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    // Lives as long as the Service.
    const praenora_array_store_v0* table() const noexcept { return &table_; }

    const Capabilities& capabilities() const noexcept { return capabilities_; }
    const Engine& engine() const noexcept { return *engine_; }
    // What describe() writes.
    const std::string& description() const noexcept { return description_; }

private:
    Capabilities capabilities_;
    std::unique_ptr<const Engine> engine_;
    std::string description_;
    praenora_array_store_v0 table_;
};

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_SERVICE_HPP
