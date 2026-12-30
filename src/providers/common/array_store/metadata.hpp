// The zarr.json files of a store (https://zarr-specs.readthedocs.io, core specification v3): what
// they must hold, which features the service reads, and the ones it writes
// (docs/specs/array-store-service.md, "What a store may hold" and "Metadata of other software").
// The service reads the metadata of any software here, before an engine sees it, and tells the
// engine only what it accepted.
//
// Internal, C++17 with the module SDK's headers and nlohmann/json; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_METADATA_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_METADATA_HPP

#include "array_store/documents.hpp"
#include "array_store/failure.hpp"
#include "array_store/shape.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>

namespace praenora::detail::array_store {

// An array that the service can read.
struct ArrayMetadata {
    std::uint32_t dtype = 0;
    Extents shape;
    std::optional<Dimensions> dimensions; // nothing when no axis has a name
    json attributes = json::object();
    Extents chunks;                // what is decoded as a whole
    std::optional<Extents> shards; // what is one file, when it holds several chunks
    std::string fill;              // the bytes of one element
    // The metadata for the engine: the members of the zarr.json that shape the data, each checked,
    // in their long form and with the defaults written out, and a fill value of the type float16 as
    // its bits. Not the attributes, nor the names of the axes, which an engine may want to differ.
    json engine;
};

// An array of a store, or why it cannot be read.
using ArrayEntry = std::variant<ArrayMetadata, Failure>;

struct StoreMetadata {
    json attributes = json::object();
    std::map<std::string, ArrayEntry> arrays;
};

// Reads the zarr.json of an array. Throws Failure: DATA_INVALID (reason "metadata"), UNSUPPORTED
// (reason "dtype", "codec" or "metadata") or RESOURCE_EXHAUSTED.
ArrayMetadata read_array_metadata(const json& document, const Capabilities& capabilities);

// Reads the zarr.json of a group and returns its attributes. Throws Failure: DATA_INVALID (reason
// "metadata") or UNSUPPORTED (reason "zarr-format" or "metadata").
json read_group_metadata(const json& document);

// The zarr.json files that the service writes.
json array_document(const ArrayRequest& request);
json group_document(const json& attributes);

// What open_store() and open_path() write to info_json.
json info_document(const StoreMetadata& store);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_METADATA_HPP
