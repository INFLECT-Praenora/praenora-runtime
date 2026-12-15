// The documents of the provider sim-core's glue (sim_core_provider.cpp) that need no Python: the
// table's describe document, composed from the manifest's engine object and what the provider's
// Python object describes; the argument document of the object's simulate; the error document of a
// failed call of it; and the result document, canonical and within the provider's limit
// (docs/specs/sim-core-service.md, the provider sim-core). C++17 with nlohmann/json and the
// shared request checks (src/providers/common/sim_core_request.hpp); the unit tests compile
// sim_core_documents.cpp in every build (unit/sim_core_documents_test.cpp).
#ifndef PRAENORA_PROVIDERS_SIM_CORE_SIM_CORE_DOCUMENTS_HPP
#define PRAENORA_PROVIDERS_SIM_CORE_SIM_CORE_DOCUMENTS_HPP

#include "sim_core_request.hpp"

#include <praenora/sdk/status.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace praenora::sim_core_provider {

// The largest result document the provider writes, in canonical bytes: 16 MiB.
constexpr std::size_t kMaxResultSize = static_cast<std::size_t>(16) * 1024 * 1024;

// The table's describe document, canonical: {"service", "version": {"major": 0, "minor":
// <minor>}, "engine": <engine_json>, and the members "model_kinds", "engines", "sbml_engines" and
// "default_engine" of the JSON object `python_json`}. `engine_json` is the manifest's engine object
// (PRAENORA_PROVIDER_ENGINE). Throws std::runtime_error, naming what is wrong, when either is not a
// JSON object, or `python_json` lacks one of its four members or has one of the wrong type or one
// more.
std::string describe_document(std::string_view engine_json, std::string_view python_json,
                              std::uint32_t minor);

// The argument document of the Python object's simulate: {"model_text": <the model's text, for a
// model of the kind sbml or antimony; null for another kind>, "request": <the request as the
// checks parsed it>}.
std::string simulate_arguments(const detail::sim_core::Request& request, std::string_view model);

// The refusal of an argument document of `size` bytes when it is larger than a document of the
// Python service may be (PRAENORA_PYTHON_MAX_DOCUMENT_SIZE): the model's text, escaped as JSON,
// made it so. RESOURCE_EXHAUSTED, details.limit "arguments" (the provider's own limit, never
// "model", which names the model's bytes over PRAENORA_SIM_CORE_MAX_MODEL_SIZE), details.size
// `size` and details.maximum that limit.
std::optional<detail::sim_core::Refusal> arguments_refusal(std::size_t size);

// The error document of a failed call of the Python object's simulate, which returned `status`
// and wrote `error_text`: its message and its details, with details.service, canonical. The Python
// core's refusal of a result larger than its documents may be (details.limit a number) becomes the
// result's limit: details.limit "result", details.size and details.maximum. Text that is not an
// error document becomes the message of one. Never throws.
std::string python_error(praenora_status status, std::string_view error_text) noexcept;

// The result document that the Python object returned, `text`, as the provider writes it:
// canonical. A refusal instead when it is not a JSON object (INTERNAL) or when its canonical bytes
// are more than kMaxResultSize (RESOURCE_EXHAUSTED, details.limit "result", details.size and
// details.maximum).
std::variant<std::string, detail::sim_core::Refusal> result_document(std::string_view text);

} // namespace praenora::sim_core_provider

#endif // PRAENORA_PROVIDERS_SIM_CORE_SIM_CORE_DOCUMENTS_HPP
