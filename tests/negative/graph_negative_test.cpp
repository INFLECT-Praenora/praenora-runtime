// Invalid workflow graphs (tests/fixtures/catalog-bad/<case>/): each one is reported with its
// error code, and build_graph() refuses it.
#include "catalog/catalog.hpp"
#include "core/semver.hpp"
#include "graph/graph.hpp"

#include "test_support.hpp"

#include <praenora/runtime/error.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using praenora::Error;
using praenora::ErrorCode;
using praenora::detail::build_graph;
using praenora::detail::Catalog;
using praenora::detail::Endpoint;
using praenora::detail::parse_semver;
using praenora::detail::validate_graph;
using praenora::detail::WorkflowDef;

namespace {

struct Outcome {
    praenora::ValidationReport report;
    bool build_threw = false;
    ErrorCode build_code = ErrorCode::OK;
    std::string build_message;
    praenora::SourceLocation build_location;
};

// The test catalog with the entries of catalog-bad/<name>.
Catalog load_case(const std::string& name) {
    return Catalog::load({praenora::test::utf8_path(PRAENORA_TEST_CATALOG_DIR),
                          praenora::test::fixture_path("catalog-bad/" + name)});
}

// Validates and builds workflow bad.<name>@0.1.0 of catalog-bad/<name>, on top of the test catalog.
Outcome check_case(const std::string& name) {
    const Catalog catalog = load_case(name);
    const auto* definition = catalog.find_workflow("bad." + name, parse_semver("0.1.0"));
    if (definition == nullptr) {
        throw std::runtime_error("no workflow bad." + name);
    }
    Outcome outcome;
    outcome.report = validate_graph(*definition, catalog);
    try {
        (void)build_graph(*definition, catalog);
    } catch (const Error& error) {
        outcome.build_threw = true;
        outcome.build_code = error.code();
        outcome.build_message = error.what();
        outcome.build_location = error.location();
    }
    return outcome;
}

// The first diagnostic with `code`, or nullptr.
const praenora::Diagnostic* find(const praenora::ValidationReport& report, ErrorCode code) {
    const auto it = std::find_if(report.diagnostics.begin(), report.diagnostics.end(),
                                 [&](const praenora::Diagnostic& d) { return d.code == code; });
    return it == report.diagnostics.end() ? nullptr : &*it;
}

// The code and pointer of every diagnostic, in order.
std::vector<std::pair<ErrorCode, std::string>> problems(const praenora::ValidationReport& report) {
    std::vector<std::pair<ErrorCode, std::string>> found;
    for (const praenora::Diagnostic& diagnostic : report.diagnostics) {
        found.emplace_back(diagnostic.code, diagnostic.location.pointer);
    }
    return found;
}

// The cycles reported, as "a -> b -> a", in order. A GRAPH_CYCLE that names no cycle is given as
// its whole message.
std::vector<std::string> cycles(const praenora::ValidationReport& report) {
    const std::string before = "the connections with delay 0 form a cycle: ";
    const std::string after = " (a feedback connection needs delay 1)";
    std::vector<std::string> found;
    for (const praenora::Diagnostic& diagnostic : report.diagnostics) {
        if (diagnostic.code != ErrorCode::GRAPH_CYCLE) {
            continue;
        }
        const std::size_t start = diagnostic.message.find(before);
        const std::size_t end = diagnostic.message.find(after);
        found.push_back(start == std::string::npos || end == std::string::npos
                            ? diagnostic.message
                            : diagnostic.message.substr(start + before.size(),
                                                        end - start - before.size()));
    }
    return found;
}

void expect_rejected(const std::string& name, ErrorCode code) {
    const Outcome outcome = check_case(name);
    EXPECT_FALSE(outcome.report.ok()) << name;
    EXPECT_NE(find(outcome.report, code), nullptr) << name << "\n" << outcome.report.to_text();
    EXPECT_TRUE(outcome.build_threw) << name;
    EXPECT_EQ(outcome.build_code, code) << name;
}

} // namespace

TEST(Graph, CycleWithoutDelayIsGraphCycle) {
    expect_rejected("cycle", ErrorCode::GRAPH_CYCLE);
    const Outcome outcome = check_case("cycle");
    const auto* cycle = find(outcome.report, ErrorCode::GRAPH_CYCLE);
    ASSERT_NE(cycle, nullptr);
    EXPECT_NE(cycle->message.find("a -> b -> a"), std::string::npos) << cycle->message;
}

