// The checks of the documents of praenora.array-store@0 that every provider shares
// (src/providers/common/array_store/documents.hpp and names.hpp;
// docs/specs/array-store-service.md): what each call's document may hold, its defaults, and the
// status, the pointer and the limit of each refusal.
#include "array_store/documents.hpp"
#include "array_store/failure.hpp"
#include "array_store/names.hpp"

#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace store = praenora::detail::array_store;
using store::Failure;
using store::json;

praenora_bytes bytes(std::string_view text) { return praenora_bytes{text.data(), text.size()}; }

// The failure of `call`; a test failure and an empty one when it succeeds.
Failure failure_of(const std::function<void()>& call) {
    try {
        call();
    } catch (const Failure& failure) {
        return failure;
    }
    ADD_FAILURE() << "the call succeeded";
    return Failure{PRAENORA_STATUS_OK, "", json::object()};
}

void expect_invalid(const std::function<void()>& call, const std::string& pointer) {
    const Failure failure = failure_of(call);
    EXPECT_EQ(failure.code, PRAENORA_STATUS_INVALID_ARGUMENT) << failure.message;
    EXPECT_EQ(failure.details.value("pointer", "none"), pointer) << failure.message;
    EXPECT_EQ(failure.details.value("service", ""), PRAENORA_ARRAY_STORE_SERVICE);
}

const store::Capabilities kAll{{"blosc", "bytes", "crc32c", "gzip", "sharding_indexed",
                                "transpose", "zstd"},
                               {"gzip", "none", "zstd"},
                               true};
const store::Capabilities kPlain{{"bytes"}, {"none"}, false};

store::ArrayRequest array_request(const std::string& text,
                                  const store::Capabilities& capabilities = kAll) {
    return store::read_array_request(bytes(text), capabilities);
}

} // namespace

TEST(ArrayStoreDocuments, EmptyBytesAreAnEmptyObject) {
    EXPECT_EQ(store::read_document(praenora_bytes{nullptr, 0}, "options"), json::object());
}

TEST(ArrayStoreDocuments, OnlyAStrictObjectIsADocument) {
    for (const char* text : {"[]", "1", "null", "{", "{\"a\":1}x", "{\"a\":NaN}", "{\"a\":1e999}",
                             "{\"a\":\"\\ud800\"}", "{\"a\":\"\xff\"}", " "}) {
        SCOPED_TRACE(text);
        expect_invalid([&] { store::read_document(bytes(text), "options"); }, "");
    }
}

TEST(ArrayStoreDocuments, AMemberGivenTwiceIsRefused) {
    for (const char* text : {R"({"a":1,"a":1})", R"({"b":[{"a":1,"c":{},"a":2}]})"}) {
        SCOPED_TRACE(text);
        expect_invalid([&] { store::read_document(bytes(text), "options"); }, "");
    }
    // One name in different objects, and a value equal to a name, are no repetition.
    EXPECT_NO_THROW(store::read_document(
        bytes(R"({"a":{"a":1},"b":[{"a":"a"},{"a":"a"}],"c":"a"})"), "options"));
}

TEST(ArrayStoreDocuments, NothingMayFollowOrPrecedeTheObject) {
    using namespace std::string_view_literals;
    for (const std::string_view text :
         {"{}\0"sv, "{}\0{\"a\":1}"sv, "\0{}"sv, "\xEF\xBB\xBF{}"sv}) {
        SCOPED_TRACE(text);
        expect_invalid([&] { store::read_document(bytes(text), "options"); }, "");
    }
}

TEST(ArrayStoreDocuments, ADocumentOfTheLargestSizeIsParsed) {
    // Of all documents, the one with the most objects: a parser whose time grows with the square of
    // their number would need hours for it.
    std::string text = "{\"a\":[{}";
    while (text.size() + 5 <= PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE) {
        text += ",{}";
    }
    text += "]}";
    const json document = store::read_document(bytes(text), "options");
    EXPECT_EQ(document.at("a").size(), (text.size() - 7) / 3);
}

