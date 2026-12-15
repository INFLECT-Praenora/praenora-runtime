// The request checks that every provider of praenora.sim-core@0 shares
// (src/providers/common/sim_core_request.hpp; docs/specs/sim-core-service.md): the sizes, the
// request's members and types, the rules of the model's bytes and the grid's size, each refused
// with the same status and the same details.pointer whichever provider checks.
#include "sim_core_request.hpp"

#include <praenora/sdk/sim_core.h>

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace sc = praenora::detail::sim_core;
using nlohmann::json;

namespace {

using Checked = std::variant<sc::Request, sc::Refusal>;

constexpr const char* kSbml = R"({"model":{"kind":"sbml"}})";

praenora_bytes bytes_of(const std::string& text) {
    return praenora_bytes{text.data(), text.size()};
}

Checked check(const std::string& request, const std::string& model = "<sbml/>") {
    return sc::check_request(bytes_of(request), bytes_of(model));
}

// The request a check accepted; fails the test when it refused.
const sc::Request& accepted(const Checked& checked) {
    static const sc::Request none{};
    const auto* request = std::get_if<sc::Request>(&checked);
    if (request == nullptr) {
        const auto& refusal = std::get<sc::Refusal>(checked);
        ADD_FAILURE() << "refused: " << refusal.message << " " << refusal.details.dump();
        return none;
    }
    return *request;
}

// The refusal a check gave; fails the test when it accepted.
const sc::Refusal& refused(const Checked& checked) {
    static const sc::Refusal none{PRAENORA_STATUS_OK, "", json::object()};
    const auto* refusal = std::get_if<sc::Refusal>(&checked);
    if (refusal == nullptr) {
        ADD_FAILURE() << "accepted: " << accepted(checked).document.dump();
        return none;
    }
    return *refusal;
}

// Expects an INVALID_ARGUMENT refusal of `request` whose details.pointer is `pointer`.
void expect_pointer(const std::string& request, const std::string& pointer,
                    const std::string& model = "<sbml/>") {
    const Checked checked = check(request, model);
    const sc::Refusal& refusal = refused(checked);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT) << request;
    EXPECT_EQ(refusal.details.value("pointer", "<none>"), pointer) << request;
    EXPECT_EQ(refusal.details.value("service", ""), "praenora.sim-core") << request;
    EXPECT_FALSE(refusal.message.empty()) << request;
}

// A request for a model of the kind `kind` (sbml or antimony), with `members` after the model.
std::string text_request(const std::string& kind, const std::string& members = "") {
    return R"({"model":{"kind":")" + kind + R"("})" + members + "}";
}

// Expects that a rule of the model's text refuses `text` of the kind `kind`: DATA_INVALID, with
// details.reason "model" and details.rule `rule`, as the simulation service and the model
// conversion service refuse such text.
void expect_rule(const std::string& kind, const std::string& text, const std::string& rule) {
    const Checked checked = check(text_request(kind), text);
    const sc::Refusal& refusal = refused(checked);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_DATA_INVALID) << kind << " '" << text << "'";
    EXPECT_EQ(refusal.details,
              json({{"reason", "model"}, {"rule", rule}, {"service", "praenora.sim-core"}}))
        << kind << " '" << text << "'";
    EXPECT_EQ(refusal.message.rfind("praenora.sim-core: ", 0), 0u) << refusal.message;
}

// Expects that the rules of the model's text let `text` of the kind `kind` pass.
void expect_text_accepted(const std::string& kind, const std::string& text) {
    const Checked checked = check(text_request(kind), text);
    EXPECT_TRUE(std::holds_alternative<sc::Request>(checked)) << kind << " '" << text << "'";
    if (const auto* refusal = std::get_if<sc::Refusal>(&checked)) {
        ADD_FAILURE() << refusal->message << " " << refusal->details.dump();
    }
}

// A request with the member `name` set to the JSON text `value`, beside a minimal model.
std::string with_member(const std::string& name, const std::string& value) {
    return R"({"model":{"kind":"sbml"},")" + name + R"(":)" + value + "}";
}

} // namespace

TEST(SimCoreRequest, CheckRequestIsNoexcept) {
    static_assert(noexcept(sc::check_request(praenora_bytes{}, praenora_bytes{})),
                  "check_request does not throw");
    SUCCEED();
}

