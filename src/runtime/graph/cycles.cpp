#include "graph/cycles.hpp"

#include <algorithm>
#include <utility>

namespace praenora::detail {

namespace {

// Johnson's algorithm ("Finding all the elementary circuits of a directed graph", 1975): every
// cycle through the smallest step of a strongly connected component, then the same for the
// components that are left without that step. Steps are numbered in sorted order, so the order of
// the numbers is that of the step ids.
class CycleSearch {
public:
    CycleSearch(const std::map<std::string, std::set<std::string>>& edges, std::size_t limit)
        : limit_(limit), successors_(edges.size()), inside_(edges.size(), false),
          order_(edges.size(), 0), low_(edges.size(), 0), open_(edges.size(), false),
          blocked_(edges.size(), false), waiting_(edges.size()) {
        std::map<std::string, Node> numbers;
        for (const auto& entry : edges) {
            numbers.emplace(entry.first, names_.size());
            names_.push_back(entry.first);
        }
        for (const auto& [step, successors] : edges) {
            for (const std::string& next : successors) {
                successors_[numbers.at(step)].push_back(numbers.at(next));
            }
        }
    }

    std::vector<CycleGroup> run() {
        std::vector<Node> all;
        for (Node node = 0; node < names_.size(); ++node) {
            all.push_back(node);
        }
        std::vector<CycleGroup> groups;
        for (const Component& component : cyclic_components(all)) {
            groups.push_back(search_group(component));
        }
        return groups;
    }

private:
    using Node = std::size_t;
    using Component = std::vector<Node>; // sorted

    // The cycles of one strongly connected component, from the smallest first step on.
    CycleGroup search_group(const Component& component) {
        CycleGroup group;
        group.steps = named(component);
        std::map<Node, Component> pending; // by smallest step; each one has a cycle through it
        pending.emplace(component.front(), component);
        while (!pending.empty() && group.complete) {
            Component current = std::move(pending.begin()->second);
            pending.erase(pending.begin());
            add_cycles_through_first(current, group);
            current.erase(current.begin());
            for (Component& rest : cyclic_components(current)) {
                const Node first = rest.front();
                pending.emplace(first, std::move(rest));
            }
        }
        return group;
    }

    // The strongly connected components of the graph of `nodes` (sorted) that have a cycle: more
    // than one step, or one with an edge to itself. In the order of their smallest steps. Tarjan's
    // algorithm, with its own stack of calls.
    std::vector<Component> cyclic_components(const std::vector<Node>& nodes) {
        struct Call {
            Node node;
            std::size_t next; // the index of the successor to look at
        };
        std::vector<Component> components;
        std::vector<Call> calls;
        std::vector<Node> open; // visited, and in no component yet
        std::size_t visited = 0;
        const auto enter = [&](Node node) {
            order_[node] = low_[node] = ++visited;
            open_[node] = true;
            open.push_back(node);
            calls.push_back({node, 0});
        };
        for (const Node node : nodes) {
            inside_[node] = true;
            order_[node] = 0; // not visited
        }
        for (const Node start : nodes) {
            if (order_[start] == 0) {
                enter(start);
            }
            while (!calls.empty()) {
                const Node node = calls.back().node;
                if (calls.back().next < successors_[node].size()) {
                    const Node next = successors_[node][calls.back().next++];
                    if (inside_[next] && order_[next] == 0) {
                        enter(next);
                    } else if (inside_[next] && open_[next]) {
                        low_[node] = std::min(low_[node], order_[next]);
                    }
                    continue;
                }
                calls.pop_back();
                if (!calls.empty()) {
                    const Node caller = calls.back().node;
                    low_[caller] = std::min(low_[caller], low_[node]);
                }
                if (low_[node] != order_[node]) {
                    continue;
                }
                // `node` and everything visited after it that is still open are one component.
                const auto first = std::find(open.rbegin(), open.rend(), node).base() - 1;
                Component component(first, open.end());
                open.erase(first, open.end());
                for (const Node member : component) {
                    open_[member] = false;
                }
                std::sort(component.begin(), component.end());
                if (component.size() > 1 || has_edge(node, node)) {
                    components.push_back(std::move(component));
                }
            }
        }
        for (const Node node : nodes) {
            inside_[node] = false;
        }
        std::sort(components.begin(), components.end());
        return components;
    }

    // Adds the cycles through the first step of `component`, all of whose steps are in it, or
    // clears group.complete at the first one beyond the limit. A step is blocked while it is on
    // the path, and after it was left without closing a cycle until a step it leads to is
    // unblocked: no part of the graph that leads nowhere is searched twice for the same cycle.
    void add_cycles_through_first(const Component& component, CycleGroup& group) {
        struct Visit {
            Node node;
            std::size_t next; // the index of the successor to look at
            bool closed;      // whether a cycle was found through it
        };
        for (const Node node : component) {
            inside_[node] = true;
            blocked_[node] = false;
            waiting_[node].clear();
        }
        const Node root = component.front();
        std::vector<Visit> path;
        path.push_back({root, 0, false});
        blocked_[root] = true;
        while (!path.empty()) {
            Visit& visit = path.back();
            if (visit.next < successors_[visit.node].size()) {
                const Node next = successors_[visit.node][visit.next++];
                if (next == root) {
                    if (group.cycles.size() == limit_) {
                        group.complete = false;
                        break;
                    }
                    std::vector<Node> cycle;
                    for (const Visit& step : path) {
                        cycle.push_back(step.node);
                    }
                    group.cycles.push_back(named(cycle));
                    visit.closed = true;
                } else if (inside_[next] && !blocked_[next]) {
                    blocked_[next] = true;
                    path.push_back({next, 0, false});
                }
                continue;
            }
            const Visit left = visit;
            path.pop_back();
            if (left.closed) {
                unblock(left.node);
                if (!path.empty()) {
                    path.back().closed = true;
                }
            } else {
                for (const Node next : successors_[left.node]) {
                    if (inside_[next]) {
                        waiting_[next].insert(left.node);
                    }
                }
            }
        }
        for (const Node node : component) {
            inside_[node] = false;
        }
    }

    // Unblocks `node` and, in turn, the steps that wait for it.
    void unblock(Node node) {
        std::vector<Node> pending{node};
        while (!pending.empty()) {
            const Node current = pending.back();
            pending.pop_back();
            if (blocked_[current]) {
                blocked_[current] = false;
                pending.insert(pending.end(), waiting_[current].begin(), waiting_[current].end());
                waiting_[current].clear();
            }
        }
    }

    bool has_edge(Node from, Node to) const {
        return std::binary_search(successors_[from].begin(), successors_[from].end(), to);
    }

    std::vector<std::string> named(const std::vector<Node>& nodes) const {
        std::vector<std::string> names;
        for (const Node node : nodes) {
            names.push_back(names_[node]);
        }
        return names;
    }

    const std::size_t limit_;
    std::vector<std::string> names_;            // by number
    std::vector<std::vector<Node>> successors_; // sorted
    std::vector<bool> inside_;                  // in the part of the graph being searched
    // Of cyclic_components(): when a step was visited, the earliest open step it reaches, and
    // whether it is open.
    std::vector<std::size_t> order_, low_;
    std::vector<bool> open_;
    // Of add_cycles_through_first(): the steps to unblock when a step is unblocked.
    std::vector<bool> blocked_;
    std::vector<std::set<Node>> waiting_;
};

} // namespace

std::vector<CycleGroup> find_cycles(const std::map<std::string, std::set<std::string>>& edges,
                                    std::size_t limit) {
    return CycleSearch(edges, limit).run();
}

} // namespace praenora::detail
