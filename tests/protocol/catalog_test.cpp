// The protocol catalog: message types, capabilities and workflow definitions, embedded in the
// runtime (spec/catalog) or read from extra directories.
#include "catalog/catalog.hpp"
#include "core/semver.hpp"
#include "core/sha256.hpp"
#include "document/json_util.hpp"
#include "document/schema.hpp"

#include "schema_fixtures.hpp"
#include "test_support.hpp"

#include <praenora/runtime/error.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

using nlohmann::json;
using praenora::Error;
using praenora::ErrorCode;
using praenora::detail::Catalog;
using praenora::detail::parse_semver;
using praenora::detail::SchemaIssue;

namespace {

const praenora::detail::SemVer kV010 = parse_semver("0.1.0");

bool has_entry(const Catalog& catalog, const std::string& kind, const std::string& id) {
    const auto entries = catalog.entries();
    return std::any_of(entries.begin(), entries.end(), [&](const auto& entry) {
        return entry.kind == kind && entry.id == id && entry.version == "0.1.0";
    });
}

const praenora::detail::CompiledSchema& message_schema(const Catalog& catalog,
                                                       const std::string& id) {
    const auto* type = catalog.find_message_type(id, kV010);
    if (type == nullptr || !type->compiled) {
        throw std::runtime_error("no message type " + id);
    }
    return *type->compiled;
}

} // namespace

TEST(Catalog, BuiltinLoadsAndChecksClean) {
    const Catalog catalog = Catalog::load({});
    const auto report = catalog.check();
    EXPECT_TRUE(report.ok()) << report.to_text();

    const auto* example = catalog.find_workflow("example.estimate-predict", kV010);
    ASSERT_NE(example, nullptr);
    EXPECT_EQ(example->status, "stable");
    EXPECT_EQ(example->steps.size(), 2u);
    EXPECT_EQ(example->connections.size(), 5u);
    const auto* draft = catalog.find_workflow("pmp.continuous-forecast", kV010);
    ASSERT_NE(draft, nullptr);
    EXPECT_EQ(draft->status, "draft");
    EXPECT_EQ(draft->steps.count("propose") + draft->steps.count("curate") +
                  draft->steps.count("predict"),
              3u);

    EXPECT_TRUE(has_entry(catalog, "workflow-definition", "example.estimate-predict"));
    EXPECT_TRUE(has_entry(catalog, "workflow-definition", "pmp.continuous-forecast"));
    EXPECT_TRUE(has_entry(catalog, "message-type", "pmp.observation-batch"));
    EXPECT_TRUE(has_entry(catalog, "message-type", "pmp.prediction-set"));
    EXPECT_TRUE(has_entry(catalog, "message-type", "example.state-estimate"));
    for (const char* id :
         {"pmp.model-set", "pmp.candidate-set", "pmp.replenishment-request", "pmp.assessment"}) {
        const auto* type = catalog.find_message_type(id, kV010);
        ASSERT_NE(type, nullptr) << id;
        EXPECT_EQ(type->status, "draft") << id;
    }
    for (const char* id : {"pmp.propose", "pmp.curate", "pmp.predict", "pmp.assess"}) {
        const auto* capability = catalog.find_capability(id, kV010);
        ASSERT_NE(capability, nullptr) << id;
        EXPECT_EQ(capability->status, "draft") << id;
    }
    const auto* estimate = catalog.find_capability("example.estimate", kV010);
    ASSERT_NE(estimate, nullptr);
    EXPECT_TRUE(estimate->inputs.at("observations").required);
    EXPECT_FALSE(estimate->inputs.at("prior").required);
    EXPECT_EQ(estimate->outputs.at("state").type, "example.state-estimate");

    // The test catalog is not part of the embedded one.
    EXPECT_EQ(catalog.find_workflow("test.single", kV010), nullptr);
    EXPECT_EQ(catalog.find_workflow("example.estimate-predict", parse_semver("0.2.0")), nullptr);
}