TEST(SimCoreRequest, AcceptsMinimalSbml) {
    const Checked checked = check(kSbml, "<sbml/>");
    const sc::Request& request = accepted(checked);
    EXPECT_EQ(request.model.kind, "sbml");
    EXPECT_FALSE(request.model.id.has_value());
    EXPECT_FALSE(request.model.scenario.has_value());
    EXPECT_EQ(request.points, 61u) << "max(2, round(3600 / 60) + 1)";
    EXPECT_EQ(request.document, json::parse(kSbml));
}

TEST(SimCoreRequest, AcceptsEveryMember) {
    const std::string text = R"({
        "model": {"kind": "antimony"},
        "duration": 100, "interval": 2.5, "observables": ["S1", "S2"], "engine": "tellurium",
        "parameters": {"k": 0.5, "y0": 3}, "verify": ["finite", "admissible"],
        "bounds": {"S1": [0, null], "S2": [null, 1e3]}, "cross_engine": "other",
        "tolerance": 0.01})";
    const Checked checked = check(text, "model m\nend\n");
    const sc::Request& request = accepted(checked);
    EXPECT_EQ(request.model.kind, "antimony");
    EXPECT_EQ(request.points, 41u);
    EXPECT_EQ(request.document, json::parse(text)) << "the members are unchanged";
}

TEST(SimCoreRequest, AcceptsCompositeAndCurated) {
    {
        const Checked checked = check(R"({"model":{"kind":"composite","id":"a.b"}})", "");
        const sc::Request& request = accepted(checked);
        EXPECT_EQ(request.model.kind, "composite");
        ASSERT_TRUE(request.model.id.has_value());
        EXPECT_EQ(*request.model.id, "a.b");
        EXPECT_FALSE(request.model.scenario.has_value());
    }
    {
        const Checked checked =
            check(R"({"model":{"kind":"curated","id":"slug","scenario":"s1"}})", "");
        const sc::Request& request = accepted(checked);
        EXPECT_EQ(request.model.kind, "curated");
        EXPECT_EQ(request.model.id.value_or(""), "slug");
        EXPECT_EQ(request.model.scenario.value_or(""), "s1");
    }
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(R"({"model":{"kind":"curated","id":"slug"}})", "")));
}

TEST(SimCoreRequest, PointsFollowTheGrid) {
    const std::vector<std::pair<std::string, std::uint64_t>> grids = {
        {R"({"duration":10,"interval":1})", 11},
        {R"({"duration":1,"interval":1})", 2},
        {R"({"duration":3,"interval":1})", 4},
        {R"({"duration":10})", 2},
        {R"({"interval":600})", 7},
        {R"({"interval":3600})", 2},
        {R"({"duration":1000000,"interval":1.5})", 666668},
        {R"({"duration":999999,"interval":1})", 1000000},
    };
    for (const auto& [members, points] : grids) {
        const std::string text = R"({"model":{"kind":"sbml"},)" + members.substr(1);
        const Checked checked = check(text);
        EXPECT_EQ(accepted(checked).points, points) << members;
    }
}

TEST(SimCoreRequest, PointsRoundHalfToEven) {
    // The library's own grid uses Python's round(): halves go to the even neighbor.
    const std::vector<std::pair<std::string, std::uint64_t>> grids = {
        {R"({"duration":150})", 3},  // 2.5 -> 2
        {R"({"duration":210})", 5},  // 3.5 -> 4
        {R"({"duration":90})", 3},   // 1.5 -> 2
        {R"({"duration":30})", 2},   // 0.5 -> 0, then at least 2
    };
    for (const auto& [members, points] : grids) {
        const std::string text = R"({"model":{"kind":"sbml"},)" + members.substr(1);
        const Checked checked = check(text);
        EXPECT_EQ(accepted(checked).points, points) << members;
    }
}

TEST(SimCoreRequest, UnknownMemberIsRefused) {
    expect_pointer(R"({"model":{"kind":"sbml"},"frobnicate":1})", "/frobnicate");
    expect_pointer(R"({"model":{"kind":"sbml","frobnicate":1}})", "/model/frobnicate");
    expect_pointer(R"({"model":{"kind":"sbml"},"Duration":1})", "/Duration");
}

TEST(SimCoreRequest, FirstUnknownMemberByNameIsReported) {
    expect_pointer(R"({"model":{"kind":"sbml"},"zeta":1,"alpha":2})", "/alpha");
}

