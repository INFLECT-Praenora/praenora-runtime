// The metadata of a Zarr v3 store as every provider of praenora.array-store@0 reads and writes it
// (src/providers/common/array_store/metadata.hpp and fill_value.hpp;
// docs/specs/array-store-service.md, "Metadata of other software"): what is read, what makes one
// array unreadable, and what the engine is told.
#include "array_store/documents.hpp"
#include "array_store/failure.hpp"
#include "array_store/fill_value.hpp"
#include "array_store/metadata.hpp"

#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace store = praenora::detail::array_store;
using store::Extents;
using store::Failure;
using store::FillFrom;
using store::json;

const store::Capabilities kAll{{"blosc", "bytes", "crc32c", "gzip", "sharding_indexed",
                                "transpose", "zstd"},
                               {"gzip", "none", "zstd"},
                               true};
const store::Capabilities kPlain{{"bytes"}, {"none"}, false};

// The zarr.json of an array of 10 x 4 float64, as zarr-python writes it, changed by `patch` (a
// JSON merge patch, in which null removes a member).
json array_json(const json& patch = json::object()) {
    json document = json::parse(R"({
        "zarr_format": 3, "node_type": "array", "shape": [10, 4], "data_type": "float64",
        "chunk_grid": {"name": "regular", "configuration": {"chunk_shape": [5, 4]}},
        "chunk_key_encoding": {"name": "default", "configuration": {"separator": "/"}},
        "fill_value": 0.0,
        "codecs": [{"name": "bytes", "configuration": {"endian": "little"}},
                   {"name": "zstd", "configuration": {"level": 0, "checksum": false}}],
        "attributes": {"units": "mM"}, "dimension_names": ["time", null],
        "storage_transformers": []})");
    document.merge_patch(patch);
    return json::parse(document.dump()); // as from a file: its integers are what the parser makes
}

json codecs(const std::string& list) { return {{"codecs", json::parse(list)}}; }

json sharded(const std::string& inner_codecs, const std::string& chunk_shape = "[5, 2]",
             const std::string& more = "") {
    return codecs(R"([{"name": "sharding_indexed", "configuration": {"chunk_shape": )" +
                  chunk_shape + R"(, "codecs": )" + inner_codecs +
                  R"(, "index_codecs": [{"name": "bytes", "configuration": {"endian": "little"}},
                                        {"name": "crc32c"}]}})" +
                  more + "]");
}

Failure failure_of(const std::function<void()>& call) {
    try {
        call();
    } catch (const Failure& failure) {
        return failure;
    }
    ADD_FAILURE() << "the call succeeded";
    return Failure{PRAENORA_STATUS_OK, "", json::object()};
}

void expect_failure(const json& document, praenora_status code, const std::string& reason,
                    const store::Capabilities& capabilities = kAll) {
    SCOPED_TRACE(document.dump());
    const Failure failure =
        failure_of([&] { store::read_array_metadata(document, capabilities); });
    EXPECT_EQ(failure.code, code) << failure.message;
    EXPECT_EQ(failure.details.value("reason", ""), reason) << failure.message;
}

template <class T> std::string raw(T value) {
    std::string bytes(sizeof value, '\0');
    std::memcpy(bytes.data(), &value, sizeof value);
    return bytes;
}

std::string half(std::uint16_t bits) { return raw(bits); }

} // namespace

TEST(ArrayStoreFillValue, FloatingPointNumbersAreRounded) {
    const auto element = [](std::uint32_t dtype, const json& value) {
        return store::fill_element(dtype, value, FillFrom::module).value_or("none");
    };
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT64, 0.1), raw(0.1));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT32, 0.1), raw(0.1f));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT32, 3.4028234663852886e38),
              raw(std::numeric_limits<float>::max()));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT32, 3.4028235677973366e38), "none");
    // IEEE 754 binary16: zeros, the smallest numbers, ties to even, a carry, the largest number.
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 0.0), half(0x0000));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, -0.0), half(0x8000));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 1), half(0x3C00));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, -2.5), half(0xC100));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 5.960464477539063e-08), half(0x0001));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 2.980232238769531e-08), half(0x0000));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 6.103515625e-05), half(0x0400));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 6.1005353927612305e-05), half(0x0400));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 2049), half(0x6800));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 2051), half(0x6802));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 4095.9), half(0x6C00));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 65519.9), half(0x7BFF));
    EXPECT_EQ(element(PRAENORA_DTYPE_FLOAT16, 65520), "none");
}