TEST(Graph, EveryCycleIsReported) {
    // Two cycles that share the steps a and b; one that e leads into at g, named from f all the
    // same; and a step that feeds itself. The delayed connection from f to e closes none.
    const Outcome outcome = check_case("cycles");
    EXPECT_EQ(cycles(outcome.report), (std::vector<std::string>{"a -> b -> a", "a -> b -> c -> a",
                                                                "f -> g -> f", "h -> h"}));
    ASSERT_EQ(outcome.report.diagnostics.size(), 4u) << outcome.report.to_text();
    std::vector<std::string> steps;
    for (const praenora::Diagnostic& diagnostic : outcome.report.diagnostics) {
        EXPECT_EQ(diagnostic.severity, praenora::Severity::error);
        EXPECT_EQ(diagnostic.location.pointer, "/connections");
        steps.push_back(diagnostic.step);
    }
    EXPECT_EQ(steps, (std::vector<std::string>{"a", "a", "f", "h"}));
    ASSERT_TRUE(outcome.build_threw);
    EXPECT_EQ(outcome.build_code, ErrorCode::GRAPH_CYCLE);
    EXPECT_EQ(outcome.build_message, outcome.report.diagnostics[0].message);
}

TEST(Graph, MoreCyclesThanTheLimitAreReportedAsSuch) {
    // Six steps that all feed one another form 409 cycles: 100 are reported, then that there are
    // more. The cycle of two other steps is reported nevertheless.
    const Catalog catalog = load_case("cycles");
    WorkflowDef definition;
    definition.name = "bad.many-cycles";
    definition.version = parse_semver("0.1.0");
    const auto connect = [&](const std::string& from, const std::string& to) {
        definition.connections.push_back({Endpoint::parse(from), Endpoint::parse(to), 0});
    };
    const std::vector<std::string> steps{"a", "b", "c", "d", "e", "f", "y", "z"};
    for (const std::string& step : steps) {
        definition.steps[step] = {"test.join", parse_semver("0.1.0")};
    }
    for (std::size_t to = 0; to < 6; ++to) {
        char port = 'a';
        for (std::size_t from = 0; from < 6; ++from) {
            if (from != to) {
                connect(steps[from] + ".out", steps[to] + ".in_" + port++);
            }
        }
    }
    connect("y.out", "z.in_a");
    connect("z.out", "y.in_a");

    const praenora::ValidationReport report = validate_graph(definition, catalog);
    const std::vector<std::string> found = cycles(report);
    ASSERT_EQ(found.size(), 102u) << report.to_text();
    EXPECT_EQ(report.error_count(), 102u);
    EXPECT_EQ(found[0], "a -> b -> a");
    EXPECT_EQ(found[1], "a -> b -> c -> a");
    EXPECT_NE(found[100].find("more cycles than the 100 reported between the steps "
                              "a, b, c, d, e, f"),
              std::string::npos)
        << found[100];
    EXPECT_EQ(report.diagnostics[100].location.pointer, "/connections");
    EXPECT_EQ(found[101], "y -> z -> y");
}

TEST(Graph, CyclesOfBrokenConnectionsAreReported) {
    // The cycle of a and b passes a connection that starts at an output but ends at one too, that
    // of c and d a fan-in, and that of g and h two unknown ports: each is a cycle still once those
    // are corrected. The connection from f back to e is written backwards, from an input to an
    // output, and closes no cycle.
    const Outcome outcome = check_case("cycles-of-broken-connections");
    EXPECT_EQ(problems(outcome.report), (std::vector<std::pair<ErrorCode, std::string>>{
                                            {ErrorCode::PORT_UNKNOWN, "/connections/0/to"},
                                            {ErrorCode::GRAPH_INVALID, "/connections/4/to"},
                                            {ErrorCode::PORT_UNKNOWN, "/connections/6/from"},
                                            {ErrorCode::PORT_UNKNOWN, "/connections/6/to"},
                                            {ErrorCode::PORT_UNKNOWN, "/connections/7/to"},
                                            {ErrorCode::PORT_UNKNOWN, "/connections/9/from"},
                                            {ErrorCode::PORT_UNKNOWN, "/connections/9/to"},
                                            {ErrorCode::GRAPH_CYCLE, "/connections"},
                                            {ErrorCode::GRAPH_CYCLE, "/connections"},
                                            {ErrorCode::GRAPH_CYCLE, "/connections"},
                                        }))
        << outcome.report.to_text();
    EXPECT_EQ(cycles(outcome.report),
              (std::vector<std::string>{"a -> b -> a", "c -> d -> c", "g -> h -> g"}));
}