TEST(SimCoreRequest, RequestThatIsNotAnObjectIsRefused) {
    for (const char* text : {"", "[]", "1", "\"model\"", "null", "{", "{\"model\":", "{} {}",
                             "{\"model\":{\"kind\":\"sbml\"}} x", "{'model': 1}"}) {
        expect_pointer(text, "");
    }
}

TEST(SimCoreRequest, ModelIsRequiredAndAnObject) {
    expect_pointer("{}", "/model");
    expect_pointer(R"({"model":"sbml"})", "/model");
    expect_pointer(R"({"model":null})", "/model");
    expect_pointer(R"({"model":[]})", "/model");
}

TEST(SimCoreRequest, UnknownKindIsRefused) {
    expect_pointer(R"({"model":{"kind":"mystery"}})", "/model/kind");
    expect_pointer(R"({"model":{"kind":"SBML"}})", "/model/kind");
    expect_pointer(R"({"model":{"kind":""}})", "/model/kind");
    expect_pointer(R"({"model":{"kind":1}})", "/model/kind");
    expect_pointer(R"({"model":{"kind":null}})", "/model/kind");
    expect_pointer(R"({"model":{}})", "/model/kind");
}

TEST(SimCoreRequest, MissingIdForCompositeIsRefused) {
    expect_pointer(R"({"model":{"kind":"composite"}})", "/model/id", "");
    expect_pointer(R"({"model":{"kind":"curated"}})", "/model/id", "");
    expect_pointer(R"({"model":{"kind":"composite","id":""}})", "/model/id", "");
    expect_pointer(R"({"model":{"kind":"curated","id":7}})", "/model/id", "");
}

TEST(SimCoreRequest, IdIsRefusedForModelText) {
    expect_pointer(R"({"model":{"kind":"sbml","id":"x"}})", "/model/id");
    expect_pointer(R"({"model":{"kind":"antimony","id":"x"}})", "/model/id");
}

TEST(SimCoreRequest, ScenarioOnlyForCurated) {
    expect_pointer(R"({"model":{"kind":"sbml","scenario":"s"}})", "/model/scenario");
    expect_pointer(R"({"model":{"kind":"antimony","scenario":"s"}})", "/model/scenario");
    expect_pointer(R"({"model":{"kind":"composite","id":"x","scenario":"s"}})", "/model/scenario",
                   "");
    expect_pointer(R"({"model":{"kind":"curated","id":"x","scenario":""}})", "/model/scenario", "");
    expect_pointer(R"({"model":{"kind":"curated","id":"x","scenario":3}})", "/model/scenario", "");
}

TEST(SimCoreRequest, WrongTypeNamesPointer) {
    expect_pointer(R"({"model":{"kind":"sbml"},"observables":["a",1]})", "/observables/1");
    expect_pointer(with_member("observables", R"("a")"), "/observables");
    expect_pointer(with_member("observables", R"(["a",""])"), "/observables/1");
    expect_pointer(with_member("observables", R"([null])"), "/observables/0");
    expect_pointer(with_member("duration", R"("60")"), "/duration");
    expect_pointer(with_member("duration", "true"), "/duration");
    expect_pointer(with_member("duration", "null"), "/duration");
    expect_pointer(with_member("interval", "[1]"), "/interval");
    expect_pointer(with_member("engine", "1"), "/engine");
    expect_pointer(with_member("engine", R"("")"), "/engine");
    expect_pointer(with_member("engine", "null"), "/engine");
    expect_pointer(with_member("cross_engine", "false"), "/cross_engine");
    expect_pointer(with_member("cross_engine", R"("")"), "/cross_engine");
    expect_pointer(with_member("parameters", "[]"), "/parameters");
    expect_pointer(with_member("parameters", R"({"k":"1"})"), "/parameters/k");
    expect_pointer(with_member("parameters", R"({"k":1,"y":null})"), "/parameters/y");
    expect_pointer(with_member("verify", "{}"), "/verify");
    expect_pointer(with_member("verify", R"(["finite",1])"), "/verify/1");
    expect_pointer(with_member("bounds", "[]"), "/bounds");
    expect_pointer(with_member("tolerance", R"("0.1")"), "/tolerance");
}

TEST(SimCoreRequest, ParameterNamesAreEscapedInPointers) {
    expect_pointer(with_member("parameters", R"({"a/b":"x"})"), "/parameters/a~1b");
    expect_pointer(with_member("parameters", R"({"a~b":"x"})"), "/parameters/a~0b");
}

