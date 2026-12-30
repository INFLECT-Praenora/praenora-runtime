#include "array_store/documents.hpp"

#include "array_store/fill_value.hpp"
#include "array_store/names.hpp"
#include "array_store/parse.hpp"

#include <praenora/sdk/href.hpp>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <utility>

namespace praenora::detail::array_store {

namespace {

namespace fs = std::filesystem;
using Pointer = json::json_pointer;

std::string where(const Pointer& pointer) {
    return pointer.empty() ? std::string("the document") : pointer.to_string();
}

// Refuses a member of `object` that is not one of `known`; nlohmann/json keeps the members in the
// order of their names, so the first one reported is the first by name.
void only_known(const json& object, const Pointer& pointer,
                std::initializer_list<std::string_view> known) {
    for (const auto& item : object.items()) {
        if (std::find(known.begin(), known.end(), item.key()) == known.end()) {
            const Pointer member = pointer / item.key();
            invalid(member, "there is no member " + member.to_string());
        }
    }
}

const json& required(const json& object, const Pointer& pointer, const char* name) {
    const auto found = object.find(name);
    if (found == object.end()) {
        invalid(pointer / name, where(pointer / name) + " is missing");
    }
    return *found;
}

std::string read_string(const json& value, const Pointer& pointer) {
    if (!value.is_string()) {
        invalid(pointer, where(pointer) + " is not a string");
    }
    return value.get<std::string>();
}

// An integer from `least` to `most`.
std::uint64_t read_integer(const json& value, const Pointer& pointer, std::uint64_t least,
                           std::uint64_t most) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() < least ||
        value.get<std::uint64_t>() > most) {
        invalid(pointer, where(pointer) + " is not an integer from " + std::to_string(least) +
                             " to " + std::to_string(most));
    }
    return value.get<std::uint64_t>();
}

Extents read_extents(const json& value, const Pointer& pointer, std::uint64_t least) {
    if (!value.is_array()) {
        invalid(pointer, where(pointer) + " is not an array of integers");
    }
    if (value.size() > PRAENORA_ARRAY_MAX_RANK) {
        invalid(pointer, where(pointer) + " has more than " +
                             std::to_string(PRAENORA_ARRAY_MAX_RANK) + " entries");
    }
    Extents extents;
    extents.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        extents.push_back(read_integer(value[i], pointer / i, least, kMaxExtent));
    }
    return extents;
}

std::optional<Extents> read_optional_extents(const json& document, const char* name) {
    const auto found = document.find(name);
    if (found == document.end()) {
        return std::nullopt;
    }
    return read_extents(*found, Pointer() / name, 0);
}

json read_attributes(const json& document) {
    const auto found = document.find("attributes");
    if (found == document.end()) {
        return json::object();
    }
    if (!found->is_object()) {
        invalid(Pointer("/attributes"), "/attributes is not an object");
    }
    return *found;
}

std::string read_name(const json& document, NameOf what) {
    const Pointer pointer("/name");
    const std::string name = read_string(required(document, Pointer(), "name"), pointer);
    const std::string error = name_error(name, what);
    if (!error.empty()) {
        invalid(pointer, std::string("/name cannot name ") +
                             (what == NameOf::store ? "a store" : "an array") + ": " + error);
    }
    return name;
}