TEST(Graph, UnknownCapabilityLeavesTheOtherChecks) {
    // Step u's capability is unknown, and so are its ports: that is one problem, which says what is
    // not checked. The fan-in at u.in, the delayed connections from u into a required input and
    // into a workflow output, the unknown port at the other end of a connection and the cycle of k
    // and u do not depend on it. The delayed connection from r into u may feed an optional input,
    // so nothing is said of it. The connection from m back to u starts at an input of m: it is
    // written backwards, and closes no cycle.
    const Outcome outcome = check_case("unknown-capability");
    EXPECT_EQ(problems(outcome.report),
              (std::vector<std::pair<ErrorCode, std::string>>{
                  {ErrorCode::CATALOG_ENTRY_NOT_FOUND, "/steps/u/capability"},
                  {ErrorCode::GRAPH_INVALID, "/connections/1/to"},
                  {ErrorCode::GRAPH_INVALID, "/connections/2/delay"},
                  {ErrorCode::GRAPH_INVALID, "/connections/3/delay"},
                  {ErrorCode::PORT_UNKNOWN, "/connections/4/to"},
                  {ErrorCode::PORT_UNKNOWN, "/connections/8/from"},
                  {ErrorCode::GRAPH_CYCLE, "/connections"},
              }))
        << outcome.report.to_text();
    EXPECT_EQ(cycles(outcome.report), (std::vector<std::string>{"k -> u -> k"}));
    const praenora::Diagnostic& unknown = outcome.report.diagnostics.at(0);
    EXPECT_EQ(unknown.step, "u");
    EXPECT_NE(unknown.message.find("unknown capability test.nothing@0.1.0; its ports and their "
                                   "message types are not checked"),
              std::string::npos)
        << unknown.message;
    ASSERT_TRUE(outcome.build_threw);
    EXPECT_EQ(outcome.build_code, ErrorCode::CATALOG_ENTRY_NOT_FOUND);
}

TEST(Graph, UnknownPortIsPortUnknown) {
    expect_rejected("unknown-port", ErrorCode::PORT_UNKNOWN);
    const Outcome outcome = check_case("unknown-port");
    const auto* unknown = find(outcome.report, ErrorCode::PORT_UNKNOWN);
    ASSERT_NE(unknown, nullptr);
    EXPECT_NE(unknown->message.find("a.input"), std::string::npos) << unknown->message;
    EXPECT_EQ(unknown->location.pointer, "/connections/0/to");
}

// The first diagnostic of case `name` with `code`; its message must contain every one of `parts`.
void expect_message(const std::string& name, ErrorCode code,
                    const std::vector<std::string>& parts) {
    const Outcome outcome = check_case(name);
    const auto* diagnostic = find(outcome.report, code);
    ASSERT_NE(diagnostic, nullptr) << name;
    for (const auto& part : parts) {
        EXPECT_NE(diagnostic->message.find(part), std::string::npos)
            << name << ": '" << part << "' not in: " << diagnostic->message;
    }
}

TEST(Graph, TypeMismatchIsPortTypeMismatch) {
    expect_rejected("type-mismatch", ErrorCode::PORT_TYPE_MISMATCH);
    expect_message("type-mismatch", ErrorCode::PORT_TYPE_MISMATCH,
                   {"inputs.source -> a.in", "pmp.observation-batch@0.1.0", "test.blob@0.1.0"});
}

TEST(Graph, TypeAndVersionMismatchIsOnlyPortTypeMismatch) {
    // Two different types at different versions: a type mismatch, not also a version problem.
    expect_rejected("type-and-version-mismatch", ErrorCode::PORT_TYPE_MISMATCH);
    expect_message("type-and-version-mismatch", ErrorCode::PORT_TYPE_MISMATCH,
                   {"inputs.source -> a.in", "test.other@0.2.0", "test.blob@0.1.0"});
    const Outcome outcome = check_case("type-and-version-mismatch");
    const auto* mismatch = find(outcome.report, ErrorCode::PORT_TYPE_MISMATCH);
    ASSERT_NE(mismatch, nullptr);
    EXPECT_EQ(mismatch->location.pointer, "/connections/0");
    EXPECT_EQ(find(outcome.report, ErrorCode::MESSAGE_TYPE_INCOMPATIBLE), nullptr)
        << outcome.report.to_text();
}

TEST(Graph, TypeVersionMismatchIsMessageTypeIncompatible) {
    // One message type at two versions: a connection's ends carry the same version of a type.
    expect_rejected("version-mismatch", ErrorCode::MESSAGE_TYPE_INCOMPATIBLE);
    expect_message("version-mismatch", ErrorCode::MESSAGE_TYPE_INCOMPATIBLE,
                   {"inputs.source -> a.in", "test.blob@0.2.0", "test.blob@0.1.0"});
    const Outcome outcome = check_case("version-mismatch");
    const auto* incompatible = find(outcome.report, ErrorCode::MESSAGE_TYPE_INCOMPATIBLE);
    ASSERT_NE(incompatible, nullptr);
    EXPECT_EQ(incompatible->location.pointer, "/connections/0");
    EXPECT_EQ(find(outcome.report, ErrorCode::PORT_TYPE_MISMATCH), nullptr)
        << outcome.report.to_text();
}