TEST(SimCoreRequest, DuplicateObservableIsRefused) {
    expect_pointer(with_member("observables", R"(["a","b","a"])"), "/observables/2");
    expect_pointer(with_member("observables", R"(["a","a"])"), "/observables/1");
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(with_member("observables", R"(["a","A"])"))));
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(with_member("observables", "[]"))));
}

TEST(SimCoreRequest, NumbersMustBePositiveAndFinite) {
    expect_pointer(with_member("duration", "0"), "/duration");
    expect_pointer(with_member("duration", "-1"), "/duration");
    expect_pointer(with_member("interval", "0"), "/interval");
    expect_pointer(with_member("interval", "-0.5"), "/interval");
    expect_pointer(with_member("tolerance", "0"), "/tolerance");
    expect_pointer(with_member("tolerance", "-1e-3"), "/tolerance");
}

TEST(SimCoreRequest, NumberThatNoDoubleHoldsIsNotReadable) {
    // The JSON parser refuses a number outside the range of a double, so the request is refused
    // as one that is not valid JSON, at the whole document.
    for (const char* name : {"duration", "interval", "tolerance"}) {
        expect_pointer(with_member(name, "1e999"), "");
        expect_pointer(with_member(name, "-1e999"), "");
    }
}

TEST(SimCoreRequest, IntervalAboveDurationIsRefused) {
    expect_pointer(R"({"model":{"kind":"sbml"},"duration":10,"interval":20})", "/interval");
    expect_pointer(R"({"model":{"kind":"sbml"},"duration":0.5,"interval":0.6})", "/interval");
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(R"({"model":{"kind":"sbml"},"duration":10,"interval":10})")));
}

TEST(SimCoreRequest, NonFiniteParameterIsRefused) {
    // A number outside the range of a double is not readable (the parser refuses it), and JSON
    // has no spelling of NaN or Infinity: the request is not valid JSON, at the whole document.
    const Checked checked = check(with_member("parameters", R"({"k":1e999})"));
    const sc::Refusal& refusal = refused(checked);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refusal.details.value("pointer", "<none>"), "");
    expect_pointer(with_member("parameters", R"({"k":-1e999})"), "");
    expect_pointer(with_member("parameters", R"({"k":NaN})"), "");
    expect_pointer(with_member("parameters", R"({"k":Infinity})"), "");
    expect_pointer(with_member("parameters", R"({"k":-Infinity})"), "");
}

TEST(SimCoreRequest, ParametersAcceptIntegersAndFloats) {
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(with_member("parameters", R"({"k":1,"y":-2.5e-3,"z":0,"w":18446744073709551615})"))));
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(with_member("parameters", "{}"))));
}

TEST(SimCoreRequest, BoundsAcceptNull) {
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(with_member("bounds", R"({"y":[null,10]})"))));
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(with_member("bounds", R"({"y":[-1.5,null],"z":[null,null],"w":[0,1]})"))));
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(with_member("bounds", "{}"))));
}

TEST(SimCoreRequest, BoundsShapeIsChecked) {
    expect_pointer(with_member("bounds", R"({"y":10})"), "/bounds/y");
    expect_pointer(with_member("bounds", R"({"y":[1]})"), "/bounds/y");
    expect_pointer(with_member("bounds", R"({"y":[1,2,3]})"), "/bounds/y");
    expect_pointer(with_member("bounds", R"({"y":null})"), "/bounds/y");
    expect_pointer(with_member("bounds", R"({"y":["a",1]})"), "/bounds/y/0");
    expect_pointer(with_member("bounds", R"({"y":[1,"a"]})"), "/bounds/y/1");
    expect_pointer(with_member("bounds", R"({"y":[1,true]})"), "/bounds/y/1");
    expect_pointer(with_member("bounds", R"({"y":[1e999,2]})"), "");
    expect_pointer(with_member("bounds", R"({"a/b":[1]})"), "/bounds/a~1b");
}

TEST(SimCoreRequest, VerifyHoldsStrings) {
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(with_member("verify", R"(["ran","finite","admissible","anything"])"))));
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(with_member("verify", "[]"))));
}