TEST(ArrayStoreFillValue, SpecialValuesAndBits) {
    const auto stored = [](std::uint32_t dtype, const json& value) {
        return store::fill_element(dtype, value, FillFrom::metadata).value_or("none");
    };
    EXPECT_EQ(stored(PRAENORA_DTYPE_FLOAT32, "Infinity"),
              raw(std::numeric_limits<float>::infinity()));
    EXPECT_EQ(stored(PRAENORA_DTYPE_FLOAT64, "-Infinity"),
              raw(-std::numeric_limits<double>::infinity()));
    EXPECT_EQ(stored(PRAENORA_DTYPE_FLOAT64, "NaN"), raw(std::uint64_t{0x7FF8000000000000}));
    EXPECT_EQ(stored(PRAENORA_DTYPE_FLOAT16, "0x7E01"), half(0x7E01));
    EXPECT_EQ(stored(PRAENORA_DTYPE_FLOAT32, "0x7fc00001"), raw(std::uint32_t{0x7FC00001}));
    EXPECT_EQ(stored(PRAENORA_DTYPE_COMPLEX64, json::array({"NaN", 1})),
              raw(std::uint32_t{0x7FC00000}) + raw(1.0f));
    for (const char* text : {"0x7fc0000", "0x7fc000000", "7fc00000", "0x7fc0000g", "nan", ""}) {
        EXPECT_EQ(stored(PRAENORA_DTYPE_FLOAT32, text), "none") << text;
    }
    // A module gives values, not bits.
    EXPECT_FALSE(store::fill_element(PRAENORA_DTYPE_FLOAT32, "0x7fc00000", FillFrom::module));
}

TEST(ArrayStoreFillValue, EveryTypeHasADefault) {
    for (std::uint32_t dtype = PRAENORA_DTYPE_BOOL; dtype <= PRAENORA_DTYPE_COMPLEX128; ++dtype) {
        const auto element =
            store::fill_element(dtype, store::default_fill_value(dtype), FillFrom::module);
        ASSERT_TRUE(element.has_value()) << praenora_dtype_name(dtype);
        EXPECT_EQ(element->size(), praenora_dtype_size(dtype));
    }
}

TEST(ArrayStoreMetadata, AnArrayIsRead) {
    const store::ArrayMetadata array = store::read_array_metadata(array_json(), kAll);
    EXPECT_EQ(array.dtype, PRAENORA_DTYPE_FLOAT64);
    EXPECT_EQ(array.shape, (Extents{10, 4}));
    EXPECT_EQ(array.chunks, (Extents{5, 4}));
    EXPECT_FALSE(array.shards.has_value());
    EXPECT_EQ(array.attributes, (json{{"units", "mM"}}));
    ASSERT_TRUE(array.dimensions.has_value());
    EXPECT_EQ(array.dimensions->at(0), "time");
    EXPECT_FALSE(array.dimensions->at(1).has_value());
    EXPECT_EQ(array.fill, raw(0.0));
}

TEST(ArrayStoreMetadata, TheEngineGetsWhatWasAccepted) {
    // Defaults written out, short forms made long, and nothing that an engine need not know:
    // attributes, the names of the axes, members to ignore.
    const store::ArrayMetadata array = store::read_array_metadata(
        array_json({{"chunk_key_encoding", "v2"},
                    {"consolidated_metadata", {{"must_understand", false}}},
                    {"storage_transformers", nullptr},
                    {"codecs", {{{"name", "bytes"}, {"configuration", {{"endian", "big"}}}},
                                "crc32c"}}}),
        kAll);
    EXPECT_EQ(array.engine, json::parse(R"({
        "zarr_format": 3, "node_type": "array", "shape": [10, 4], "data_type": "float64",
        "chunk_grid": {"name": "regular", "configuration": {"chunk_shape": [5, 4]}},
        "chunk_key_encoding": {"name": "v2", "configuration": {"separator": "."}},
        "fill_value": 0.0,
        "codecs": [{"name": "bytes", "configuration": {"endian": "big"}}, {"name": "crc32c"}]})"));
}

