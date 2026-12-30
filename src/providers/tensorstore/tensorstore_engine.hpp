// The engine of the provider tensorstore: an array_store::Engine (array_store/engine.hpp) that
// reads and writes the chunks of Zarr v3 arrays with TensorStore.
//
// Internal, never installed. This header is C++17 like the rest of the repository; its
// implementation is the one source file that includes TensorStore's headers, which need C++20.
#ifndef PRAENORA_PROVIDERS_TENSORSTORE_TENSORSTORE_ENGINE_HPP
#define PRAENORA_PROVIDERS_TENSORSTORE_TENSORSTORE_ENGINE_HPP

#include "array_store/documents.hpp"
#include "array_store/engine.hpp"

#include <memory>

namespace praenora::tensorstore_provider {

// What the engine reads and writes.
detail::array_store::Capabilities capabilities();

std::unique_ptr<const detail::array_store::Engine> make_engine();

} // namespace praenora::tensorstore_provider

#endif // PRAENORA_PROVIDERS_TENSORSTORE_TENSORSTORE_ENGINE_HPP