TEST(SimCoreRequest, ModelBytesForCompositeAreRefused) {
    for (const char* kind : {"composite", "curated"}) {
        const std::string request =
            std::string(R"({"model":{"kind":")") + kind + R"(","id":"x"}})";
        const Checked checked = check(request, "<sbml/>");
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT) << kind;
        EXPECT_EQ(refusal.details.value("pointer", ""), "/model") << kind;
        EXPECT_TRUE(std::holds_alternative<sc::Request>(check(request, ""))) << kind;
    }
}

TEST(SimCoreRequest, EmptyModelTextIsRefused) {
    for (const char* kind : {"sbml", "antimony"}) {
        const std::string request = std::string(R"({"model":{"kind":")") + kind + R"("}})";
        const Checked checked = check(request, "");
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT) << kind;
        EXPECT_EQ(refusal.details.value("reason", ""), "model-text") << kind;
        EXPECT_EQ(refusal.details.value("problem", ""), "empty") << kind;
    }
    // A NULL data pointer with size 0 is empty bytes.
    const Checked checked = sc::check_request(bytes_of(kSbml), praenora_bytes{nullptr, 0});
    EXPECT_EQ(refused(checked).details.value("reason", ""), "model-text");
}

TEST(SimCoreRequest, NulInModelTextIsRefused) {
    for (const char* kind : {"sbml", "antimony"}) {
        const std::string request = std::string(R"({"model":{"kind":")") + kind + R"("}})";
        const Checked checked = check(request, std::string("ab\0cd", 5));
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT) << kind;
        EXPECT_EQ(refusal.details.value("reason", ""), "model-text") << kind;
        EXPECT_EQ(refusal.details.value("problem", ""), "nul") << kind;
        EXPECT_EQ(refusal.details.value("offset", std::size_t{99}), 2u) << kind;
    }
}

TEST(SimCoreRequest, InvalidUtf8ModelTextIsRefused) {
    const std::vector<std::pair<std::string, std::size_t>> texts = {
        {std::string("ab\xC3(", 4), 2},          // a lead byte without its continuation
        {std::string("\x80", 1), 0},             // a continuation byte alone
        {std::string("ab\xC0\x80", 4), 2},       // overlong
        {std::string("a\xED\xA0\x80", 4), 1},    // a surrogate
        {std::string("a\xF4\x90\x80\x80", 5), 1}, // above U+10FFFF
        {std::string("abc\xE2\x82", 5), 3},      // truncated
        {std::string("\xFF", 1), 0},
    };
    for (const auto& [text, offset] : texts) {
        const Checked checked = check(kSbml, text);
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(refusal.details.value("reason", ""), "model-text");
        EXPECT_EQ(refusal.details.value("problem", ""), "utf8");
        EXPECT_EQ(refusal.details.value("offset", std::size_t{99}), offset);
    }
}

TEST(SimCoreRequest, ValidUtf8ModelTextIsAccepted) {
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(kSbml, "<sbml>caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80 \xEF\xBB\xBF</sbml>")));
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(kSbml, "<sbml/>\n")));
}

TEST(SimCoreRequest, SbmlTextThatIsNotADocumentIsRefused) {
    // The text is the document itself: a path, a URI or any other text whose first character, after
    // a byte order mark and white space, is not '<' is refused before an engine could read it as a
    // file or an address (the rule not_document of the model conversion service).
    for (const std::string text :
         {"decay.xml", "/tmp/decay.xml", "C:\\models\\decay.xml", "file:///tmp/decay.xml",
          "http://example.org/decay.xml", "decay.xml\n<sbml/>", "S1 -> ; k1*S1", " \t\r\n\v\f",
          "\xEF\xBB\xBF", "\xEF\xBB\xBF decay.xml", "x<sbml/>", "\xC3\xA9<sbml/>"}) {
        expect_rule("sbml", text, "not_document");
    }
    for (const std::string text :
         {"<sbml/>", "\xEF\xBB\xBF<sbml/>", " \t\r\n\v\f<sbml/>", "\xEF\xBB\xBF\n  <sbml/>",
          "<?xml version=\"1.0\"?>\n<sbml/>", "<"}) {
        expect_text_accepted("sbml", text);
    }
}

TEST(SimCoreRequest, SbmlTextWithADocumentTypeIsRefused) {
    // A document type declaration can declare entities that name files: refused, in any case of
    // letters and anywhere, before any XML parser reads the text (the rule document_type).
    for (const std::string text :
         {"<!DOCTYPE sbml [<!ENTITY e SYSTEM \"decay.xml\">]>\n<sbml>&e;</sbml>",
          "<?xml version=\"1.0\"?>\n<!doctype sbml>\n<sbml/>", "<sbml/><!DocType x>"}) {
        expect_rule("sbml", text, "document_type");
    }
    expect_text_accepted("sbml", "<sbml><notes>DOCTYPE</notes></sbml>");
}