TEST(Catalog, ExtraDirectoryAddsTestEntries) {
    const Catalog catalog = Catalog::load({praenora::test::utf8_path(PRAENORA_TEST_CATALOG_DIR)});
    const auto report = catalog.check();
    EXPECT_TRUE(report.ok()) << report.to_text();
    EXPECT_NE(catalog.find_message_type("test.blob", kV010), nullptr);
    const auto* echo = catalog.find_capability("test.echo", kV010);
    ASSERT_NE(echo, nullptr);
    EXPECT_FALSE(echo->inputs.at("in").required);
    EXPECT_TRUE(echo->outputs.at("out").required);
    for (const char* name : {"test.single", "test.chain", "test.loop"}) {
        EXPECT_NE(catalog.find_workflow(name, kV010), nullptr) << name;
    }
    // The embedded entries are still there.
    EXPECT_NE(catalog.find_workflow("example.estimate-predict", kV010), nullptr);
    ASSERT_NE(catalog.raw_entry("test.loop", kV010), nullptr);
    EXPECT_EQ(catalog.raw_entry("test.loop", kV010)->at("kind"), "workflow-definition");
}

TEST(Catalog, DuplicateEntryIsError) {
    try {
        (void)Catalog::load({praenora::test::fixture_path("catalog-bad/duplicate")});
        FAIL() << "expected CATALOG_ENTRY_DUPLICATE";
    } catch (const Error& error) {
        EXPECT_EQ(error.code(), ErrorCode::CATALOG_ENTRY_DUPLICATE);
        const std::string message = error.what();
        EXPECT_NE(message.find("test.dup@0.1.0"), std::string::npos) << message;
        EXPECT_NE(message.find("0.1.0.json"), std::string::npos) << message;
        EXPECT_NE(message.find("copy.json"), std::string::npos) << message;
    }
}

TEST(Catalog, EntryViolatingItsSchemaIsSchemaViolation) {
    // A test.loop workflow without connections is not a workflow definition.
    const auto dir = praenora::test::fixture_path("catalog-bad/schema-violation");
    try {
        (void)Catalog::load({dir});
        FAIL() << "expected SCHEMA_VIOLATION";
    } catch (const Error& error) {
        EXPECT_EQ(error.code(), ErrorCode::SCHEMA_VIOLATION);
        EXPECT_NE(std::string(error.what()).find("broken.json"), std::string::npos) << error.what();
        EXPECT_NE(error.location().file.find("broken.json"), std::string::npos);
    }
}

// A message type's schema that cannot be compiled because its thread cannot be started is a
// resource error of the host: the entry is not called a schema violation.
TEST(Catalog, ThreadThatCannotBeStartedIsNotASchemaViolation) {
    const auto dir = praenora::test::utf8_path(PRAENORA_TEST_CATALOG_DIR);
    // Loading it once compiles the schemas of the entry kinds, which the registry keeps.
    EXPECT_FALSE(Catalog::load({dir}).entries().empty());
    const praenora::test::SchemaThreadsCannotStart no_threads;
    try {
        (void)Catalog::load({dir});
        FAIL() << "expected RESOURCE_EXHAUSTED";
    } catch (const Error& error) {
        EXPECT_EQ(error.code(), ErrorCode::RESOURCE_EXHAUSTED) << error.what();
        const std::string what = error.what();
        EXPECT_NE(what.find("cannot be compiled"), std::string::npos) << what;
        EXPECT_EQ(what.find("does not compile"), std::string::npos) << what;
    }
}

// A message type may declare 2020-12 (with $defs and a reference), as long as AsyncAPI 3.0.0 can
// express it: the export inlines references and drops keywords beside them, and has no tuples.
TEST(Catalog, MessageTypeSchemaMayBe202012) {
    const Catalog catalog = Catalog::load({praenora::test::fixture_path("catalog-2020")});
    const auto* type = catalog.find_message_type("test.modern", kV010);
    ASSERT_NE(type, nullptr);
    ASSERT_NE(type->compiled, nullptr);
    EXPECT_TRUE(type->compiled->validate(json::parse(R"({"name": "x"})")).empty());
    EXPECT_FALSE(type->compiled->validate(json::parse(R"({"name": ""})")).empty());
    EXPECT_FALSE(type->compiled->validate(json::parse(R"({"name": 1})")).empty());
}

TEST(Catalog, MessageTypeSchemaBeyondAsyncApiIsSchemaViolation) {
    try {
        (void)Catalog::load({praenora::test::fixture_path("catalog-bad/asyncapi-subset")});
        FAIL() << "expected SCHEMA_VIOLATION";
    } catch (const Error& error) {
        EXPECT_EQ(error.code(), ErrorCode::SCHEMA_VIOLATION);
        const std::string message = error.what();
        EXPECT_NE(message.find(": /properties/pair (prefixItems)"), std::string::npos) << message;
        EXPECT_NE(error.location().file.find("0.1.0.json"), std::string::npos);
        EXPECT_EQ(error.location().pointer, "/schema");
    }
}

