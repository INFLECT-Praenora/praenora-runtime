// The documents that a module passes to praenora.array-store@0 (docs/specs/array-store-service.md,
// "Conventions" and the sections of the calls): their members, types, ranges and defaults, and the
// size limits that can be told from a document alone. Every function throws Failure, whose
// details.pointer names the member that is wrong.
//
// Internal, C++17 with the module SDK's headers and nlohmann/json; never installed. Used by every
// provider of the service in this repository, so that each refuses the same documents with the
// same status and the same pointer.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_DOCUMENTS_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_DOCUMENTS_HPP

#include "array_store/failure.hpp"
#include "array_store/shape.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace praenora::detail::array_store {

// What a provider offers, as its describe() lists it, each list sorted.
struct Capabilities {
    std::vector<std::string> codecs, compressions;
    bool sharding = false;
};

// A document of a call: its bytes, at most PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE of them, empty
// bytes standing for {}. `what` names the document in messages, and `root` is the pointer of a
// failure of the whole.
json read_document(praenora_bytes bytes, const std::string& what,
                   const json::json_pointer& root = json::json_pointer());

// The step's directories, from the create document; `prefix` is the path from work_root to work,
// with which the href of each store of the step starts.
struct Directories {
    std::filesystem::path base, work, work_root;
    std::string prefix;
};
Directories read_directories(praenora_bytes create_json);

struct SessionOptions {
    unsigned concurrency = PRAENORA_ARRAY_STORE_DEFAULT_CONCURRENCY;
    std::uint64_t max_buffer_bytes = PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE;
};
SessionOptions read_options(praenora_bytes options_json);

// What open_store() (a store reference) and open_path() open: the href or the path, and the digest
// to check.
struct Reference {
    std::string location;
    std::optional<std::string> sha256;
};
Reference read_reference(praenora_bytes reference_json);
Reference read_path(praenora_bytes path_json);

// The array and the region that read() and write() name; a member that is left out is nothing.
struct ReadRequest {
    std::string array;
    std::optional<Extents> origin, shape;
};
ReadRequest read_read_request(praenora_bytes request_json);

struct WriteRequest {
    std::string array;
    std::optional<Extents> origin;
};
WriteRequest read_write_request(praenora_bytes request_json);

struct StoreRequest {
    std::string name;
    json attributes = json::object();
    bool digest = true;
};
StoreRequest read_store_request(praenora_bytes store_json);

struct Compression {
    std::string name; // "gzip", "none" or "zstd"
    int level = 0;    // 0 for "none"
};

using Dimensions = std::vector<std::optional<std::string>>;

// The array that create_array() creates, with every default filled in. fill_value is as Zarr v3
// writes it; dimensions is nothing when no axis has a name.
struct ArrayRequest {
    std::string name;
    std::uint32_t dtype = 0;
    Extents shape;
    std::optional<Dimensions> dimensions;
    json attributes = json::object();
    Extents chunks;
    std::optional<Extents> shards;
    Compression compression;
    json fill_value;
};
ArrayRequest read_array_request(praenora_bytes array_json, const Capabilities& capabilities);

// The PRAENORA_DTYPE_* value that `name` names, or 0.
std::uint32_t dtype_named(std::string_view name) noexcept;

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_DOCUMENTS_HPP