TEST(ArrayStoreMetadata, Shards) {
    const std::string inner = R"([{"name": "bytes", "configuration": {"endian": "little"}}])";
    const store::ArrayMetadata array = store::read_array_metadata(array_json(sharded(inner)), kAll);
    EXPECT_EQ(array.chunks, (Extents{5, 2}));
    EXPECT_EQ(array.shards, (Extents{5, 4}));

    // The chunks do not divide the shard, have another rank, or are none.
    expect_failure(array_json(sharded(inner, "[5, 3]")), PRAENORA_STATUS_DATA_INVALID, "metadata");
    expect_failure(array_json(sharded(inner, "[5]")), PRAENORA_STATUS_DATA_INVALID, "metadata");
    expect_failure(array_json(sharded(inner, "[5, 0]")), PRAENORA_STATUS_DATA_INVALID, "metadata");
    expect_failure(array_json(sharded("[]")), PRAENORA_STATUS_DATA_INVALID, "metadata");
    // Only alone, and not one in another.
    expect_failure(array_json(sharded(inner, "[5, 2]", R"(, {"name": "crc32c"})")),
                   PRAENORA_STATUS_UNSUPPORTED, "codec");
    expect_failure(array_json(sharded(sharded(inner).at("codecs").dump())),
                   PRAENORA_STATUS_UNSUPPORTED, "codec");
    // Not offered.
    expect_failure(array_json(sharded(inner)), PRAENORA_STATUS_UNSUPPORTED, "codec", kPlain);
}

TEST(ArrayStoreMetadata, TheIndexOfShardsIsChecked) {
    const auto with_index = [](const std::string& index_codecs, const std::string& more = "") {
        return array_json(codecs(
            R"([{"name": "sharding_indexed", "configuration": {"chunk_shape": [5, 2],
                 "codecs": [{"name": "bytes", "configuration": {"endian": "little"}}],
                 "index_codecs": )" +
            index_codecs + more + "}}]"));
    };
    const std::string plain = R"([{"name": "bytes", "configuration": {"endian": "big"}}])";
    // Where the index lies reaches the engine, by default at the end.
    const auto location = [&](const std::string& more) {
        const json document = with_index(plain, more);
        return store::read_array_metadata(document, kAll)
            .engine.at("/codecs/0/configuration/index_location"_json_pointer);
    };
    EXPECT_EQ(location(""), "end");
    EXPECT_EQ(location(R"(, "index_location": "start")"), "start");
    expect_failure(with_index(plain, R"(, "index_location": "middle")"),
                   PRAENORA_STATUS_DATA_INVALID, "metadata");
    // Nothing may compress it, and its codecs are checked for what it is: 64-bit integers with an
    // axis more than the array has.
    expect_failure(with_index(R"([{"name": "bytes", "configuration": {"endian": "little"}},
                                  {"name": "zstd", "configuration": {"level": 1}}])"),
                   PRAENORA_STATUS_UNSUPPORTED, "codec");
    expect_failure(with_index(R"([{"name": "transpose", "configuration": {"order": [2, 1, 0]}},
                                  {"name": "bytes", "configuration": {"endian": "little"}}])"),
                   PRAENORA_STATUS_UNSUPPORTED, "codec");
    expect_failure(with_index(R"(["bytes"])"), PRAENORA_STATUS_DATA_INVALID, "metadata");
    expect_failure(with_index("[]"), PRAENORA_STATUS_DATA_INVALID, "metadata");
}