TEST(Catalog, UnknownMessageTypeReferenceReported) {
    const Catalog catalog =
        Catalog::load({praenora::test::fixture_path("catalog-bad/unknown-message-type")});
    const auto report = catalog.check();
    ASSERT_FALSE(report.ok());
    ASSERT_EQ(report.diagnostics.size(), 1u) << report.to_text();
    const auto& diagnostic = report.diagnostics.front();
    EXPECT_EQ(diagnostic.code, ErrorCode::CATALOG_ENTRY_NOT_FOUND);
    EXPECT_NE(diagnostic.message.find("test.missing@0.1.0"), std::string::npos)
        << diagnostic.message;
    EXPECT_NE(diagnostic.message.find("test.orphan@0.1.0"), std::string::npos)
        << diagnostic.message;
    EXPECT_EQ(diagnostic.location.pointer, "/inputs/in/type");
}

TEST(Catalog, DigestIsStable) {
    const Catalog first = Catalog::load({});
    const Catalog second = Catalog::load({});
    const auto* a = first.find_workflow("example.estimate-predict", kV010);
    const auto* b = second.find_workflow("example.estimate-predict", kV010);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(a->digest.size(), 64u);
    EXPECT_EQ(a->digest, b->digest);
    EXPECT_EQ(a->digest, praenora::detail::sha256_hex(praenora::detail::canonical_json(a->raw)));
    const auto* type = first.find_message_type("pmp.observation-batch", kV010);
    ASSERT_NE(type, nullptr);
    EXPECT_EQ(type->digest, second.find_message_type("pmp.observation-batch", kV010)->digest);
    EXPECT_NE(type->digest, a->digest);
}

TEST(Catalog, ObservationBatchSchemaAppliesSpecDefaults) {
    const Catalog catalog = Catalog::load({});
    const auto& schema = message_schema(catalog, "pmp.observation-batch");
    const json batch = {
        {"window", {{"start", 0.0}, {"end", 1.0}}},
        {"time_unit", "d"},
        {"observations",
         json::array({json::parse(R"({"series_id":"S","variable_id":"v","time":1,"value":2})")})}};
    std::vector<SchemaIssue> issues;
    const json filled = schema.apply_defaults(batch, issues);
    EXPECT_TRUE(issues.empty());
    const json& row = filled.at("observations").at(0);
    EXPECT_EQ(row.at("missing"), false);
    EXPECT_EQ(row.at("censoring"), "none");
    EXPECT_EQ(row.at("weight"), 1);

    // A null value needs a reason: a missing row, or a censored row with its limit.
    json missing = batch;
    missing["observations"][0]["value"] = nullptr;
    EXPECT_FALSE(schema.validate(missing).empty());
    missing["observations"][0]["missing"] = true;
    EXPECT_TRUE(schema.validate(missing).empty());
    json censored = batch;
    censored["observations"][0]["value"] = nullptr;
    censored["observations"][0]["censoring"] = "left";
    EXPECT_FALSE(schema.validate(censored).empty());
    censored["observations"][0]["upper_limit"] = 0.5;
    EXPECT_TRUE(schema.validate(censored).empty());
}

TEST(Catalog, PredictionQuantileRequiredOnlyForQuantileKind) {
    const Catalog catalog = Catalog::load({});
    const auto& schema = message_schema(catalog, "pmp.prediction-set");
    const auto set = [](const json& row) {
        return json{{"issued_at", 3.0}, {"time_unit", "d"}, {"predictions", json::array({row})}};
    };
    json row = {{"series_id", "S"},
                {"variable_id", "v"},
                {"time", 4.0},
                {"value", 1.5},
                {"prediction_kind", "quantile"}};
    EXPECT_FALSE(schema.validate(set(row)).empty()); // quantile kind without quantile
    row["quantile"] = 0.9;
    EXPECT_TRUE(schema.validate(set(row)).empty());
    row["quantile"] = 1.0;
    EXPECT_FALSE(schema.validate(set(row)).empty()); // outside (0, 1)
    row["prediction_kind"] = "latent_mean";
    row["quantile"] = 0.9;
    EXPECT_FALSE(schema.validate(set(row)).empty()); // quantile on another kind
    row.erase("quantile");
    EXPECT_TRUE(schema.validate(set(row)).empty());
}

