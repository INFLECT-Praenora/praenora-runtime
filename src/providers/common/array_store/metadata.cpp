#include "array_store/metadata.hpp"

#include "array_store/fill_value.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace praenora::detail::array_store {

namespace {

// The metadata is not what Zarr v3 says: DATA_INVALID.
[[noreturn]] void malformed(const std::string& message) {
    fail(PRAENORA_STATUS_DATA_INVALID, "the metadata is not valid: " + message,
         {{"reason", "metadata"}});
}

// The metadata has a feature that the service does not read: UNSUPPORTED.
[[noreturn]] void not_read(const char* reason, const std::string& message) {
    fail(PRAENORA_STATUS_UNSUPPORTED, message + " is not read", {{"reason", reason}});
}

const json& member(const json& object, const char* name, const std::string& of) {
    const auto found = object.find(name);
    if (found == object.end()) {
        malformed(of + " has no '" + name + "'");
    }
    return *found;
}

// Refuses a member that Zarr v3 does not define, unless it says that it need not be understood. A
// consolidated_metadata that is null, as some versions of zarr-python write it, says nothing.
void only_defined(const json& document, std::initializer_list<std::string_view> defined) {
    for (const auto& item : document.items()) {
        if (std::find(defined.begin(), defined.end(), item.key()) != defined.end()) {
            continue;
        }
        const json& value = item.value();
        if (value.is_object() && value.contains("must_understand") &&
            value.at("must_understand") == false) {
            continue;
        }
        if (value.is_null() && item.key() == "consolidated_metadata") {
            continue;
        }
        not_read("metadata", "the member '" + item.key() + "'");
    }
}

void check_format(const json& document, const char* reason) {
    const json& format = member(document, "zarr_format", "zarr.json");
    if (!format.is_number_integer()) {
        malformed("'zarr_format' is not an integer");
    }
    if (format != 3) {
        not_read(reason, "Zarr format " + format.dump());
    }
}

json read_attributes(const json& document) {
    const auto found = document.find("attributes");
    if (found == document.end()) {
        return json::object();
    }
    if (!found->is_object()) {
        malformed("'attributes' is not an object");
    }
    return *found;
}

// Refuses a member of `object`, which is `what`, that is not one of `known`: it is a feature, and
// may change what the data mean.
void only_known(const json& object, const std::string& what, const char* reason,
                std::initializer_list<std::string_view> known) {
    for (const auto& item : object.items()) {
        if (std::find(known.begin(), known.end(), item.key()) == known.end()) {
            not_read(reason, "the member '" + item.key() + "' of " + what);
        }
    }
}

// An extension point of Zarr v3 (a data type, a chunk grid, a chunk key encoding, a codec): an
// object with a "name" and, where it needs one, a "configuration", or the name alone.
struct Extension {
    std::string name;
    json configuration = json::object();
};

// `reason` is that of a member that is not known. Whether the extension must be understood does
// not matter: one that is not understood is refused.
Extension read_extension(const json& value, const std::string& what, const char* reason) {
    if (value.is_string()) {
        return {value.get<std::string>(), json::object()};
    }
    if (!value.is_object()) {
        malformed(what + " is neither an object nor a name");
    }
    const json& name = member(value, "name", what);
    if (!name.is_string()) {
        malformed("the name of " + what + " is not a string");
    }
    Extension extension{name.get<std::string>(), json::object()};
    if (const auto found = value.find("configuration"); found != value.end()) {
        if (!found->is_object()) {
            malformed("the configuration of " + what + " is not an object");
        }
        extension.configuration = *found;
    }
    if (const auto found = value.find("must_understand");
        found != value.end() && !found->is_boolean()) {
        malformed("the 'must_understand' of " + what + " is neither true nor false");
    }
    only_known(value, what, reason, {"name", "configuration", "must_understand"});
    return extension;
}

json extension_json(const std::string& name, const json& configuration) {
    json extension = {{"name", name}};
    if (!configuration.empty()) {
        extension["configuration"] = configuration;
    }
    return extension;
}

Extents read_extents(const json& value, std::uint64_t least, const std::string& what) {
    if (!value.is_array()) {
        malformed(what + " is not an array");
    }
    Extents extents;
    for (const json& entry : value) {
        if (!entry.is_number_unsigned() || entry.get<std::uint64_t>() < least) {
            malformed(what + " holds something other than integers of at least " +
                      std::to_string(least));
        }
        extents.push_back(entry.get<std::uint64_t>());
    }
    return extents;
}

void same_rank(const Extents& extents, std::size_t rank, const std::string& what) {
    if (extents.size() != rank) {
        malformed(what + " does not have one entry for each axis");
    }
}

// ---------------------------------------------------------------------------------------------
// Codecs.

// The most codecs in one list. No writer needs so many; an engine may recurse once for each.
constexpr std::size_t kMaxCodecs = 16;

// The largest block of blosc (BLOSC_MAX_BLOCKSIZE of blosc.h).
constexpr std::int64_t kMaxBloscBlockSize = 715827542;

using CodecCheck = void (*)(const json& configuration, std::uint32_t dtype, std::size_t rank);

[[noreturn]] void bad_codec(const std::string& codec, const std::string& what) {
    malformed("the codec '" + codec + "' has " + what);
}

void only_configured(const std::string& codec, const json& configuration,
                     std::initializer_list<std::string_view> known) {
    only_known(configuration, "the codec '" + codec + "'", "codec", known);
}

std::int64_t integer_setting(const std::string& codec, const json& configuration, const char* name,
                             std::int64_t least, std::int64_t most) {
    const auto found = configuration.find(name);
    if (found == configuration.end() || !found->is_number_integer() ||
        (found->is_number_unsigned() &&
         found->get<std::uint64_t>() > static_cast<std::uint64_t>(most)) ||
        found->get<std::int64_t>() < least || found->get<std::int64_t>() > most) {
        bad_codec(codec, std::string("no '") + name + "' from " + std::to_string(least) + " to " +
                             std::to_string(most));
    }
    return found->get<std::int64_t>();
}

std::string name_setting(const std::string& codec, const json& configuration, const char* name,
                         std::initializer_list<std::string_view> values) {
    const auto found = configuration.find(name);
    if (found == configuration.end() || !found->is_string() ||
        std::find(values.begin(), values.end(), found->get_ref<const std::string&>()) ==
            values.end()) {
        bad_codec(codec, std::string("no valid '") + name + "'");
    }
    return found->get<std::string>();
}

void check_transpose(const json& configuration, std::uint32_t, std::size_t rank) {
    only_configured("transpose", configuration, {"order"});
    const Extents order =
        read_extents(member(configuration, "order", "the codec 'transpose'"), 0, "its order");
    std::vector<bool> seen(rank, false);
    for (const std::uint64_t axis : order) {
        if (order.size() != rank || axis >= rank || seen[static_cast<std::size_t>(axis)]) {
            bad_codec("transpose", "an order that does not name every axis once");
        }
        seen[static_cast<std::size_t>(axis)] = true;
    }
    if (order.size() != rank) {
        bad_codec("transpose", "an order that does not name every axis once");
    }
}

void check_bytes(const json& configuration, std::uint32_t dtype, std::size_t) {
    only_configured("bytes", configuration, {"endian"});
    if (configuration.contains("endian") || praenora_dtype_size(dtype) > 1) {
        name_setting("bytes", configuration, "endian", {"little", "big"});
    }
}

void check_gzip(const json& configuration, std::uint32_t, std::size_t) {
    only_configured("gzip", configuration, {"level"});
    integer_setting("gzip", configuration, "level", 0, 9);
}

void check_zstd(const json& configuration, std::uint32_t, std::size_t) {
    only_configured("zstd", configuration, {"level", "checksum"});
    integer_setting("zstd", configuration, "level", -131072, 22);
    if (configuration.contains("checksum") && !configuration.at("checksum").is_boolean()) {
        bad_codec("zstd", "a 'checksum' that is neither true nor false");
    }
}

void check_crc32c(const json& configuration, std::uint32_t, std::size_t) {
    only_configured("crc32c", configuration, {});
}

void check_blosc(const json& configuration, std::uint32_t, std::size_t) {
    only_configured("blosc", configuration,
                    {"cname", "clevel", "shuffle", "typesize", "blocksize"});
    const std::string compressor =
        name_setting("blosc", configuration, "cname",
                     {"blosclz", "lz4", "lz4hc", "snappy", "zlib", "zstd"});
    if (compressor == "snappy") {
        not_read("codec", "the compressor 'snappy' of the codec 'blosc'");
    }
    integer_setting("blosc", configuration, "clevel", 0, 9);
    integer_setting("blosc", configuration, "blocksize", 0, kMaxBloscBlockSize);
    const std::string shuffle = name_setting("blosc", configuration, "shuffle",
                                             {"noshuffle", "shuffle", "bitshuffle"});
    if (configuration.contains("typesize") || shuffle != "noshuffle") {
        integer_setting("blosc", configuration, "typesize", 1, 255);
    }
}

enum class CodecKind { array_to_array, array_to_bytes, bytes_to_bytes };

struct CodecRule {
    std::string_view name;
    CodecKind kind;
    CodecCheck check; // nullptr for the codec of shards, which read_codecs() handles
};

constexpr CodecRule kCodecRules[] = {
    {"transpose", CodecKind::array_to_array, &check_transpose},
    {"bytes", CodecKind::array_to_bytes, &check_bytes},
    {"sharding_indexed", CodecKind::array_to_bytes, nullptr},
    {"blosc", CodecKind::bytes_to_bytes, &check_blosc},
    {"crc32c", CodecKind::bytes_to_bytes, &check_crc32c},
    {"gzip", CodecKind::bytes_to_bytes, &check_gzip},
    {"zstd", CodecKind::bytes_to_bytes, &check_zstd},
};

const CodecRule& codec_rule(const std::string& name, const Capabilities& capabilities) {
    const auto rule = std::find_if(std::begin(kCodecRules), std::end(kCodecRules),
                                   [&](const CodecRule& each) { return each.name == name; });
    if (rule == std::end(kCodecRules) ||
        std::find(capabilities.codecs.begin(), capabilities.codecs.end(), name) ==
            capabilities.codecs.end()) {
        not_read("codec", "the codec '" + name + "'");
    }
    return *rule;
}

// Refuses a chain of codecs of which a few bytes could fill the memory. Decoding goes from the last
// codec to the first. A decompressor that hands its output on piece by piece stops once the array
// has its bytes; but blosc decodes all of its input at once, and crc32c finds its checksum at the
// end, so where the size of that input is not known, what the codecs after them make of a chunk,
// which is as large as its bytes say, is kept as a whole. So no compressor may follow them there.
class Chain {
public:
    void add(const std::string& codec) {
        const bool compresses = codec == "blosc" || codec == "gzip" || codec == "zstd";
        if (compresses && !keeps_.empty()) {
            not_read("codec", "the codec '" + codec + "' after '" + keeps_ + "'");
        }
        if (codec == "blosc" || (codec == "crc32c" && compressed_)) {
            keeps_ = codec;
        }
        compressed_ = compressed_ || compresses;
    }

private:
    bool compressed_ = false; // whether the size of what the next codec encodes varies
    std::string keeps_;       // the last codec that needs all of its input
};

// What reading a list of codecs needs to know of the array.
struct CodecScope {
    std::uint32_t dtype;
    std::size_t rank;
    const Capabilities& capabilities;
};

struct Shards {
    Extents chunks; // of the codec of shards; empty without one
    bool found = false;
};

json read_codecs(const json& list, const CodecScope& scope, Shards* shards);

// The configuration of the codec of shards, checked and with its defaults.
json read_shard_configuration(const json& configuration, const CodecScope& scope, Shards& shards) {
    const std::string codec = "sharding_indexed", of = "the codec 'sharding_indexed'";
    only_configured(codec, configuration,
                    {"chunk_shape", "codecs", "index_codecs", "index_location"});
    if (scope.rank == PRAENORA_ARRAY_MAX_RANK) {
        not_read("codec", of + " in an array with " + std::to_string(scope.rank) + " axes");
    }
    shards.found = true;
    shards.chunks = read_extents(member(configuration, "chunk_shape", of), 1,
                                 "the 'chunk_shape' of " + of);
    same_rank(shards.chunks, scope.rank, "the 'chunk_shape' of " + of);
    json result = {{"chunk_shape", shards.chunks}, {"index_location", "end"}};
    result["codecs"] = read_codecs(member(configuration, "codecs", of), scope, nullptr);
    // The index is an array of 64-bit integers with one axis more. Its size must be known before
    // it is read, so nothing may compress it.
    const json index_codecs =
        read_codecs(member(configuration, "index_codecs", of),
                    {PRAENORA_DTYPE_UINT64, scope.rank + 1, scope.capabilities}, nullptr);
    for (const json& each : index_codecs) {
        const std::string& name = each.at("name").get_ref<const std::string&>();
        if (name != "bytes" && name != "crc32c") {
            not_read("codec", "the codec '" + name + "' for the index of shards");
        }
    }
    result["index_codecs"] = index_codecs;
    if (configuration.contains("index_location")) {
        result["index_location"] =
            name_setting(codec, configuration, "index_location", {"start", "end"});
    }
    return result;
}

// Checks the codecs of an array and returns them in their long form. `shards` receives the codec
// of shards; where it is nullptr there may be none.
json read_codecs(const json& list, const CodecScope& scope, Shards* shards) {
    if (!list.is_array()) {
        malformed("'codecs' is not an array");
    }
    if (list.size() > kMaxCodecs) {
        not_read("codec", "a list of more than " + std::to_string(kMaxCodecs) + " codecs");
    }
    json result = json::array();
    Chain chain;
    bool bytes = false; // whether a codec has made bytes of the array
    for (const json& entry : list) {
        const Extension codec = read_extension(entry, "a codec", "codec");
        const CodecRule& rule = codec_rule(codec.name, scope.capabilities);
        if ((rule.kind == CodecKind::bytes_to_bytes) != bytes) {
            malformed("the codec '" + codec.name + "' is out of place");
        }
        bytes = bytes || rule.kind == CodecKind::array_to_bytes;
        if (rule.check != nullptr) {
            rule.check(codec.configuration, scope.dtype, scope.rank);
            chain.add(codec.name);
            result.push_back(extension_json(codec.name, codec.configuration));
        } else if (shards == nullptr || list.size() != 1) {
            not_read("codec", "the codec 'sharding_indexed' beside or inside another one");
        } else {
            result.push_back(extension_json(
                codec.name, read_shard_configuration(codec.configuration, scope, *shards)));
        }
    }
    if (!bytes) {
        malformed("no codec makes bytes of the array");
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// The other members of an array.

std::uint32_t read_dtype(const json& document) {
    const json& type = member(document, "data_type", "zarr.json");
    const Extension extension = read_extension(type, "'data_type'", "dtype");
    const std::uint32_t dtype = dtype_named(extension.name);
    if (dtype == 0) {
        not_read("dtype", "the data type '" + extension.name + "'");
    }
    only_known(extension.configuration, "the data type '" + extension.name + "'", "dtype", {});
    return dtype;
}

Extents read_shape(const json& document) {
    Extents shape = read_extents(member(document, "shape", "zarr.json"), 0, "'shape'");
    if (shape.size() > PRAENORA_ARRAY_MAX_RANK) {
        not_read("metadata", "an array with " + std::to_string(shape.size()) + " axes");
    }
    if (std::any_of(shape.begin(), shape.end(),
                    [](std::uint64_t extent) { return extent > kMaxStoredSize; })) {
        not_read("metadata", "an array with an extent of more than 2^60");
    }
    return shape;
}

Extents read_grid(const json& document, std::size_t rank) {
    const Extension grid =
        read_extension(member(document, "chunk_grid", "zarr.json"), "'chunk_grid'", "metadata");
    if (grid.name != "regular") {
        not_read("metadata", "the chunk grid '" + grid.name + "'");
    }
    only_known(grid.configuration, "'chunk_grid'", "metadata", {"chunk_shape"});
    Extents chunks = read_extents(member(grid.configuration, "chunk_shape", "'chunk_grid'"), 1,
                                  "'chunk_shape'");
    same_rank(chunks, rank, "'chunk_shape'");
    return chunks;
}

json read_chunk_keys(const json& document) {
    const Extension keys = read_extension(member(document, "chunk_key_encoding", "zarr.json"),
                                          "'chunk_key_encoding'", "metadata");
    if (keys.name != "default" && keys.name != "v2") {
        not_read("metadata", "the chunk key encoding '" + keys.name + "'");
    }
    only_known(keys.configuration, "'chunk_key_encoding'", "metadata", {"separator"});
    std::string separator = keys.name == "default" ? "/" : ".";
    if (const auto found = keys.configuration.find("separator");
        found != keys.configuration.end()) {
        if (*found != "/" && *found != ".") {
            malformed("the separator of 'chunk_key_encoding' is neither '/' nor '.'");
        }
        separator = found->get<std::string>();
    }
    return extension_json(keys.name, {{"separator", separator}});
}

std::optional<Dimensions> read_dimension_names(const json& document, std::size_t rank) {
    const auto found = document.find("dimension_names");
    if (found == document.end() || found->is_null()) {
        return std::nullopt;
    }
    if (!found->is_array() || found->size() != rank) {
        malformed("'dimension_names' does not have one entry for each axis");
    }
    Dimensions names;
    bool any = false;
    for (const json& name : *found) {
        if (!name.is_null() && !name.is_string()) {
            malformed("'dimension_names' holds something other than strings and null");
        }
        names.push_back(name.is_null() ? std::nullopt
                                       : std::optional<std::string>(name.get<std::string>()));
        any = any || names.back().has_value();
    }
    return any ? std::optional<Dimensions>(std::move(names)) : std::nullopt;
}

void check_limits(const ArrayMetadata& array) {
    const std::optional<std::uint64_t> bytes =
        byte_span(array.chunks, praenora_dtype_size(array.dtype));
    if (!bytes || *bytes > PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE) {
        exhausted("chunk", bytes, PRAENORA_ARRAY_STORE_MAX_READ_CHUNK_SIZE,
                  "a chunk of the array holds more than 512 MiB");
    }
    if (!array.shards) {
        return;
    }
    const std::optional<std::uint64_t> count =
        chunks_touched(Region{Extents(array.chunks.size(), 0), *array.shards}, array.chunks);
    if (!count || *count > PRAENORA_ARRAY_STORE_MAX_CHUNKS) {
        exhausted("chunks", count, PRAENORA_ARRAY_STORE_MAX_CHUNKS,
                  "a shard of the array holds more than " +
                      std::to_string(PRAENORA_ARRAY_STORE_MAX_CHUNKS) + " chunks");
    }
}

// The fill value for the engine, `element` being its bytes. A number of the type float16 goes by
// its bits, since an engine may round it to a float32 first and get another one.
json fill_for_engine(std::uint32_t dtype, const json& value, const std::string& element) {
    if (dtype != PRAENORA_DTYPE_FLOAT16 || !value.is_number()) {
        return value;
    }
    std::uint16_t bits = 0;
    std::memcpy(&bits, element.data(), sizeof bits);
    std::string text = "0x";
    for (const int shift : {12, 8, 4, 0}) {
        text += "0123456789abcdef"[bits >> shift & 0xF];
    }
    return text;
}

json dimensions_json(const std::optional<Dimensions>& dimensions) {
    if (!dimensions) {
        return nullptr;
    }
    json names = json::array();
    for (const std::optional<std::string>& name : *dimensions) {
        names.push_back(name ? json(*name) : json());
    }
    return names;
}

} // namespace

ArrayMetadata read_array_metadata(const json& document, const Capabilities& capabilities) {
    check_format(document, "metadata");
    only_defined(document, {"zarr_format", "node_type", "shape", "data_type", "chunk_grid",
                            "chunk_key_encoding", "fill_value", "codecs", "attributes",
                            "dimension_names", "storage_transformers"});
    ArrayMetadata array;
    array.dtype = read_dtype(document);
    array.shape = read_shape(document);
    const std::size_t rank = array.shape.size();
    const Extents grid = read_grid(document, rank);
    const json keys = read_chunk_keys(document);
    if (const auto found = document.find("storage_transformers"); found != document.end()) {
        if (!found->is_array()) {
            malformed("'storage_transformers' is not an array");
        }
        if (!found->empty()) {
            not_read("metadata", "an array with storage transformers");
        }
    }
    Shards shards;
    const json codecs = read_codecs(member(document, "codecs", "zarr.json"),
                                    {array.dtype, rank, capabilities}, &shards);
    if (shards.found) {
        for (std::size_t axis = 0; axis < rank; ++axis) {
            if (grid[axis] % shards.chunks[axis] != 0) {
                malformed("the chunks of a shard do not divide it");
            }
        }
        array.chunks = shards.chunks;
        array.shards = grid;
    } else {
        array.chunks = grid;
    }
    const json& fill_value = member(document, "fill_value", "zarr.json");
    const std::optional<std::string> fill =
        fill_element(array.dtype, fill_value, FillFrom::metadata);
    if (!fill) {
        malformed("'fill_value' is not a value of the data type");
    }
    array.fill = *fill;
    array.attributes = read_attributes(document);
    array.dimensions = read_dimension_names(document, rank);
    check_limits(array);
    array.engine = {{"zarr_format", 3},
                    {"node_type", "array"},
                    {"shape", array.shape},
                    {"data_type", praenora_dtype_name(array.dtype)},
                    {"chunk_grid", extension_json("regular", {{"chunk_shape", grid}})},
                    {"chunk_key_encoding", keys},
                    {"fill_value", fill_for_engine(array.dtype, fill_value, array.fill)},
                    {"codecs", codecs}};
    return array;
}

json read_group_metadata(const json& document) {
    check_format(document, "zarr-format");
    const json& type = member(document, "node_type", "zarr.json");
    if (type == "array") {
        malformed("it is that of an array, not of a group of arrays");
    }
    if (type != "group") {
        malformed("'node_type' is not \"group\"");
    }
    only_defined(document, {"zarr_format", "node_type", "attributes"});
    return read_attributes(document);
}

json array_document(const ArrayRequest& request) {
    const bool one_byte = praenora_dtype_size(request.dtype) == 1;
    const json little = {{"endian", "little"}};
    json codecs = json::array({extension_json("bytes", one_byte ? json::object() : little)});
    if (request.compression.name == "gzip") {
        codecs.push_back(extension_json("gzip", {{"level", request.compression.level}}));
    } else if (request.compression.name == "zstd") {
        codecs.push_back(extension_json(
            "zstd", {{"level", request.compression.level}, {"checksum", false}}));
    }
    if (request.shards) {
        codecs = json::array({extension_json(
            "sharding_indexed",
            {{"chunk_shape", request.chunks},
             {"codecs", codecs},
             {"index_codecs",
              json::array({extension_json("bytes", little),
                           extension_json("crc32c", json::object())})},
             {"index_location", "end"}})});
    }
    json document = {
        {"zarr_format", 3},
        {"node_type", "array"},
        {"shape", request.shape},
        {"data_type", praenora_dtype_name(request.dtype)},
        {"chunk_grid",
         extension_json("regular", {{"chunk_shape", request.shards.value_or(request.chunks)}})},
        {"chunk_key_encoding", extension_json("default", {{"separator", "/"}})},
        {"fill_value", request.fill_value},
        {"codecs", codecs},
        {"attributes", request.attributes}};
    if (request.dimensions) {
        document["dimension_names"] = dimensions_json(request.dimensions);
    }
    return document;
}

json group_document(const json& attributes) {
    return {{"zarr_format", 3}, {"node_type", "group"}, {"attributes", attributes}};
}

json info_document(const StoreMetadata& store) {
    json arrays = json::object();
    for (const auto& [name, entry] : store.arrays) {
        if (const auto* failure = std::get_if<Failure>(&entry)) {
            arrays[name] = {{"unreadable", failure->message}};
            continue;
        }
        const auto& array = std::get<ArrayMetadata>(entry);
        arrays[name] = {{"dtype", praenora_dtype_name(array.dtype)},
                        {"shape", array.shape},
                        {"dimensions", dimensions_json(array.dimensions)},
                        {"chunks", array.chunks},
                        {"shards", array.shards ? json(*array.shards) : json()},
                        {"attributes", array.attributes}};
    }
    return {{"attributes", store.attributes}, {"arrays", arrays}};
}

} // namespace praenora::detail::array_store