TEST(ArrayStoreMetadata, TheNumberOfCodecsIsLimited) {
    // An engine may recurse once for each.
    const auto list = [](std::size_t count) {
        json codecs = json::parse(R"([{"name": "bytes", "configuration": {"endian": "little"}}])");
        while (codecs.size() < count) {
            codecs.push_back("crc32c");
        }
        return codecs;
    };
    const auto in_shards = [&](std::size_t inner, std::size_t index) {
        json document = array_json(sharded("[]"));
        json& configuration = document.at("codecs").at(0).at("configuration");
        configuration["codecs"] = list(inner);
        configuration["index_codecs"] = list(index);
        return document;
    };
    EXPECT_NO_THROW(store::read_array_metadata(array_json({{"codecs", list(16)}}), kAll));
    EXPECT_NO_THROW(store::read_array_metadata(in_shards(16, 16), kAll));
    expect_failure(array_json({{"codecs", list(17)}}), PRAENORA_STATUS_UNSUPPORTED, "codec");
    expect_failure(in_shards(17, 1), PRAENORA_STATUS_UNSUPPORTED, "codec");
    expect_failure(in_shards(1, 17), PRAENORA_STATUS_UNSUPPORTED, "codec");
}

TEST(ArrayStoreMetadata, WhatAnExtensionSaysBesidesIsNotIgnored) {
    // A member that the service does not know may change what the data mean.
    const auto unsupported = [](const json& patch, const char* reason) {
        expect_failure(array_json(patch), PRAENORA_STATUS_UNSUPPORTED, reason);
    };
    unsupported({{"data_type", {{"name", "float64"}, {"configuration", {{"x", 1}}}}}}, "dtype");
    unsupported({{"data_type", {{"name", "float64"}, {"x", 1}}}}, "dtype");
    unsupported({{"chunk_grid", {{"configuration", {{"x", 1}}}}}}, "metadata");
    unsupported({{"chunk_grid", {{"x", 1}}}}, "metadata");
    unsupported({{"chunk_key_encoding", {{"configuration", {{"x", 1}}}}}}, "metadata");
    unsupported({{"chunk_key_encoding", {{"x", 1}}}}, "metadata");
    unsupported(codecs(R"([{"name": "bytes", "configuration": {"endian": "little"}, "x": 1}])"),
                "codec");
    // Whether it must be understood says nothing where it is understood.
    for (const bool must : {true, false}) {
        const json document = array_json(
            {{"data_type", {{"name", "float64"}, {"must_understand", must}}},
             {"chunk_grid", {{"must_understand", must}}},
             {"chunk_key_encoding", {{"must_understand", must}}},
             {"codecs",
              {{{"name", "bytes"}, {"configuration", {{"endian", "little"}}},
                {"must_understand", must}}}}});
        const json engine = store::read_array_metadata(document, kAll).engine;
        EXPECT_EQ(engine.dump().find("must_understand"), std::string::npos) << engine.dump();
        EXPECT_EQ(engine.at("data_type"), "float64");
    }
}

TEST(ArrayStoreMetadata, NullStandsForAMemberThatIsLeftOut) {
    // Some versions of zarr-python know no other way to say so.
    json document = array_json();
    document["dimension_names"] = nullptr;
    document["consolidated_metadata"] = nullptr;
    EXPECT_FALSE(store::read_array_metadata(document, kAll).dimensions.has_value());
    // No name at all is the same.
    document["dimension_names"] = {nullptr, nullptr};
    EXPECT_FALSE(store::read_array_metadata(document, kAll).dimensions.has_value());
    // Any other member is a feature, whatever its value.
    document["extension"] = nullptr;
    expect_failure(document, PRAENORA_STATUS_UNSUPPORTED, "metadata");
}

TEST(ArrayStoreMetadata, TheLargestShapesAreRead) {
    const auto with_axes = [](std::size_t rank) {
        json document = array_json();
        document["shape"] = Extents(rank, 1);
        document["chunk_grid"]["configuration"]["chunk_shape"] = Extents(rank, 1);
        document.erase("dimension_names");
        return document;
    };
    EXPECT_EQ(store::read_array_metadata(with_axes(32), kAll).shape.size(), 32u);
    json long_axis = with_axes(1);
    long_axis["shape"] = Extents{store::kMaxStoredSize};
    EXPECT_EQ(store::read_array_metadata(long_axis, kAll).shape,
              Extents{store::kMaxStoredSize});
    // The index of a shard has one axis more than the array, and no array more than 32.
    const auto with_shards = [&](std::size_t rank) {
        json document = with_axes(rank);
        const std::string inner = R"([{"name": "bytes", "configuration": {"endian": "little"}}])";
        document["codecs"] = sharded(inner, json(Extents(rank, 1)).dump()).at("codecs");
        return document;
    };
    EXPECT_EQ(store::read_array_metadata(with_shards(31), kAll).shards->size(), 31u);
    expect_failure(with_shards(32), PRAENORA_STATUS_UNSUPPORTED, "codec");
}