TEST(Catalog, SameIdInDifferentKindsIsNotDuplicate) {
    const Catalog catalog = Catalog::load({praenora::test::fixture_path("catalog-shared-id")});
    const auto report = catalog.check();
    EXPECT_TRUE(report.ok()) << report.to_text();
    EXPECT_NE(catalog.find_message_type("test.shared", kV010), nullptr);
    EXPECT_NE(catalog.find_capability("test.shared", kV010), nullptr);
    // Two kinds define test.shared@0.1.0, so the kind-less lookup is ambiguous.
    EXPECT_EQ(catalog.raw_entry("test.shared", kV010), nullptr);
    const auto* type = catalog.raw_entry("message-type", "test.shared", kV010);
    ASSERT_NE(type, nullptr);
    EXPECT_EQ(type->at("kind"), "message-type");
    const auto* capability = catalog.raw_entry("capability-definition", "test.shared", kV010);
    ASSERT_NE(capability, nullptr);
    EXPECT_EQ(capability->at("kind"), "capability-definition");
    EXPECT_EQ(catalog.raw_entry("workflow-definition", "test.shared", kV010), nullptr);
    // An id@version defined by one kind only is found without the kind.
    ASSERT_NE(catalog.raw_entry("pmp.observation-batch", kV010), nullptr);
}

TEST(Catalog, UnknownWorkflowReferencesReported) {
    const Catalog catalog =
        Catalog::load({praenora::test::fixture_path("catalog-bad/unknown-references")});
    const auto report = catalog.check();
    ASSERT_EQ(report.diagnostics.size(), 3u) << report.to_text();
    for (const auto& diagnostic : report.diagnostics) {
        EXPECT_EQ(diagnostic.code, ErrorCode::CATALOG_ENTRY_NOT_FOUND) << diagnostic.message;
        EXPECT_NE(diagnostic.message.find("test.dangling@0.1.0"), std::string::npos);
    }
    const auto mentions = [&](const std::string& text, const std::string& pointer) {
        return std::any_of(report.diagnostics.begin(), report.diagnostics.end(),
                           [&](const praenora::Diagnostic& d) {
                               return d.message.find(text) != std::string::npos &&
                                      d.location.pointer == pointer;
                           });
    };
    EXPECT_TRUE(mentions("unknown message type test.nowhere@0.1.0", "/inputs/source/type"));
    EXPECT_TRUE(mentions("unknown message type test.void@0.1.0", "/outputs/result/type"));
    EXPECT_TRUE(mentions("unknown capability test.nothing@0.1.0", "/steps/a/capability"));
}

TEST(Catalog, LocatesPointersInEntries) {
    const Catalog catalog = Catalog::load({praenora::test::fixture_path("catalog")});
    // An embedded entry is named by its resource path.
    const auto embedded = catalog.locate("workflow-definition", "example.estimate-predict", kV010,
                                         "/connections/2/delay");
    EXPECT_EQ(embedded.file, "catalog/workflows/example.estimate-predict/0.1.0.json");
    EXPECT_EQ(embedded.pointer, "/connections/2/delay");
    EXPECT_GT(embedded.line, 0);
    EXPECT_GT(embedded.column, 0);
    // An entry read from a directory is named by its file.
    const auto read = catalog.locate("capability-definition", "test.echo", kV010, "/outputs");
    EXPECT_EQ(praenora::test::utf8_path(read.file),
              praenora::test::fixture_path("catalog/capabilities/test.echo/0.1.0.json"))
        << read.file;
    EXPECT_GT(read.line, 0);
    // No such entry (of that kind): the pointer only.
    const auto none = catalog.locate("message-type", "test.echo", kV010, "/schema");
    EXPECT_TRUE(none.file.empty());
    EXPECT_EQ(none.line, 0);
    EXPECT_EQ(none.pointer, "/schema");
}