TEST(Graph, FanInIsGraphInvalid) {
    expect_rejected("fan-in", ErrorCode::GRAPH_INVALID);
    expect_message("fan-in", ErrorCode::GRAPH_INVALID,
                   {"inputs.other -> a.in", "a.in already has an incoming connection"});
}

TEST(Graph, DelayedEdgeIntoRequiredPortIsGraphInvalid) {
    expect_rejected("delayed-required", ErrorCode::GRAPH_INVALID);
    expect_message("delayed-required", ErrorCode::GRAPH_INVALID,
                   {"a.out -> b.in", "delayed connection", "optional input"});
}

TEST(Graph, DelayedEdgeFromAnUnknownPortIsCheckedToo) {
    // The output that the connection starts at does not exist, and it may not be delayed either.
    const Outcome outcome = check_case("delayed-unknown-port");
    EXPECT_EQ(problems(outcome.report), (std::vector<std::pair<ErrorCode, std::string>>{
                                            {ErrorCode::PORT_UNKNOWN, "/connections/1/from"},
                                            {ErrorCode::GRAPH_INVALID, "/connections/1/delay"},
                                        }))
        << outcome.report.to_text();
}

TEST(Graph, OptionalOutputIntoRequiredInputIsGraphInvalid) {
    expect_rejected("optional-output-into-required", ErrorCode::GRAPH_INVALID);
    expect_message("optional-output-into-required", ErrorCode::GRAPH_INVALID,
                   {"a.out -> b.in", "required input", "optional output"});
}

TEST(Graph, RequiredInputUnconnectedIsPortUnconnected) {
    expect_rejected("required-unconnected", ErrorCode::PORT_UNCONNECTED);
    const Outcome outcome = check_case("required-unconnected");
    const auto* unconnected = find(outcome.report, ErrorCode::PORT_UNCONNECTED);
    ASSERT_NE(unconnected, nullptr);
    EXPECT_EQ(unconnected->step, "b");
    EXPECT_NE(unconnected->message.find("b.in"), std::string::npos) << unconnected->message;
}

TEST(Graph, WorkflowOutputUnconnectedIsPortUnconnected) {
    expect_rejected("output-unconnected", ErrorCode::PORT_UNCONNECTED);
    const Outcome outcome = check_case("output-unconnected");
    const auto* unconnected = find(outcome.report, ErrorCode::PORT_UNCONNECTED);
    ASSERT_NE(unconnected, nullptr);
    EXPECT_NE(unconnected->message.find("outputs.extra"), std::string::npos)
        << unconnected->message;
}

TEST(Graph, SeveralProblemsAreReportedAndBuildRefusesWithTheFirst) {
    // A fan-in at connection 1, then an unconnected workflow output: the report holds both, in
    // that order, and build_graph() throws the first of them as it is reported.
    const Outcome outcome = check_case("fan-in-and-output-unconnected");
    ASSERT_EQ(outcome.report.diagnostics.size(), 2u) << outcome.report.to_text();
    const praenora::Diagnostic& first = outcome.report.diagnostics[0];
    EXPECT_EQ(first.code, ErrorCode::GRAPH_INVALID);
    EXPECT_EQ(first.location.pointer, "/connections/1/to");
    EXPECT_EQ(outcome.report.diagnostics[1].code, ErrorCode::PORT_UNCONNECTED);
    ASSERT_TRUE(outcome.build_threw);
    EXPECT_EQ(outcome.build_code, first.code);
    EXPECT_EQ(outcome.build_message, first.message);
    EXPECT_EQ(outcome.build_location.file, first.location.file);
    EXPECT_EQ(outcome.build_location.line, first.location.line);
    EXPECT_EQ(outcome.build_location.column, first.location.column);
    EXPECT_EQ(outcome.build_location.pointer, first.location.pointer);
}

TEST(Graph, DelayGreaterThanOneRejected) {
    expect_rejected("delay-two", ErrorCode::GRAPH_INVALID);
    const Outcome outcome = check_case("delay-two");
    const auto* invalid = find(outcome.report, ErrorCode::GRAPH_INVALID);
    ASSERT_NE(invalid, nullptr);
    EXPECT_EQ(invalid->location.pointer, "/connections/1/delay");
}