TEST(ArrayStoreMetadata, UnsupportedFeaturesAreNamed) {
    const auto unsupported = [](const json& patch, const char* reason) {
        expect_failure(array_json(patch), PRAENORA_STATUS_UNSUPPORTED, reason);
    };
    unsupported({{"data_type", "string"}}, "dtype");
    unsupported({{"data_type", {{"name", "numpy.datetime64"},
                                {"configuration", {{"unit", "s"}, {"scale_factor", 1}}}}}},
                "dtype");
    unsupported({{"chunk_grid", {{"name", "rectilinear"}}}}, "metadata");
    unsupported({{"chunk_key_encoding", {{"name", "other"}}}}, "metadata");
    unsupported({{"storage_transformers", {{{"name", "x"}}}}}, "metadata");
    unsupported({{"extension", {{"must_understand", true}}}}, "metadata");
    unsupported({{"extension", 1}}, "metadata");
    // Only the value false says that it may be ignored.
    unsupported({{"extension", {{"must_understand", 0}}}}, "metadata");
    unsupported({{"extension", {{"must_understand", 1}}}}, "metadata");
    unsupported({{"zarr_format", 4}}, "metadata");
    unsupported({{"shape", {1152921504606846977u, 4}}}, "metadata");
    unsupported(codecs(R"([{"name": "vlen-utf8"}])"), "codec");
    unsupported(codecs(R"([{"name": "bytes", "configuration": {"endian": "little"}},
        {"name": "blosc", "configuration": {"cname": "snappy", "clevel": 5, "shuffle": "noshuffle",
         "blocksize": 0}}])"),
                "codec");
    unsupported(codecs(R"([{"name": "bytes", "configuration": {"endian": "little"}},
                          {"name": "gzip", "configuration": {"level": 5, "window": 1}}])"),
                "codec");
    // A few bytes could fill the memory where one codec needs all that the next one makes of them.
    const std::string blosc = R"({"name": "blosc", "configuration": {"cname": "lz4", "clevel": 5,
        "shuffle": "noshuffle", "blocksize": 0}})";
    const std::string gzip = R"({"name": "gzip", "configuration": {"level": 5}})";
    const std::string zstd = R"({"name": "zstd", "configuration": {"level": 3}})";
    const std::string crc32c = R"("crc32c")";
    const auto chain = [](const std::vector<std::string>& after) {
        std::string list = R"([{"name": "bytes", "configuration": {"endian": "little"}})";
        for (const std::string& codec : after) {
            list += ", " + codec;
        }
        return list + "]";
    };
    for (const std::vector<std::string>& after : std::vector<std::vector<std::string>>{
             {blosc, zstd},
             {blosc, gzip},
             {blosc, blosc},
             {blosc, crc32c, zstd},
             {zstd, blosc, gzip},
             {gzip, crc32c, zstd},
             {zstd, crc32c, crc32c, blosc}}) {
        SCOPED_TRACE(chain(after));
        unsupported(codecs(chain(after)), "codec");
        unsupported(sharded(chain(after)), "codec");
    }
    for (const std::vector<std::string>& after : std::vector<std::vector<std::string>>{
             {blosc, crc32c}, {zstd, blosc}, {gzip, zstd, crc32c}, {crc32c, crc32c, zstd, gzip}}) {
        SCOPED_TRACE(chain(after));
        EXPECT_NO_THROW(store::read_array_metadata(array_json(codecs(chain(after))), kAll));
        EXPECT_NO_THROW(store::read_array_metadata(array_json(sharded(chain(after))), kAll));
    }
    // More axes than a view has.
    const json ones(std::vector<int>(33, 1));
    unsupported({{"shape", ones},
                 {"chunk_grid", {{"configuration", {{"chunk_shape", ones}}}}},
                 {"dimension_names", nullptr}},
                "metadata");
    // What the provider does not offer.
    expect_failure(array_json(), PRAENORA_STATUS_UNSUPPORTED, "codec", kPlain);
}