namespace {

// The two places a model `href` appears: the model set's `models[].href` and the candidate set's
// `candidates[].model.href`, each with the pointer at which a bad `href` is reported.
struct HrefCase {
    const char* type;
    const char* pointer;
};
const HrefCase kHrefCases[] = {{"pmp.model-set", "/models/0/href"},
                               {"pmp.candidate-set", "/candidates/0/model/href"}};

json with_href(const std::string& type, const std::string& href) {
    const std::string zeros(64, '0');
    if (type == "pmp.model-set") {
        return {{"models", json::array({{{"id", "m"}, {"href", href}, {"sha256", zeros}}})}};
    }
    return {{"candidates", json::array({{{"id", "c"},
                                         {"model", {{"href", href}, {"sha256", zeros}}},
                                         {"parameters", json::object()},
                                         {"status", "s"},
                                         {"origin", "o"}}})}};
}

// A relative `href` of `length` characters: segments of 100 `a`s joined by `/`, the last shorter.
std::string relative_href(std::size_t length) {
    std::string href;
    while (href.size() < length) {
        if (!href.empty()) {
            href += '/';
        }
        href.append(std::min<std::size_t>(100, length - href.size()), 'a');
    }
    return href;
}

// `count` copies of `text`.
std::string repeated(const std::string& text, std::size_t count) {
    std::string result;
    for (std::size_t i = 0; i < count; ++i) {
        result += text;
    }
    return result;
}

// A relative `href` of 4096 characters, nearly all of four bytes: 64 segments of 63 U+1F600 (252
// bytes each) joined by `/`, the last ending in a three-byte U+20AC (255 bytes).
std::string wide_href() {
    std::string href;
    for (int i = 0; i < 64; ++i) {
        if (i > 0) {
            href += '/';
        }
        href += repeated("\xF0\x9F\x98\x80", 63);
    }
    return href + "\xE2\x82\xAC";
}

std::string issues_text(const std::vector<SchemaIssue>& issues) {
    std::string text;
    for (const auto& issue : issues) {
        text += issue.pointer + ": " + issue.message + "\n";
    }
    return text;
}

} // namespace

TEST(Catalog, ModelHrefFormsAccepted) {
    const Catalog catalog = Catalog::load({});
    const std::vector<std::string> hrefs = {
        "a/model.xml",
        "inputs/models/sir/sir.xml",
        "a/model 1.xml",
        "\xC3\xA4/m \xC3\xB6.xml", // "ä/m ö.xml"
        "x",
        "a/.hidden",
        "a/..b",
        "a/b:c.xml",
        "data:,",
        "data:text/plain,model m",
        "data:application/sbml+xml;base64,PHNibWwvPg==",
        std::string(255, 'a'),
        "a/" + std::string(255, 'b'),               // a 255-byte segment after the first
        repeated("\xC3\xA4", 127),                  // 127 "ä": one segment of 254 bytes
        "data:" + std::string(256, 'a') + ",model", // a media part of exactly 256 bytes
        relative_href(4096),
        // The hardest subjects at the limit, where the regular expression runs over the whole
        // `href` (ADR-0047): 4096 characters nearly all of four bytes, and 2048 segments, the
        // most that 4096 characters hold (2047 of `a` and a last `aa`).
        wide_href(),
        repeated("a/", 2047) + "aa",
    };
    for (const auto& item : kHrefCases) {
        const auto& schema = message_schema(catalog, item.type);
        for (const auto& href : hrefs) {
            const auto issues = schema.validate(with_href(item.type, href));
            EXPECT_TRUE(issues.empty()) << item.type << " " << href.substr(0, 80) << "\n"
                                        << issues_text(issues);
        }
    }
}

TEST(Catalog, ModelHrefFormsRefused) {
    const Catalog catalog = Catalog::load({});
    const std::vector<std::string> hrefs = {
        "/abs/m.xml",
        "\\\\server\\m",
        "C:/m.xml",
        "c:m.xml",
        "a\\b.xml",
        "../m.xml",
        "a/../m.xml",
        "./m.xml",
        "a/./m.xml",
        "a//m.xml",
        "a/",
        "https://example.org/m.xml",
        "file:///m.xml",
        "DATA:,x",
        "data:text/plain",
        "data:" + std::string(257, 'a') + ",model", // a media part of 257 bytes
        std::string(256, 'a'),
        "a/" + std::string(256, 'b'), // a 256-byte segment after the first
        repeated("\xC3\xA4", 128),    // 128 "ä": one segment of 256 bytes
        "a/.",
        "a/..",
        // Line breaks, in either form: an `href` holds none. The first two would be accepted, by
        // the line after the break, where `^` and `$` also match at a line's start and end (the
        // MSVC library of Visual Studio 2022).
        "/abs\nm.xml",
        "x\ndata:,y",
        "a\nb.xml",
        "a\rb.xml",
        "data:,a\nb",
        "data:,a\r\nb",
        relative_href(4097),
    };
    for (const auto& item : kHrefCases) {
        const auto& schema = message_schema(catalog, item.type);
        for (const auto& href : hrefs) {
            const auto issues = schema.validate(with_href(item.type, href));
            EXPECT_TRUE(std::any_of(
                issues.begin(), issues.end(),
                [&](const SchemaIssue& issue) { return issue.pointer == item.pointer; }))
                << item.type << " " << href.substr(0, 80) << "\n"
                << issues_text(issues);
        }
    }
}