TEST(SimCoreRequest, AntimonyTextThatImportsIsRefused) {
    // libAntimony opens the file that an import names: the word import in code is refused, in any
    // case of letters, as the antimony provider's check of imports finds it (the rule import).
    for (const std::string text :
         {"import \"decay.ant\"\n", "IMPORT \"decay.ant\"", "S1 -> ; k1*S1\nimport \"x.ant\"\n",
          "/* a comment */ import \"x.ant\"", "M.sboTerm = 1import \"x.ant\"", "import"}) {
        expect_rule("antimony", text, "import");
    }
    for (const std::string text :
         {"S1 -> ; k1*S1; S1 = 10; k1 = 0.1", "// import \"x.ant\"\nS1 -> ; k1*S1",
          "# import \"x.ant\"\nS1 -> ; k1*S1", "x is \"import x.ant\"", "importance = 1",
          "k_import = 2", "import2 = 3"}) {
        expect_text_accepted("antimony", text);
    }
}

TEST(SimCoreRequest, AntimonyTextTheImportCheckCannotReadIsRefused) {
    // A block comment, a string or a triple-backtick block that the text does not close: what
    // libAntimony reads after it is not certain, so the check of imports cannot pass it (the rule
    // unterminated); an import before it is the rule import.
    for (const std::string text : {"S1 -> ; k1*S1 /* open", "x is \"open\nimport \"x.ant\"",
                                   "x notes ```open", "x is \"open"}) {
        expect_rule("antimony", text, "unterminated");
    }
    expect_rule("antimony", "import \"x.ant\" /* open", "import");
}

TEST(SimCoreRequest, AntimonyTextThatIsXmlIsRefused) {
    // A text whose first character, after a byte order mark and white space, is '<' is an XML
    // document, which an engine would read as SBML outside the rules of SBML text (the rule xml);
    // it comes before the check of imports.
    for (const std::string text :
         {"<sbml/>", "\xEF\xBB\xBF<sbml/>", " \n<?xml version=\"1.0\"?><sbml/>",
          "<sbml>import</sbml>", "< import"}) {
        expect_rule("antimony", text, "xml");
    }
    expect_text_accepted("antimony", "S1 -> ; k1*S1; S1 = 10; k1 = 0.1 // a < b");
}

TEST(SimCoreRequest, TextRulesComeAfterTheTextsBytesAndBeforeTheGrid) {
    // The request first, then the text's bytes (empty, NUL, UTF-8), then the rules of the text,
    // then the size of the grid.
    expect_pointer(text_request("sbml", R"(,"engine":1)"), "/engine", "decay.xml");
    for (const std::string kind : {"sbml", "antimony"}) {
        const Checked nul = check(text_request(kind), std::string("import\0x", 8));
        EXPECT_EQ(refused(nul).details.value("problem", ""), "nul") << kind;
        const Checked utf8 = check(text_request(kind), "import \xC3(");
        EXPECT_EQ(refused(utf8).details.value("problem", ""), "utf8") << kind;
    }
    const Checked sbml =
        check(text_request("sbml", R"(,"duration":1e12,"interval":1)"), "decay.xml");
    EXPECT_EQ(refused(sbml).details.value("rule", ""), "not_document");
    const Checked antimony =
        check(text_request("antimony", R"(,"duration":1e12,"interval":1)"), "import \"x\"");
    EXPECT_EQ(refused(antimony).details.value("rule", ""), "import");
    // The rules are the shared checks': a kind that a provider may not offer is checked the same.
    const Checked offered = check(text_request("antimony"), "<sbml/>");
    EXPECT_EQ(refused(offered).code, PRAENORA_STATUS_DATA_INVALID);
}

TEST(SimCoreRequest, RequestTooLargeIsRefused) {
    const std::string big(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE + 1, ' ');
    const Checked checked = check(big);
    const sc::Refusal& refusal = refused(checked);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(refusal.details.value("limit", ""), "request");
    EXPECT_EQ(refusal.details.value("size", std::size_t{0}),
              PRAENORA_SIM_CORE_MAX_REQUEST_SIZE + 1);
    EXPECT_EQ(refusal.details.value("maximum", std::size_t{0}), PRAENORA_SIM_CORE_MAX_REQUEST_SIZE);
    EXPECT_EQ(refusal.details.value("service", ""), "praenora.sim-core");
}