TEST(ArrayStoreMetadata, MalformedMetadataIsInvalid) {
    const auto malformed = [](const json& patch) {
        expect_failure(array_json(patch), PRAENORA_STATUS_DATA_INVALID, "metadata");
    };
    for (const char* member : {"zarr_format", "shape", "data_type", "chunk_grid",
                               "chunk_key_encoding", "fill_value", "codecs"}) {
        malformed({{member, nullptr}});
    }
    malformed({{"zarr_format", "3"}});
    malformed({{"shape", {10, -4}}});
    malformed({{"shape", 10}});
    malformed({{"data_type", 1}});
    malformed({{"chunk_grid", {{"configuration", {{"chunk_shape", {5}}}}}}});
    malformed({{"chunk_grid", {{"configuration", {{"chunk_shape", {5, 0}}}}}}});
    malformed({{"chunk_grid", {{"configuration", nullptr}}}});
    malformed({{"chunk_key_encoding", {{"configuration", {{"separator", "-"}}}}}});
    malformed({{"fill_value", "zero"}});
    malformed({{"attributes", 1}});
    malformed({{"chunk_grid", {{"must_understand", 1}}}});
    malformed({{"dimension_names", {"time"}}});
    malformed({{"dimension_names", {"time", 1}}});
    for (const char* list :
         {"[]", "{}", R"([1])", R"([{"configuration": {}}])",
          // No codec that makes bytes, two of them, or in the wrong order.
          R"([{"name": "zstd", "configuration": {"level": 1}}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "bytes", "configuration": {"endian": "little"}}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "transpose", "configuration": {"order": [1, 0]}}])",
          // Wrong configurations.
          R"([{"name": "bytes"}])", R"([{"name": "bytes", "configuration": {"endian": "middle"}}])",
          R"([{"name": "transpose", "configuration": {"order": [0, 0]}},
              {"name": "bytes", "configuration": {"endian": "little"}}])",
          R"([{"name": "transpose", "configuration": {"order": [0]}},
              {"name": "bytes", "configuration": {"endian": "little"}}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "gzip", "configuration": {"level": 10}}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}}, {"name": "gzip"}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "blosc", "configuration": {"cname": "lz4", "clevel": 5,
               "shuffle": "shuffle", "blocksize": 0}}])",
          // One more than the largest block of blosc.
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "blosc", "configuration": {"cname": "lz4", "clevel": 5,
               "shuffle": "noshuffle", "blocksize": 715827543}}])"}) {
        malformed(codecs(list));
    }
}

TEST(ArrayStoreMetadata, EveryCodecIsAccepted) {
    for (const char* list :
         {R"([{"name": "transpose", "configuration": {"order": [1, 0]}},
              {"name": "bytes", "configuration": {"endian": "big"}}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "gzip", "configuration": {"level": 0}}, {"name": "crc32c"}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "zstd", "configuration": {"level": -5}}])",
          R"([{"name": "bytes", "configuration": {"endian": "little"}},
              {"name": "blosc", "configuration": {"cname": "zstd", "clevel": 5,
               "shuffle": "bitshuffle", "typesize": 8, "blocksize": 715827542}}])"}) {
        SCOPED_TRACE(list);
        EXPECT_NO_THROW(store::read_array_metadata(array_json(codecs(list)), kAll));
    }
    // An element of one byte has no order of bytes.
    json bytes = array_json(codecs(R"(["bytes"])"));
    bytes["data_type"] = "int8";
    bytes["fill_value"] = 0;
    EXPECT_NO_THROW(store::read_array_metadata(bytes, kAll));
}

