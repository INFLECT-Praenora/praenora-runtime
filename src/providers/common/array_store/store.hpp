// The directory of a store (docs/specs/array-store-service.md, "Stores"): reading the metadata of
// one that is published, and building a new one beside its place until it is renamed into it.
//
// Internal, C++17 with the module SDK's headers and nlohmann/json; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_STORE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_STORE_HPP

#include "array_store/cancel.hpp"
#include "array_store/documents.hpp"
#include "array_store/metadata.hpp"

#include <filesystem>
#include <string>

namespace praenora::detail::array_store {

// `directory` without '.', '..' and separators that follow each other, which an engine may not take
// in a path. It names the same directory: links are followed where there is a '..' behind them. A
// directory that is not there is returned as it is.
std::filesystem::path plain_directory(const std::filesystem::path& directory);

// Reads the metadata of the store in `directory`: its group and the arrays that are direct members
// of it. Throws Failure: NOT_FOUND, DATA_INVALID, UNSUPPORTED, RESOURCE_EXHAUSTED, IO_ERROR or
// CANCELLED. An array that cannot be read is an entry that says why.
StoreMetadata read_store(const std::filesystem::path& directory, const Capabilities& capabilities,
                         const Poll& poll);

// Writes `document` to a new file as canonical JSON. Throws Failure (IO_ERROR).
void write_json(const std::filesystem::path& file, const json& document);

// The directory in which a new store named `name` is built, in the directory `work`. It is removed
// with the object unless it was published.
class Staging {
public:
    // Throws Failure: INVALID_STATE (reason "exists") when something has the store's name,
    // IO_ERROR.
    Staging(std::filesystem::path work, std::string name);
    Staging(const Staging&) = delete;
    Staging& operator=(const Staging&) = delete;
    ~Staging();

    const std::filesystem::path& path() const noexcept { return path_; }

    // Gives the directory the store's name; nothing may have a file of it open. Throws Failure:
    // INVALID_STATE (reason "exists"), IO_ERROR.
    void publish();

private:
    std::filesystem::path work_;
    std::string name_;
    std::filesystem::path path_;
    bool published_ = false;
};

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_STORE_HPP