TEST(SimCoreRequest, RequestAtTheLimitIsRead) {
    std::string text = kSbml;
    text.resize(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE, ' ');
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(text)));
}

TEST(SimCoreRequest, ModelTooLargeIsRefused) {
    const std::string big(PRAENORA_SIM_CORE_MAX_MODEL_SIZE + 1, 'a');
    const Checked checked = check(kSbml, big);
    const sc::Refusal& refusal = refused(checked);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(refusal.details.value("limit", ""), "model");
    EXPECT_EQ(refusal.details.value("size", std::size_t{0}), PRAENORA_SIM_CORE_MAX_MODEL_SIZE + 1);
    EXPECT_EQ(refusal.details.value("maximum", std::size_t{0}), PRAENORA_SIM_CORE_MAX_MODEL_SIZE);
    // The limit comes before anything is parsed, and the model's size counts for every kind.
    const Checked unparsed = check("not json", big);
    EXPECT_EQ(refused(unparsed).details.value("limit", ""), "model");
    const Checked composite = check(R"({"model":{"kind":"composite","id":"x"}})", big);
    EXPECT_EQ(refused(composite).code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
}

TEST(SimCoreRequest, ModelAtTheLimitIsRead) {
    std::string text(PRAENORA_SIM_CORE_MAX_MODEL_SIZE, 'a');
    text.front() = '<';
    EXPECT_TRUE(std::holds_alternative<sc::Request>(check(kSbml, text)));
}

TEST(SimCoreRequest, RequestLimitComesBeforeModelLimit) {
    const std::string big_request(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE + 1, ' ');
    const std::string big_model(PRAENORA_SIM_CORE_MAX_MODEL_SIZE + 1, 'a');
    const Checked checked = check(big_request, big_model);
    EXPECT_EQ(refused(checked).details.value("limit", ""), "request");
}

TEST(SimCoreRequest, TooManyPointsIsRefused) {
    const Checked checked = check(R"({"model":{"kind":"sbml"},"duration":1e12,"interval":1})");
    const sc::Refusal& refusal = refused(checked);
    EXPECT_EQ(refusal.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_EQ(refusal.details.value("limit", ""), "points");
    EXPECT_EQ(refusal.details.value("maximum", std::uint64_t{0}), PRAENORA_SIM_CORE_MAX_POINTS);
    EXPECT_EQ(refusal.details.value("size", std::uint64_t{0}), std::uint64_t{1000000000001});
    EXPECT_EQ(refusal.details.value("service", ""), "praenora.sim-core");
}

TEST(SimCoreRequest, PointsLimitIsExact) {
    EXPECT_TRUE(std::holds_alternative<sc::Request>(
        check(R"({"model":{"kind":"sbml"},"duration":999999,"interval":1})")));
    const Checked checked = check(R"({"model":{"kind":"sbml"},"duration":1000000,"interval":1})");
    EXPECT_EQ(refused(checked).details.value("limit", ""), "points");
}

TEST(SimCoreRequest, GridBeyondAnyCountIsRefused) {
    // The count overflows a 64-bit integer, and a double too: the refusal does not report it.
    for (const char* members : {R"("duration":1e300,"interval":1)",
                                R"("duration":1e300,"interval":5e-324)",
                                R"("duration":1.7976931348623157e308,"interval":1e-300)"}) {
        const Checked checked = check(std::string(R"({"model":{"kind":"sbml"},)") + members + "}");
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.code, PRAENORA_STATUS_RESOURCE_EXHAUSTED) << members;
        EXPECT_EQ(refusal.details.value("limit", ""), "points") << members;
        EXPECT_NO_THROW(static_cast<void>(sc::error_document(refusal))) << members;
    }
}

TEST(SimCoreRequest, ProblemsAreReportedInTheDocumentedOrder) {
    // An unknown member comes before the model, the model before the other members, those before
    // the interval's relation to the duration, then the model's bytes, then the grid.
    expect_pointer(R"({"duration":"x","zzz":1,"model":{"kind":"sbml"}})", "/zzz");
    expect_pointer(R"({"duration":"x","model":{"kind":"mystery"}})", "/model/kind");
    expect_pointer(R"({"model":{"kind":"sbml"},"tolerance":-1,"duration":"x"})", "/duration");
    expect_pointer(R"({"model":{"kind":"sbml"},"duration":5,"interval":10,"tolerance":0})",
                   "/tolerance");
    // A model's bytes problem comes before the points limit.
    const Checked bytes = check(
        R"({"model":{"kind":"composite","id":"x"},"duration":1e12,"interval":1})", "x");
    EXPECT_EQ(refused(bytes).code, PRAENORA_STATUS_INVALID_ARGUMENT);
    const Checked text = check(R"({"model":{"kind":"sbml"},"duration":1e12,"interval":1})", "");
    EXPECT_EQ(refused(text).code, PRAENORA_STATUS_INVALID_ARGUMENT);
    // A request problem comes before the model's bytes.
    expect_pointer(R"({"model":{"kind":"sbml"},"engine":1})", "/engine", "");
}

TEST(SimCoreRequest, BytesWithNullDataAndSizeAreRefused) {
    {
        const Checked checked = sc::check_request(praenora_bytes{nullptr, 3}, bytes_of("x"));
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.code, PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(refusal.details.value("service", ""), "praenora.sim-core");
    }
    {
        const Checked checked = sc::check_request(bytes_of(kSbml), praenora_bytes{nullptr, 3});
        EXPECT_EQ(refused(checked).code, PRAENORA_STATUS_INVALID_ARGUMENT);
    }
    {
        // Empty request bytes are a request that is not a JSON object.
        const Checked checked = sc::check_request(praenora_bytes{nullptr, 0}, praenora_bytes{});
        EXPECT_EQ(refused(checked).code, PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(refused(checked).details.value("pointer", "<none>"), "");
    }
}

TEST(SimCoreRequest, EveryRefusalNamesTheService) {
    const std::vector<std::string> requests = {
        "", "{}", R"({"model":{"kind":"x"}})", R"({"model":{"kind":"sbml"},"x":1})",
        with_member("duration", "-1"), with_member("duration", "1e12")};
    for (const std::string& request : requests) {
        const Checked checked = check(request);
        const sc::Refusal& refusal = refused(checked);
        EXPECT_EQ(refusal.details.value("service", ""), "praenora.sim-core") << request;
        EXPECT_NE(refusal.code, PRAENORA_STATUS_OK) << request;
    }
}

TEST(SimCoreRequest, ErrorDocumentIsCanonical) {
    const Checked checked = check(R"({"model":{"kind":"sbml"},"frobnicate":1})");
    const sc::Refusal& refusal = refused(checked);
    const std::string text = sc::error_document(refusal);
    const json document = json::parse(text);
    EXPECT_EQ(document.at("code"), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(document.at("message"), refusal.message);
    EXPECT_EQ(document.at("details"), refusal.details);
    EXPECT_EQ(document.size(), 3u);
    EXPECT_EQ(text, document.dump()) << "compact, keys sorted";
    EXPECT_EQ(text.rfind(R"({"code":2,"details":{"pointer":"/frobnicate","service":)", 0), 0u)
        << text;
}

TEST(SimCoreRequest, ErrorDocumentAddsTheServiceAndReplacesBadText) {
    sc::Refusal refusal{PRAENORA_STATUS_INTERNAL, std::string("bad \xC3(text"), json::object()};
    const json document = json::parse(sc::error_document(refusal));
    EXPECT_EQ(document.at("code"), PRAENORA_STATUS_INTERNAL);
    EXPECT_EQ(document.at("details").at("service"), "praenora.sim-core");
    // The byte that is not UTF-8 is replaced by U+FFFD (EF BF BD); the text around it is kept.
    EXPECT_EQ(document.at("message").get<std::string>(), "bad \xEF\xBF\xBD(text");
    sc::Refusal bare{PRAENORA_STATUS_INTERNAL, "m", json()};
    EXPECT_EQ(json::parse(sc::error_document(bare)).at("details").at("service"),
              "praenora.sim-core");
}

TEST(SimCoreRequest, ChecksAreRepeatable) {
    const std::string request = R"({"model":{"kind":"sbml"},"observables":["a",1]})";
    const sc::Refusal first = refused(check(request));
    const sc::Refusal second = refused(check(request));
    EXPECT_EQ(sc::error_document(first), sc::error_document(second));
}