TEST(ArrayStoreMetadata, SizesAreLimited) {
    const auto exhausted = [](const json& patch, const std::string& limit) {
        const json document = array_json(patch);
        SCOPED_TRACE(document.dump());
        const Failure failure = failure_of([&] { store::read_array_metadata(document, kAll); });
        EXPECT_EQ(failure.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED) << failure.message;
        EXPECT_EQ(failure.details.value("limit", ""), limit);
    };
    const auto grid = [](std::uint64_t a, std::uint64_t b) {
        return json{{"chunk_grid", {{"configuration", {{"chunk_shape", {a, b}}}}}}};
    };
    // 512 MiB of float64 are 2^26 elements.
    EXPECT_NO_THROW(store::read_array_metadata(array_json(grid(1u << 26, 1)), kAll));
    exhausted(grid((1u << 26) + 1, 1), "chunk");
    exhausted(grid(std::uint64_t{1} << 63, std::uint64_t{1} << 63), "chunk");
    // A shard may be larger, as only its chunks are decoded, but not hold more than 2^20 of them.
    const std::string inner = R"([{"name": "bytes", "configuration": {"endian": "little"}}])";
    json large = sharded(inner, "[1024, 1]");
    large.update(grid(1u << 28, 1));
    EXPECT_NO_THROW(store::read_array_metadata(array_json(large), kAll));
    json many = sharded(inner, "[1, 1]");
    many.update(grid((1u << 20) + 1, 1));
    exhausted(many, "chunks");
}

TEST(ArrayStoreMetadata, WhatIsWrittenIsReadBack) {
    const auto request = [](const std::string& text) {
        return store::read_array_request(praenora_bytes{text.data(), text.size()}, kAll);
    };
    const json plain =
        store::array_document(request(R"({"name":"x","dtype":"int8","shape":[3],
                                          "compression":{"name":"none"}})"));
    EXPECT_EQ(plain, json::parse(R"({
        "zarr_format": 3, "node_type": "array", "shape": [3], "data_type": "int8",
        "chunk_grid": {"name": "regular", "configuration": {"chunk_shape": [3]}},
        "chunk_key_encoding": {"name": "default", "configuration": {"separator": "/"}},
        "fill_value": 0, "codecs": [{"name": "bytes"}], "attributes": {}})"));
    const store::ArrayRequest full = request(
        R"({"name":"x","dtype":"complex64","shape":[30,40],"dimensions":["t",null],
            "attributes":{"units":"mM"},"chunks":[5,10],"shards":[10,20],
            "compression":{"name":"gzip","level":9}})");
    const store::ArrayMetadata array =
        store::read_array_metadata(store::array_document(full), kAll);
    EXPECT_EQ(array.dtype, full.dtype);
    EXPECT_EQ(array.shape, full.shape);
    EXPECT_EQ(array.dimensions, full.dimensions);
    EXPECT_EQ(array.chunks, full.chunks);
    EXPECT_EQ(array.shards, full.shards);
    EXPECT_EQ(array.attributes, full.attributes);
    EXPECT_EQ(array.fill.size(), 8u);
}

TEST(ArrayStoreMetadata, Groups) {
    const json attributes = {{"title", "x"}};
    EXPECT_EQ(store::read_group_metadata(store::group_document(attributes)), attributes);
    EXPECT_EQ(store::read_group_metadata(json::parse(R"({"zarr_format":3,"node_type":"group",
        "consolidated_metadata":{"kind":"inline","must_understand":false,"metadata":{}}})")),
              json::object());
    EXPECT_EQ(store::read_group_metadata(json::parse(
                  R"({"zarr_format":3,"node_type":"group","consolidated_metadata":null})")),
              json::object());
    const auto fails = [](const char* text, praenora_status code, const std::string& reason) {
        SCOPED_TRACE(text);
        const Failure failure = failure_of([&] { store::read_group_metadata(json::parse(text)); });
        EXPECT_EQ(failure.code, code) << failure.message;
        EXPECT_EQ(failure.details.value("reason", ""), reason);
    };
    fails(R"({"zarr_format":3,"node_type":"array"})", PRAENORA_STATUS_DATA_INVALID, "metadata");
    fails(R"({"zarr_format":3})", PRAENORA_STATUS_DATA_INVALID, "metadata");
    fails(R"({"node_type":"group"})", PRAENORA_STATUS_DATA_INVALID, "metadata");
    fails(R"({"zarr_format":3,"node_type":"group","attributes":[]})",
          PRAENORA_STATUS_DATA_INVALID, "metadata");
    fails(R"({"zarr_format":2,"node_type":"group"})", PRAENORA_STATUS_UNSUPPORTED, "zarr-format");
    fails(R"({"zarr_format":3,"node_type":"group","x":{}})", PRAENORA_STATUS_UNSUPPORTED,
          "metadata");
}