TEST(ArrayStoreDocuments, ValuesOfEveryKindAreKept) {
    const std::string text = R"({"a":[null,true,false,-1,1,18446744073709551615,0.5,"\u00e4",[],{}],
                                 "b":{"c":{"d":[1]}}})";
    EXPECT_EQ(store::read_document(bytes(text), "options"), json::parse(text));
    // As in the runtime's own documents, -0 is the integer 0, and an integer beyond 64 bits the
    // nearest floating-point number.
    const json document =
        store::read_document(bytes(R"({"a":-0,"b":18446744073709551616})"), "options");
    EXPECT_TRUE(document.at("a").is_number_unsigned());
    EXPECT_EQ(document.at("b"), 18446744073709551616.0);
    EXPECT_EQ(store::read_write_request(bytes(R"({"array":"x","origin":[-0]})")).origin,
              store::Extents{0});
}

TEST(ArrayStoreDocuments, NullDataWithASizeIsRefused) {
    const Failure failure =
        failure_of([] { store::read_document(praenora_bytes{nullptr, 1}, "options"); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_INVALID_ARGUMENT);
}

TEST(ArrayStoreDocuments, NestingIsLimited) {
    const auto nested = [](std::size_t depth) {
        // The document itself is the first level.
        return "{\"a\":" + std::string(depth - 1, '[') + std::string(depth - 1, ']') + "}";
    };
    EXPECT_NO_THROW(store::read_document(bytes(nested(128)), "options"));
    expect_invalid([&] { store::read_document(bytes(nested(129)), "options"); }, "");
    // Brackets inside strings do not nest.
    const std::string text = "{\"a\":\"" + std::string(1000, '[') + "\\\"[[\"}";
    EXPECT_NO_THROW(store::read_document(bytes(text), "options"));
    // A hostile depth is refused without recursion.
    expect_invalid([&] { store::read_document(bytes(nested(1000000)), "options"); }, "");
}

TEST(ArrayStoreDocuments, DocumentSizeIsLimitedBeforeItIsParsed) {
    const std::string text(PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE + 1, 'x');
    const Failure failure = failure_of([&] { store::read_document(bytes(text), "options"); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(failure.details.at("limit"), "document");
    EXPECT_EQ(failure.details.at("size"), text.size());
    EXPECT_EQ(failure.details.at("maximum"), PRAENORA_ARRAY_STORE_MAX_DOCUMENT_SIZE);
}

TEST(ArrayStoreDocuments, DirectoriesComeFromTheCreateDocument) {
#ifdef _WIN32
    const std::string root = "C:/out/work";
#else
    const std::string root = "/out/work";
#endif
    const json create = {{"step", "analysis"},
                         {"parameters", {{"unknown", 1}}},
                         {"directories",
                          {{"base", root + "/../conf"},
                           {"work", root + "/analysis"},
                           {"work_root", root}}}};
    const std::string text = create.dump();
    const store::Directories directories = store::read_directories(bytes(text));
    EXPECT_EQ(directories.prefix, "analysis");
    EXPECT_EQ(directories.work_root.generic_u8string(), root);
    EXPECT_EQ(directories.work.generic_u8string(), root + "/analysis");

    const auto refused = [&](const char* pointer, const std::function<void(json&)>& change) {
        SCOPED_TRACE(pointer);
        json changed = create;
        change(changed);
        const std::string changed_text = changed.dump();
        expect_invalid([&] { store::read_directories(bytes(changed_text)); }, pointer);
    };
    refused("/directories", [](json& d) { d.erase("directories"); });
    refused("/directories", [](json& d) { d["directories"] = 1; });
    refused("/directories/base", [](json& d) { d["directories"].erase("base"); });
    refused("/directories/base", [](json& d) { d["directories"]["base"] = "relative"; });
    refused("/directories/work", [](json& d) { d["directories"]["work"] = ""; });
    refused("/directories/work_root", [](json& d) { d["directories"]["work_root"] = 3; });
    // work must lie below work_root, by a path that an href may start with.
    refused("/directories/work", [&](json& d) { d["directories"]["work"] = root; });
    refused("/directories/work", [&](json& d) { d["directories"]["work"] = root + "/../x"; });
    refused("/directories/work", [&](json& d) { d["directories"]["work"] = root + "/.hidden"; });
}

TEST(ArrayStoreDocuments, OptionsHaveDefaultsAndRanges) {
    const store::SessionOptions defaults = store::read_options(bytes(""));
    EXPECT_EQ(defaults.concurrency, PRAENORA_ARRAY_STORE_DEFAULT_CONCURRENCY);
    EXPECT_EQ(defaults.max_buffer_bytes, PRAENORA_ARRAY_STORE_DEFAULT_MAX_BUFFER_SIZE);
    const store::SessionOptions given =
        store::read_options(bytes(R"({"concurrency":256,"max_buffer_bytes":9223372036854775807})"));
    EXPECT_EQ(given.concurrency, 256u);
    EXPECT_EQ(given.max_buffer_bytes, std::uint64_t{9223372036854775807});
    for (const char* text : {R"({"concurrency":0})", R"({"concurrency":257})",
                             R"({"concurrency":1.0})", R"({"concurrency":null})",
                             R"({"concurrency":"8"})", R"({"concurrency":-1})"}) {
        SCOPED_TRACE(text);
        expect_invalid([&] { store::read_options(bytes(text)); }, "/options/concurrency");
    }
    for (const char* text : {R"({"max_buffer_bytes":0})",
                             R"({"max_buffer_bytes":9223372036854775808})"}) {
        SCOPED_TRACE(text);
        expect_invalid([&] { store::read_options(bytes(text)); }, "/options/max_buffer_bytes");
    }
    expect_invalid([] { store::read_options(bytes(R"({"threads":1})")); }, "/options/threads");
    expect_invalid([] { store::read_options(bytes("[]")); }, "/options");
}

TEST(ArrayStoreDocuments, StoreReferences) {
    const std::string digest(64, 'a');
    const store::Reference plain = store::read_reference(bytes(R"({"href":"a/b.zarr"})"));
    EXPECT_EQ(plain.location, "a/b.zarr");
    EXPECT_FALSE(plain.sha256.has_value());
    const store::Reference checked = store::read_reference(
        bytes(R"({"directory_sha256":")" + digest + R"(","href":"a/b.zarr"})"));
    EXPECT_EQ(checked.sha256, digest);

    expect_invalid([] { store::read_reference(bytes("{}")); }, "/href");
    expect_invalid([] { store::read_reference(bytes(R"({"href":1})")); }, "/href");
    // A path outside the work root cannot be asked for by a message.
    expect_invalid([] { store::read_reference(bytes(R"({"path":"/x"})")); }, "/path");
    expect_invalid([] { store::read_reference(bytes(R"({"href":"a/b","path":"/x"})")); }, "/path");
    for (const std::string& href :
         {std::string(), std::string("/a"), std::string("a//b"), std::string("a/../b"),
          std::string("a/./b"), std::string("a/"), std::string("a\\\\b"), std::string("c:/a"),
          std::string("data:,x"), std::string("a/.b.staging-0"), std::string(".a/b"),
          std::string("a/b\\u0000"), std::string("a\\nb"), "a/" + std::string(256, 'x')}) {
        SCOPED_TRACE(href);
        const std::string text = "{\"href\":\"" + href + "\"}";
        expect_invalid([&] { store::read_reference(bytes(text)); }, "/href");
    }
    for (const std::string& sha256 :
         {std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string(64, 'g')}) {
        SCOPED_TRACE(sha256);
        const std::string text =
            R"({"href":"a/b","directory_sha256":")" + sha256 + "\"}";
        expect_invalid([&] { store::read_reference(bytes(text)); }, "/directory_sha256");
    }
    expect_invalid(
        [] { store::read_reference(bytes(R"({"href":"a/b","directory_sha256":null})")); },
        "/directory_sha256");
}

TEST(ArrayStoreDocuments, PathsOfParameters) {
    EXPECT_EQ(store::read_path(bytes(R"({"path":"../data/.x/a.zarr"})")).location,
              "../data/.x/a.zarr");
    expect_invalid([] { store::read_path(bytes("{}")); }, "/path");
    expect_invalid([] { store::read_path(bytes(R"({"path":""})")); }, "/path");
    expect_invalid([] { store::read_path(bytes(R"({"path":"a\u0000"})")); }, "/path");
    expect_invalid([] { store::read_path(bytes(R"({"href":"a/b"})")); }, "/href");
}

TEST(ArrayStoreDocuments, ReadAndWriteRequests) {
    const store::ReadRequest whole = store::read_read_request(bytes(R"({"array":"x"})"));
    EXPECT_EQ(whole.array, "x");
    EXPECT_FALSE(whole.origin.has_value());
    EXPECT_FALSE(whole.shape.has_value());
    const store::ReadRequest part =
        store::read_read_request(bytes(R"({"array":"x","origin":[1,0],"shape":[2,0]})"));
    EXPECT_EQ(part.origin, (store::Extents{1, 0}));
    EXPECT_EQ(part.shape, (store::Extents{2, 0}));
    EXPECT_EQ(store::read_write_request(bytes(R"({"array":"x","origin":[]})")).origin,
              store::Extents{});

    expect_invalid([] { store::read_read_request(bytes("{}")); }, "/array");
    expect_invalid([] { store::read_read_request(bytes(R"({"array":"x","origin":[-1]})")); },
                   "/origin/0");
    expect_invalid([] { store::read_read_request(bytes(R"({"array":"x","shape":[0,1.0]})")); },
                   "/shape/1");
    expect_invalid(
        [] { store::read_read_request(bytes(R"({"array":"x","shape":[9223372036854775808]})")); },
        "/shape/0");
    expect_invalid([] { store::read_read_request(bytes(R"({"array":"x","shape":3})")); }, "/shape");
    expect_invalid([] { store::read_write_request(bytes(R"({"array":"x","shape":[1]})")); },
                   "/shape");
}

TEST(ArrayStoreDocuments, StoreRequests) {
    const store::StoreRequest plain = store::read_store_request(bytes(R"({"name":"a.zarr"})"));
    EXPECT_EQ(plain.name, "a.zarr");
    EXPECT_EQ(plain.attributes, json::object());
    EXPECT_TRUE(plain.digest);
    EXPECT_FALSE(store::read_store_request(bytes(R"({"name":"a","digest":false})")).digest);
    expect_invalid([] { store::read_store_request(bytes("{}")); }, "/name");
    expect_invalid([] { store::read_store_request(bytes(R"({"name":"a/b"})")); }, "/name");
    expect_invalid([] { store::read_store_request(bytes(R"({"name":"a","attributes":[]})")); },
                   "/attributes");
    expect_invalid([] { store::read_store_request(bytes(R"({"name":"a","digest":0})")); },
                   "/digest");
}

TEST(ArrayStoreNames, PortableNamesOnly) {
    for (const std::string& name :
         {std::string("a"), std::string("A-1_b.zarr"), std::string("0"), std::string("a..b"),
          std::string("console"), std::string("com10"), std::string("com"), std::string("lpt0"),
          std::string("a__lock"), std::string("a.__lock.b"), std::string("a.lock"),
          std::string(128, 'x')}) {
        EXPECT_EQ(store::name_error(name, store::NameOf::store), "") << name;
        EXPECT_EQ(store::name_error(name, store::NameOf::array), "") << name;
    }
    for (const std::string& name :
         {std::string(), std::string("."), std::string(".."), std::string(".a"), std::string("a."),
          std::string("a/b"), std::string("a\\b"), std::string("a b"), std::string("a:b"),
          std::string("\xc3\xa4"), std::string("a\0b", 3), std::string("con"), std::string("CON"),
          std::string("nul.zarr"), std::string("Com1.a.b"), std::string("LPT9"),
          std::string("aux"), std::string("prn.x"), std::string("a.__lock"),
          std::string("a.zarr.__LOCK"), std::string(129, 'x')}) {
        EXPECT_NE(store::name_error(name, store::NameOf::store), "") << name;
        EXPECT_NE(store::name_error(name, store::NameOf::array), "") << name;
    }
    for (const char* name : {"zarr.json", "Zarr.JSON", "__x"}) {
        EXPECT_EQ(store::name_error(name, store::NameOf::store), "") << name;
        EXPECT_NE(store::name_error(name, store::NameOf::array), "") << name;
    }
}

TEST(ArrayStoreDocuments, ArrayRequestsHaveDefaults) {
    const store::ArrayRequest request =
        array_request(R"({"name":"x","dtype":"float64","shape":[3,4]})");
    EXPECT_EQ(request.name, "x");
    EXPECT_EQ(request.dtype, PRAENORA_DTYPE_FLOAT64);
    EXPECT_EQ(request.shape, (store::Extents{3, 4}));
    EXPECT_FALSE(request.dimensions.has_value());
    EXPECT_EQ(request.attributes, json::object());
    EXPECT_EQ(request.chunks, (store::Extents{3, 4}));
    EXPECT_FALSE(request.shards.has_value());
    EXPECT_EQ(request.compression.name, "zstd");
    EXPECT_EQ(request.compression.level, 1);
    EXPECT_EQ(request.fill_value, "NaN");
    // Where the provider has no zstd, the default is not to compress.
    EXPECT_EQ(array_request(R"({"name":"x","dtype":"int8","shape":[]})", kPlain).compression.name,
              "none");
}

TEST(ArrayStoreDocuments, ArrayRequestsTakeEveryMember) {
    const store::ArrayRequest request = array_request(
        R"({"name":"x","dtype":"int16","shape":[30,40],"dimensions":["t",null],
            "attributes":{"units":"mM"},"chunks":[5,10],"shards":[10,20],
            "compression":{"name":"gzip","level":9},"fill_value":-32768})");
    EXPECT_EQ(request.dtype, PRAENORA_DTYPE_INT16);
    ASSERT_TRUE(request.dimensions.has_value());
    EXPECT_EQ(request.dimensions->at(0), "t");
    EXPECT_FALSE(request.dimensions->at(1).has_value());
    EXPECT_EQ(request.attributes, (json{{"units", "mM"}}));
    EXPECT_EQ(request.chunks, (store::Extents{5, 10}));
    EXPECT_EQ(request.shards, (store::Extents{10, 20}));
    EXPECT_EQ(request.compression.name, "gzip");
    EXPECT_EQ(request.compression.level, 9);
    EXPECT_EQ(request.fill_value, -32768);
}

TEST(ArrayStoreDocuments, WrongArrayRequestsAreRefusedAtTheirMember) {
    const auto refused = [](const std::string& members, const std::string& pointer) {
        SCOPED_TRACE(members);
        // Members given again replace the valid ones: the document is built, not concatenated.
        json document = {{"name", "x"}, {"dtype", "int16"}, {"shape", {4, 6}}};
        document.update(json::parse(members));
        const std::string text = document.dump();
        expect_invalid([&] { array_request(text); }, pointer);
    };
    refused(R"({"name":"__x"})", "/name");
    refused(R"({"dtype":"float128"})", "/dtype");
    refused(R"({"dtype":12})", "/dtype");
    refused(R"({"shape":[-1,2]})", "/shape/0");
    refused(R"({"shape":4})", "/shape");
    refused(R"({"shape":[9223372036854775807,2]})", "/shape");
    refused(R"({"dtype":"int8","shape":[1152921504606846977]})", "/shape");
    refused(R"({"shape":[0,576460752303423488,2]})", "/shape");
    refused(R"({"dimensions":["t"]})", "/dimensions");
    refused(R"({"dimensions":["t",1]})", "/dimensions/1");
    refused(R"({"dimensions":null})", "/dimensions");
    refused(R"({"attributes":1})", "/attributes");
    refused(R"({"chunks":[1]})", "/chunks");
    refused(R"({"chunks":[1,0]})", "/chunks/1");
    refused(R"({"shards":[4,6]})", "/shards");
    refused(R"({"chunks":[2,2],"shards":[4,5]})", "/shards/1");
    refused(R"({"compression":"zstd"})", "/compression");
    refused(R"({"compression":{}})", "/compression/name");
    refused(R"({"compression":{"name":"lz4"}})", "/compression/name");
    refused(R"({"compression":{"name":"zstd","level":0}})", "/compression/level");
    refused(R"({"compression":{"name":"zstd","level":23}})", "/compression/level");
    refused(R"({"compression":{"name":"gzip","level":10}})", "/compression/level");
    refused(R"({"compression":{"name":"none","level":1}})", "/compression/level");
    refused(R"({"compression":{"name":"none","x":1}})", "/compression/x");
    refused(R"({"fill_value":32768})", "/fill_value");
    refused(R"({"fill_value":1.0})", "/fill_value");
    refused(R"({"fill_value":"NaN"})", "/fill_value");
    refused(R"({"fill_value":null})", "/fill_value");
    refused(R"({"unknown":1})", "/unknown");
    refused(R"({"compression":{"level":0,"nam":"zstd"}})", "/compression/nam");
    json many = json::array();
    for (int i = 0; i < 33; ++i) {
        many.push_back(1);
    }
    refused(json{{"shape", many}}.dump(), "/shape");
}

TEST(ArrayStoreDocuments, TheLargestShapesAreTaken) {
    EXPECT_EQ(array_request(R"({"name":"x","dtype":"int8","shape":[1152921504606846976]})").shape,
              store::Extents{store::kMaxStoredSize});
    EXPECT_EQ(array_request(R"({"name":"x","dtype":"float64","shape":[0,144115188075855872]})")
                  .chunks,
              (store::Extents{1, 1048576}));
    // The index of a shard has one axis more than the array, and no array more than 32.
    const auto with_axes = [](std::size_t rank) {
        return json{{"name", "x"},
                    {"dtype", "int8"},
                    {"shape", store::Extents(rank, 1)},
                    {"chunks", store::Extents(rank, 1)}};
    };
    json request = with_axes(32);
    EXPECT_EQ(array_request(request.dump()).shape.size(), 32u);
    request["shards"] = request.at("chunks");
    expect_invalid([&] { array_request(request.dump()); }, "/shards");
    request = with_axes(31);
    request["shards"] = request.at("chunks");
    EXPECT_EQ(array_request(request.dump()).shards->size(), 31u);
}

TEST(ArrayStoreDocuments, FillValuesFollowTheDataType) {
    const auto fill = [](const std::string& dtype, const json& value) {
        const std::string text =
            json{{"name", "x"}, {"dtype", dtype}, {"shape", {1}}, {"fill_value", value}}.dump();
        return store::read_array_request(bytes(text), kAll).fill_value;
    };
    EXPECT_EQ(fill("bool", true), true);
    EXPECT_EQ(fill("uint64", 18446744073709551615u), 18446744073709551615u);
    EXPECT_EQ(fill("int64", INT64_MIN), INT64_MIN);
    EXPECT_EQ(fill("float32", 0.5), 0.5);
    EXPECT_EQ(fill("float32", 3), 3);
    EXPECT_EQ(fill("float16", "-Infinity"), "-Infinity");
    EXPECT_EQ(fill("complex64", json::array({1.5, "NaN"})), json::array({1.5, "NaN"}));
    const std::vector<std::pair<std::string, json>> wrong = {{"bool", 0},
                                                             {"uint8", -1},
                                                             {"uint8", 256},
                                                             {"int16", -32769},
                                                             {"int16", 32768},
                                                             {"float32", 1e39},
                                                             {"float16", 65520},
                                                             {"float64", "nan"},
                                                             {"float64", "0x00"},
                                                             {"float64", true},
                                                             {"complex128", 1.0},
                                                             {"complex128", json::array({1.0})},
                                                             {"int8", json::array({1})}};
    for (const auto& [dtype, value] : wrong) {
        SCOPED_TRACE(dtype + " " + value.dump());
        expect_invalid([&, d = dtype, v = value] { fill(d, v); }, "/fill_value");
    }
    // Defaults: a gap shows where a value can say "none", and is 0 or false elsewhere.
    EXPECT_EQ(array_request(R"({"name":"x","dtype":"bool","shape":[1]})").fill_value, false);
    EXPECT_EQ(array_request(R"({"name":"x","dtype":"uint8","shape":[1]})").fill_value, 0);
    EXPECT_EQ(array_request(R"({"name":"x","dtype":"complex64","shape":[1]})").fill_value,
              json::array({"NaN", "NaN"}));
}

TEST(ArrayStoreDocuments, WrongMembersAreReportedInTheOrderOfTheTable) {
    // Each document has the faults of the one before it and an earlier one: unknown members, the
    // members in the table's order, what is not offered, and the limits.
    const char* limits = R"("chunks":[1073741824],"shards":[1073741824])";
    const auto call = [](const std::string& members) {
        return failure_of([&] { array_request("{" + members + "}", kPlain); });
    };
    const std::string base = R"("name":"x","dtype":"int8","shape":[1],)";
    EXPECT_EQ(call(base + R"("chunks":[1073741824])").details.value("limit", ""), "chunk");
    EXPECT_EQ(call(base + limits).details.value("reason", ""), "shards");
    EXPECT_EQ(call(base + limits + R"(,"compression":{"name":"gzip"})").details.value("reason", ""),
              "compression");
    EXPECT_EQ(call(base + limits + R"(,"compression":{"name":"gzip"},"fill_value":"x")")
                  .details.value("pointer", ""),
              "/fill_value");
    EXPECT_EQ(call(base + limits + R"(,"compression":1,"fill_value":"x")")
                  .details.value("pointer", ""),
              "/compression");
    EXPECT_EQ(call(R"("name":1,"dtype":"x","shape":-1)").details.value("pointer", ""), "/name");
    EXPECT_EQ(call(R"("name":1,"z":1,"dtype":"x","b":1)").details.value("pointer", ""), "/b");
}

TEST(ArrayStoreDocuments, TwoAxesMayHaveOneName) {
    const store::ArrayRequest request = array_request(
        R"({"name":"x","dtype":"float64","shape":[2,2],"dimensions":["cell","cell"]})");
    EXPECT_EQ(request.dimensions->at(0), request.dimensions->at(1));
    // The empty string is a name; no name at all is the same as leaving the member out.
    EXPECT_TRUE(array_request(R"({"name":"x","dtype":"int8","shape":[2],"dimensions":[""]})")
                    .dimensions.has_value());
    EXPECT_FALSE(array_request(R"({"name":"x","dtype":"int8","shape":[2],"dimensions":[null]})")
                     .dimensions.has_value());
}

TEST(ArrayStoreDocuments, WhatTheProviderDoesNotOfferIsUnsupported) {
    Failure failure = failure_of([] {
        array_request(R"({"name":"x","dtype":"int8","shape":[1],"compression":{"name":"zstd"}})",
                      kPlain);
    });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_UNSUPPORTED);
    EXPECT_EQ(failure.details.at("reason"), "compression");
    failure = failure_of([] {
        array_request(R"({"name":"x","dtype":"int8","shape":[1],"chunks":[1],"shards":[1]})",
                      kPlain);
    });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_UNSUPPORTED);
    EXPECT_EQ(failure.details.at("reason"), "shards");
}

