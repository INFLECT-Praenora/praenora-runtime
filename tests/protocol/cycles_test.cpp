// The cycles of a graph of steps (src/runtime/graph/cycles.hpp), on graphs written by hand and
// against a search by brute force.
#include "graph/cycles.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

using praenora::detail::CycleGroup;
using praenora::detail::find_cycles;

namespace {

using Edges = std::map<std::string, std::set<std::string>>;
using Cycles = std::vector<std::vector<std::string>>;

constexpr std::size_t kNoLimit = 1000000;

// Extends `path` by every step that is not on it and sorts after its first one; adds the path to
// `cycles` each time it closes.
void extend(const Edges& edges, std::vector<std::string>& path, Cycles& cycles) {
    const std::string last = path.back();
    for (const std::string& next : edges.at(last)) {
        if (next == path.front()) {
            cycles.push_back(path);
        } else if (next > path.front() && std::find(path.begin(), path.end(), next) == path.end()) {
            path.push_back(next);
            extend(edges, path, cycles);
            path.pop_back();
        }
    }
}

// Every cycle, sorted.
Cycles brute_force(const Edges& edges) {
    Cycles cycles;
    for (const auto& entry : edges) {
        std::vector<std::string> path{entry.first};
        extend(edges, path, cycles);
    }
    std::sort(cycles.begin(), cycles.end());
    return cycles;
}

// The graph of `steps` steps (a, b, ...) that has the edges whose bits are set in `bits`: one bit
// for each ordered pair, a step with itself included if `loops`.
Edges graph_of_bits(int steps, bool loops, unsigned bits) {
    Edges edges;
    for (int from = 0; from < steps; ++from) {
        std::set<std::string>& successors = edges[std::string(1, static_cast<char>('a' + from))];
        for (int to = 0; to < steps; ++to) {
            if (from == to && !loops) {
                continue;
            }
            if ((bits & 1u) != 0) {
                successors.insert(std::string(1, static_cast<char>('a' + to)));
            }
            bits >>= 1u;
        }
    }
    return edges;
}

// `steps` steps, <prefix>0, <prefix>1, ..., each connected to every other one.
void add_complete(Edges& edges, const std::string& prefix, int steps) {
    for (int from = 0; from < steps; ++from) {
        for (int to = 0; to < steps; ++to) {
            if (from != to) {
                edges[prefix + std::to_string(from)].insert(prefix + std::to_string(to));
            }
        }
    }
}

} // namespace

TEST(Graph, NoCyclesWithoutFeedback) {
    EXPECT_TRUE(find_cycles({}, kNoLimit).empty());
    // Two ways from a to d.
    EXPECT_TRUE(
        find_cycles({{"a", {"b", "c"}}, {"b", {"d"}}, {"c", {"d"}}, {"d", {}}}, kNoLimit).empty());
}

TEST(Graph, CyclesAreGroupedAndStartAtTheirSmallestStep) {
    // z leads into the cycle of c and b at c; a and d share no cycle with them.
    const auto groups = find_cycles({{"a", {"a", "d"}},
                                     {"b", {"c"}},
                                     {"c", {"b", "e"}},
                                     {"d", {"a", "b"}},
                                     {"e", {}},
                                     {"z", {"c"}}},
                                    kNoLimit);
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_EQ(groups[0].steps, (std::vector<std::string>{"a", "d"}));
    EXPECT_EQ(groups[0].cycles, (Cycles{{"a"}, {"a", "d"}}));
    EXPECT_TRUE(groups[0].complete);
    EXPECT_EQ(groups[1].steps, (std::vector<std::string>{"b", "c"}));
    EXPECT_EQ(groups[1].cycles, (Cycles{{"b", "c"}}));
    EXPECT_TRUE(groups[1].complete);
}

TEST(Graph, CyclesAreThoseOfABruteForceSearch) {
    struct Graphs {
        int steps;
        bool loops;
        unsigned pairs;
    };
    // Every graph of three steps, and every graph of four without a step that feeds itself.
    for (const Graphs& graphs : {Graphs{3, true, 9}, Graphs{4, false, 12}}) {
        for (unsigned bits = 0; bits < (1u << graphs.pairs); ++bits) {
            const Edges edges = graph_of_bits(graphs.steps, graphs.loops, bits);
            Cycles found;
            for (const CycleGroup& group : find_cycles(edges, kNoLimit)) {
                ASSERT_TRUE(group.complete) << graphs.steps << " steps, bits " << bits;
                ASSERT_FALSE(group.cycles.empty()) << graphs.steps << " steps, bits " << bits;
                ASSERT_TRUE(std::is_sorted(group.cycles.begin(), group.cycles.end()))
                    << graphs.steps << " steps, bits " << bits;
                found.insert(found.end(), group.cycles.begin(), group.cycles.end());
            }
            std::sort(found.begin(), found.end());
            ASSERT_EQ(found, brute_force(edges)) << graphs.steps << " steps, bits " << bits;
        }
    }
}

TEST(Graph, CycleLimitAppliesToEachGroup) {
    // Five steps that all feed one another form 84 cycles, six form 409.
    Edges edges;
    add_complete(edges, "five", 5);
    add_complete(edges, "six", 6);
    edges["x"] = {"y"};
    edges["y"] = {"x"};
    const auto groups = find_cycles(edges, 84);
    ASSERT_EQ(groups.size(), 3u);
    EXPECT_EQ(groups[0].cycles.size(), 84u);
    EXPECT_TRUE(groups[0].complete); // exactly the limit
    EXPECT_EQ(groups[1].cycles.size(), 84u);
    EXPECT_FALSE(groups[1].complete);
    EXPECT_EQ(groups[1].steps.size(), 6u);
    EXPECT_EQ(groups[2].cycles, (Cycles{{"x", "y"}}));
    EXPECT_TRUE(groups[2].complete);

    // The ones returned are the first ones.
    const auto all = find_cycles(edges, kNoLimit);
    ASSERT_EQ(all.size(), 3u);
    ASSERT_EQ(all[1].cycles.size(), 409u);
    EXPECT_TRUE(all[1].complete);
    EXPECT_EQ(groups[1].cycles, Cycles(all[1].cycles.begin(), all[1].cycles.begin() + 84));
}

TEST(Graph, CycleOfManyStepsNeedsNoStack) {
    constexpr int kSteps = 100000;
    Edges edges;
    for (int step = 0; step < kSteps; ++step) {
        edges["s" + std::to_string(step)].insert("s" + std::to_string((step + 1) % kSteps));
    }
    const auto groups = find_cycles(edges, 100);
    ASSERT_EQ(groups.size(), 1u);
    ASSERT_EQ(groups[0].cycles.size(), 1u);
    EXPECT_EQ(groups[0].cycles[0].size(), static_cast<std::size_t>(kSteps));
    EXPECT_EQ(groups[0].cycles[0].front(), "s0");
    EXPECT_EQ(groups[0].cycles[0].back(), "s" + std::to_string(kSteps - 1));
}