std::optional<std::string> read_sha256(const json& document) {
    const auto found = document.find("directory_sha256");
    if (found == document.end()) {
        return std::nullopt;
    }
    const Pointer pointer("/directory_sha256");
    const std::string digest = read_string(*found, pointer);
    const bool well_formed =
        digest.size() == 64 && std::all_of(digest.begin(), digest.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
    if (!well_formed) {
        invalid(pointer, "/directory_sha256 is not 64 lowercase hexadecimal digits");
    }
    return digest;
}

// Why `href` cannot name a store below the work root, or an empty string: it is not a relative path
// of the form that the href of a model has, or a segment starts with '.', as the name of a store
// that is not published yet does.
std::string store_href_error(std::string_view href) {
    const std::string_view error = sdk::detail::href_form_error(href);
    if (!error.empty()) {
        return std::string(error);
    }
    if (href.substr(0, 5) == "data:") {
        return "a data: URI";
    }
    if (href.front() == '.' || href.find("/.") != std::string_view::npos) {
        return "a segment that starts with '.'";
    }
    return {};
}

fs::path read_directory(const json& directories, const char* name) {
    const Pointer pointer = Pointer("/directories") / name;
    const std::string text =
        read_string(required(directories, Pointer("/directories"), name), pointer);
    fs::path path = fs::u8path(text);
    if (text.find('\0') != std::string::npos || !path.is_absolute()) {
        invalid(pointer, where(pointer) + " is not an absolute path");
    }
    return path;
}

bool offers(const std::vector<std::string>& list, std::string_view name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

Dimensions read_dimensions(const json& value, std::size_t rank) {
    const Pointer pointer("/dimensions");
    if (!value.is_array() || value.size() != rank) {
        invalid(pointer, "/dimensions is not an array with one entry for each of the " +
                             std::to_string(rank) + " axes");
    }
    Dimensions names;
    for (std::size_t axis = 0; axis < rank; ++axis) {
        if (value[axis].is_null()) {
            names.emplace_back();
        } else if (value[axis].is_string()) {
            names.emplace_back(value[axis].get<std::string>());
        } else {
            invalid(pointer / axis, where(pointer / axis) + " is neither a string nor null");
        }
    }
    return names;
}

// "chunks" or "shards": an extent of at least 1 for each axis.
Extents read_grid(const json& document, const char* name, std::size_t rank) {
    const Pointer pointer = Pointer() / name;
    Extents grid = read_extents(document.at(name), pointer, 1);
    if (grid.size() != rank) {
        invalid(pointer, where(pointer) + " does not have one entry for each of the " +
                             std::to_string(rank) + " axes");
    }
    return grid;
}

void check_grid_size(const Extents& grid, std::size_t item, const std::string& what) {
    const std::optional<std::uint64_t> bytes = byte_span(grid, item);
    if (!bytes || *bytes > PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE) {
        exhausted("chunk", bytes, PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE,
                  what + " holds more than 128 MiB");
    }
}

Extents read_shards(const json& document, const Extents& chunks) {
    const Pointer pointer("/shards");
    if (document.find("chunks") == document.end()) {
        invalid(pointer, "/shards needs /chunks, of which it is a multiple");
    }
    if (chunks.size() == PRAENORA_ARRAY_MAX_RANK) {
        invalid(pointer, "/shards needs an array with fewer than " +
                             std::to_string(PRAENORA_ARRAY_MAX_RANK) +
                             " axes: the index of a shard has one more than the array");
    }
    Extents shards = read_grid(document, "shards", chunks.size());
    for (std::size_t axis = 0; axis < shards.size(); ++axis) {
        if (shards[axis] % chunks[axis] != 0) {
            invalid(pointer / axis, where(pointer / axis) + " is not a multiple of " +
                                        where(Pointer("/chunks") / axis));
        }
    }
    return shards;
}

void check_shard_chunks(const Extents& shards, const Extents& chunks) {
    const std::optional<std::uint64_t> count =
        chunks_touched(Region{Extents(shards.size(), 0), shards}, chunks);
    if (!count || *count > PRAENORA_ARRAY_STORE_MAX_CHUNKS) {
        exhausted("chunks", count, PRAENORA_ARRAY_STORE_MAX_CHUNKS,
                  "a shard holds more than " + std::to_string(PRAENORA_ARRAY_STORE_MAX_CHUNKS) +
                      " chunks");
    }
}

// The compression that the document names, or nothing.
std::optional<Compression> read_compression(const json& document) {
    const auto found = document.find("compression");
    if (found == document.end()) {
        return std::nullopt;
    }
    const Pointer pointer("/compression");
    if (!found->is_object()) {
        invalid(pointer, "/compression is not an object");
    }
    only_known(*found, pointer, {"name", "level"});
    Compression compression;
    compression.name = read_string(required(*found, pointer, "name"), pointer / "name");
    if (compression.name == "none") {
        only_known(*found, pointer, {"name"});
        return compression;
    }
    if (compression.name != "gzip" && compression.name != "zstd") {
        invalid(pointer / "name", "/compression/name is none of 'gzip', 'none' and 'zstd'");
    }
    compression.level = 1;
    const auto level = found->find("level");
    if (level != found->end()) {
        compression.level = static_cast<int>(
            read_integer(*level, pointer / "level", 1, compression.name == "gzip" ? 9 : 22));
    }
    return compression;
}

// The request against what the provider offers, then against the size limits.
void check_offered(const ArrayRequest& request, const Capabilities& capabilities) {
    if (!offers(capabilities.compressions, request.compression.name)) {
        fail(PRAENORA_STATUS_UNSUPPORTED,
             "the provider does not compress with '" + request.compression.name + "'",
             {{"pointer", "/compression/name"}, {"reason", "compression"}});
    }
    if (request.shards && !capabilities.sharding) {
        fail(PRAENORA_STATUS_UNSUPPORTED, "the provider does not write shards",
             {{"pointer", "/shards"}, {"reason", "shards"}});
    }
}

void check_limits(const ArrayRequest& request) {
    const std::size_t item = praenora_dtype_size(request.dtype);
    check_grid_size(request.chunks, item, "a chunk");
    if (request.shards) {
        check_grid_size(*request.shards, item, "a shard");
        check_shard_chunks(*request.shards, request.chunks);
    }
}

} // namespace

json read_document(praenora_bytes bytes, const std::string& what, const Pointer& root) {
    if (!readable(bytes)) {
        fail(PRAENORA_STATUS_INVALID_ARGUMENT, what + " is NULL with a size");
    }
    if (bytes.size > PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE) {
        exhausted("document", bytes.size, PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE,
                  what + " is larger than 16 MiB");
    }
    if (bytes.size == 0) {
        return json::object();
    }
    return parse_object(std::string_view(bytes.data, bytes.size), what, root);
}

Directories read_directories(praenora_bytes create_json) {
    const json document = read_document(create_json, "the create document");
    const Pointer pointer("/directories");
    const json& directories = required(document, Pointer(), "directories");
    if (!directories.is_object()) {
        invalid(pointer, "/directories is not an object");
    }
    Directories result;
    result.base = read_directory(directories, "base");
    result.work = read_directory(directories, "work");
    result.work_root = read_directory(directories, "work_root");
    result.prefix = result.work.lexically_relative(result.work_root).generic_u8string();
    if (!store_href_error(result.prefix).empty()) {
        invalid(pointer / "work", "/directories/work is not a directory below "
                                  "/directories/work_root that an href can name");
    }
    return result;
}

SessionOptions read_options(praenora_bytes options_json) {
    const Pointer root("/options");
    const json document = read_document(options_json, "the options", root);
    only_known(document, root, {"concurrency", "max_buffer_bytes"});
    SessionOptions options;
    if (const auto found = document.find("concurrency"); found != document.end()) {
        options.concurrency =
            static_cast<unsigned>(read_integer(*found, root / "concurrency", 1, 256));
    }
    if (const auto found = document.find("max_buffer_bytes"); found != document.end()) {
        options.max_buffer_bytes = read_integer(*found, root / "max_buffer_bytes", 1, kMaxExtent);
    }
    return options;
}

Reference read_reference(praenora_bytes reference_json) {
    const json document = read_document(reference_json, "the store reference");
    only_known(document, Pointer(), {"href", "directory_sha256"});
    const Pointer pointer("/href");
    Reference reference;
    reference.location = read_string(required(document, Pointer(), "href"), pointer);
    const std::string error = store_href_error(reference.location);
    if (!error.empty()) {
        invalid(pointer, "/href does not name a store below the work root: " + error);
    }
    reference.sha256 = read_sha256(document);
    return reference;
}

Reference read_path(praenora_bytes path_json) {
    const json document = read_document(path_json, "the path document");
    only_known(document, Pointer(), {"path", "directory_sha256"});
    const Pointer pointer("/path");
    Reference reference;
    reference.location = read_string(required(document, Pointer(), "path"), pointer);
    if (reference.location.empty() || reference.location.find('\0') != std::string::npos) {
        invalid(pointer, "/path is empty or holds a U+0000");
    }
    reference.sha256 = read_sha256(document);
    return reference;
}

ReadRequest read_read_request(praenora_bytes request_json) {
    const json document = read_document(request_json, "the request");
    only_known(document, Pointer(), {"array", "origin", "shape"});
    ReadRequest request;
    request.array = read_string(required(document, Pointer(), "array"), Pointer("/array"));
    request.origin = read_optional_extents(document, "origin");
    request.shape = read_optional_extents(document, "shape");
    return request;
}

WriteRequest read_write_request(praenora_bytes request_json) {
    const json document = read_document(request_json, "the request");
    only_known(document, Pointer(), {"array", "origin"});
    WriteRequest request;
    request.array = read_string(required(document, Pointer(), "array"), Pointer("/array"));
    request.origin = read_optional_extents(document, "origin");
    return request;
}

StoreRequest read_store_request(praenora_bytes store_json) {
    const json document = read_document(store_json, "the store's description");
    only_known(document, Pointer(), {"name", "attributes", "digest"});
    StoreRequest request;
    request.name = read_name(document, NameOf::store);
    request.attributes = read_attributes(document);
    if (const auto found = document.find("digest"); found != document.end()) {
        if (!found->is_boolean()) {
            invalid(Pointer("/digest"), "/digest is neither true nor false");
        }
        request.digest = found->get<bool>();
    }
    return request;
}

ArrayRequest read_array_request(praenora_bytes array_json, const Capabilities& capabilities) {
    const json document = read_document(array_json, "the array's description");
    only_known(document, Pointer(),
               {"name", "dtype", "shape", "dimensions", "attributes", "chunks", "shards",
                "compression", "fill_value"});
    ArrayRequest request;
    request.name = read_name(document, NameOf::array);
    const std::string dtype =
        read_string(required(document, Pointer(), "dtype"), Pointer("/dtype"));
    request.dtype = dtype_named(dtype);
    if (request.dtype == 0) {
        invalid(Pointer("/dtype"), "/dtype is not the name of a data type of the service");
    }
    const std::size_t item = praenora_dtype_size(request.dtype);
    request.shape = read_extents(required(document, Pointer(), "shape"), Pointer("/shape"), 0);
    if (byte_span(request.shape, item).value_or(UINT64_MAX) > kMaxStoredSize) {
        invalid(Pointer("/shape"), "/shape spans more than 2^60 bytes");
    }
    const std::size_t rank = request.shape.size();
    if (const auto found = document.find("dimensions"); found != document.end()) {
        Dimensions names = read_dimensions(*found, rank);
        if (std::any_of(names.begin(), names.end(), [](const auto& name) { return !!name; })) {
            request.dimensions = std::move(names);
        }
    }
    request.attributes = read_attributes(document);
    const bool chunked = document.find("chunks") != document.end();
    request.chunks =
        chunked ? read_grid(document, "chunks", rank) : default_chunks(request.shape, item);
    if (document.find("shards") != document.end()) {
        request.shards = read_shards(document, request.chunks);
    }
    const bool has_zstd = offers(capabilities.compressions, "zstd");
    request.compression = read_compression(document).value_or(
        has_zstd ? Compression{"zstd", 1} : Compression{"none", 0});
    const auto fill = document.find("fill_value");
    request.fill_value = fill != document.end() ? *fill : default_fill_value(request.dtype);
    if (!fill_element(request.dtype, request.fill_value, FillFrom::module)) {
        invalid(Pointer("/fill_value"), "/fill_value is not a value of the type " + dtype);
    }
    check_offered(request, capabilities);
    check_limits(request);
    return request;
}

std::uint32_t dtype_named(std::string_view name) noexcept {
    for (std::uint32_t dtype = PRAENORA_DTYPE_BOOL; dtype <= PRAENORA_DTYPE_COMPLEX128; ++dtype) {
        if (name == praenora_dtype_name(dtype)) {
            return dtype;
        }
    }
    return 0;
}

} // namespace praenora::detail::array_store