TEST(ArrayStoreDocuments, ChunksAndShardsAreLimited) {
    const auto exhausted = [](const char* text, const char* limit) {
        SCOPED_TRACE(text);
        const Failure failure = failure_of([&] { array_request(text); });
        EXPECT_EQ(failure.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED) << failure.message;
        EXPECT_EQ(failure.details.value("limit", ""), limit);
    };
    // 128 MiB of float64 is 2^24 elements.
    EXPECT_NO_THROW(
        array_request(R"({"name":"x","dtype":"float64","shape":[1],"chunks":[16777216]})"));
    exhausted(R"({"name":"x","dtype":"float64","shape":[1],"chunks":[16777217]})", "chunk");
    exhausted(R"({"name":"x","dtype":"int8","shape":[1,1,1],
                  "chunks":[4294967296,4294967296,4294967296]})",
              "chunk");
    exhausted(R"({"name":"x","dtype":"float64","shape":[1],"chunks":[1024],"shards":[16778240]})",
              "chunk");
    EXPECT_NO_THROW(array_request(
        R"({"name":"x","dtype":"int8","shape":[1],"chunks":[1],"shards":[1048576]})"));
    exhausted(R"({"name":"x","dtype":"int8","shape":[1],"chunks":[1],"shards":[1048577]})",
              "chunks");
}

TEST(ArrayStoreDocuments, DefaultChunksHalveTheFirstAxesFirst) {
    // 8 MiB of float64 is 2^20 elements.
    EXPECT_EQ(store::default_chunks({}, 8), store::Extents{});
    EXPECT_EQ(store::default_chunks({0, 5}, 8), (store::Extents{1, 5}));
    EXPECT_EQ(store::default_chunks({1048576}, 8), store::Extents{1048576});
    EXPECT_EQ(store::default_chunks({1048577}, 8), store::Extents{524289});
    EXPECT_EQ(store::default_chunks({8192, 4096}, 8), (store::Extents{256, 4096}));
    EXPECT_EQ(store::default_chunks({3, 1048576}, 8), (store::Extents{1, 1048576}));
    EXPECT_EQ(store::default_chunks({3, 4194304}, 8), (store::Extents{1, 1048576}));
    EXPECT_EQ(store::default_chunks({9223372036854775807u}, 1), store::Extents{8388608});
}