TEST(Catalog, LargeDataHrefValidates) {
    const Catalog catalog = Catalog::load({});
    const std::string href =
        "data:application/octet-stream;base64," + std::string(8u * 1024u * 1024u, 'A');
    for (const auto& item : kHrefCases) {
        const auto& schema = message_schema(catalog, item.type);
        const auto issues = schema.validate(with_href(item.type, href));
        EXPECT_TRUE(issues.empty()) << item.type << "\n" << issues_text(issues);
    }
}

// A `data:` URI of several MiB without its comma fails its pattern, and the message shows only
// the start of the `href` (the bound of every validation message, ADR-0047): it stays short and
// valid UTF-8, and still names the rule. 2 MiB, as the pattern runs at every offset of it.
TEST(Catalog, LargeInvalidDataHrefMessageShortened) {
    const Catalog catalog = Catalog::load({});
    const std::string href = "data:" + std::string(2u * 1024u * 1024u, 'A');
    const auto issues =
        message_schema(catalog, "pmp.model-set").validate(with_href("pmp.model-set", href));
    ASSERT_FALSE(issues.empty());
    for (const auto& issue : issues) {
        EXPECT_LE(issue.message.size(), 1024u) << issue.message.substr(0, 80);
        EXPECT_TRUE(praenora::detail::is_valid_utf8(issue.message));
    }
    EXPECT_TRUE(std::any_of(issues.begin(), issues.end(), [&](const SchemaIssue& issue) {
        return issue.pointer == "/models/0/href" &&
               issue.message == "String '" + href.substr(0, 256) +
                                    "...' does not match pattern '^data:[^,]{0,256},'.";
    })) << issues_text(issues);
}

// A property of several MiB that a model set does not allow is reported at the model that holds
// it, the message naming it shortened: neither the pointer nor the message grows with the key.
TEST(Catalog, LongUnknownPropertyReportedAtItsObject) {
    const Catalog catalog = Catalog::load({});
    const std::string key(2u * 1024u * 1024u, 'k');
    json set = with_href("pmp.model-set", "a/m.xml");
    set["models"][0][key] = 1;
    const auto issues = message_schema(catalog, "pmp.model-set").validate(set);
    ASSERT_EQ(issues.size(), 1u) << issues_text(issues).substr(0, 400);
    EXPECT_EQ(issues[0].pointer, "/models/0");
    EXPECT_EQ(issues[0].message, "property '" + key.substr(0, 256) + "...' is not allowed");
}

TEST(Catalog, LongRelativeHrefRefusedWithoutRegex) {
    // An `href` beyond 4096 characters that is not a `data:` URI is refused by `maxLength` alone:
    // the pattern of a relative path never runs over it, so its length costs no regex stack.
    // 64 KiB, well beyond 4096, keeps the test quick in the sanitizer trees.
    const Catalog catalog = Catalog::load({});
    const std::size_t size = 64u * 1024u;
    std::string slashes;
    slashes.reserve(size);
    while (slashes.size() < size) {
        slashes += "a/";
    }
    const std::vector<std::string> hrefs = {std::string(size, 'a'), slashes};
    for (const auto& item : kHrefCases) {
        const auto& schema = message_schema(catalog, item.type);
        for (const auto& href : hrefs) {
            const auto issues = schema.validate(with_href(item.type, href));
            EXPECT_TRUE(std::any_of(
                issues.begin(), issues.end(),
                [&](const SchemaIssue& issue) { return issue.pointer == item.pointer; }))
                << item.type << " " << href.substr(0, 80) << "\n"
                << issues_text(issues).substr(0, 2000);
            EXPECT_TRUE(std::none_of(issues.begin(), issues.end(),
                                     [](const SchemaIssue& issue) {
                                         return issue.message.find("pattern") != std::string::npos;
                                     }))
                << item.type << " " << href.substr(0, 80) << "\n"
                << issues_text(issues).substr(0, 2000);
        }
    }
}
