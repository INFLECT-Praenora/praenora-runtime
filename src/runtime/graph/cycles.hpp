// The cycles of a directed graph of steps, for the diagnostics of an invalid workflow graph
// (graph/graph.hpp).
#ifndef PRAENORA_RUNTIME_GRAPH_CYCLES_HPP
#define PRAENORA_RUNTIME_GRAPH_CYCLES_HPP

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace praenora::detail {

// Steps that all reach one another, and the cycles they form.
struct CycleGroup {
    std::vector<std::string> steps; // sorted
    // Each cycle visits no step twice and starts at its smallest step, which is not repeated at the
    // end: a -> b -> a is {"a", "b"}. Sorted.
    std::vector<std::vector<std::string>> cycles;
    bool complete = true; // false when the group has more cycles than the limit
};

// Every cycle of `edges` (step -> its successors; every step is a key), by group, the groups in
// the order of their smallest steps. Empty when there is no cycle.
//
// The number of cycles can grow exponentially with the number of steps, so at most `limit` are
// returned for each group: the first ones in the group's order. The limit is not shared, so that
// a group with many cycles hides no cycle of another. The time is at most proportional to
// (steps + edges) * (limit + 1), but for logarithmic factors, and nothing recurses, so a long
// chain of steps needs no stack.
std::vector<CycleGroup> find_cycles(const std::map<std::string, std::set<std::string>>& edges,
                                    std::size_t limit);

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_GRAPH_CYCLES_HPP
