#include "graph/graph.hpp"

#include "graph/cycles.hpp"

#include <cstddef>
#include <optional>
#include <set>
#include <utility>

namespace praenora::detail {

namespace {

// The most cycles reported for one group of steps that all reach one another. Their number can
// grow exponentially with the number of steps.
constexpr std::size_t kMaxCyclesPerGroup = 100;

// What an endpoint carries: its message type, and whether the port is required (workflow inputs
// and outputs count as required). `known` is false for a port of a step whose capability is
// unknown: nothing else is known about it then.
struct PortInfo {
    std::string type;
    SemVer type_version;
    bool required = true;
    bool known = true;
};

std::string joined(const std::vector<std::string>& items, const char* separator) {
    std::string text;
    for (const std::string& item : items) {
        text += (text.empty() ? "" : separator) + item;
    }
    return text;
}

class GraphAnalysis {
public:
    GraphAnalysis(const WorkflowDef& definition, const Catalog& catalog)
        : definition_(definition), catalog_(catalog),
          who_("workflow " + definition.name + "@" + to_string(definition.version) + ": ") {
        graph_.definition = &definition;
        resolve_capabilities();
        for (std::size_t index = 0; index < definition_.connections.size(); ++index) {
            add_connection(index);
        }
        check_connected();
        if (report_cycles()) {
            return; // the steps have no order
        }
        compute_schedule();
    }

    ValidationReport& report() { return report_; }
    WorkflowGraph& graph() { return graph_; }

private:
    void add(ErrorCode code, std::string message, std::string pointer, std::string step = {}) {
        Diagnostic diagnostic;
        diagnostic.severity = Severity::error;
        diagnostic.code = code;
        diagnostic.message = who_ + std::move(message);
        // Located in the definition's catalog entry: its file, line and column.
        diagnostic.location =
            catalog_.locate("workflow-definition", definition_.name, definition_.version, pointer);
        diagnostic.step = std::move(step);
        report_.add(std::move(diagnostic));
    }

    void resolve_capabilities() {
        for (const auto& [id, step] : definition_.steps) {
            const CapabilityDef* capability =
                catalog_.find_capability(step.capability, step.capability_version);
            if (capability == nullptr) {
                add(ErrorCode::CATALOG_ENTRY_NOT_FOUND,
                    "step '" + id + "' uses unknown capability " + step.capability + "@" +
                        to_string(step.capability_version) +
                        "; its ports and their message types are not checked",
                    "/steps/" + id + "/capability", id);
            }
            capabilities_[id] = capability;
            edges_[id];
        }
    }

    // The port a connection starts (`source`) or ends at; reports PORT_UNKNOWN when there is none.
    // A port of a step whose capability is unknown is taken to exist, and is not `known`.
    std::optional<PortInfo> resolve(const Endpoint& endpoint, bool source,
                                    const std::string& pointer) {
        const std::string text = endpoint.to_string();
        const bool workflow_side = endpoint.kind != Endpoint::Kind::step;
        if (workflow_side) {
            const bool is_input = endpoint.kind == Endpoint::Kind::workflow_input;
            if (is_input != source) {
                add(ErrorCode::PORT_UNKNOWN,
                    source ? "connection source " + text + " is a workflow output"
                           : "connection target " + text + " is a workflow input",
                    pointer);
                return std::nullopt;
            }
            const auto& ports = is_input ? definition_.inputs : definition_.outputs;
            const auto it = ports.find(endpoint.port);
            if (it == ports.end()) {
                add(ErrorCode::PORT_UNKNOWN,
                    std::string("connection ") + (source ? "source " : "target ") + text +
                        " names no declared workflow " + (is_input ? "input" : "output"),
                    pointer);
                return std::nullopt;
            }
            return PortInfo{it->second.type, it->second.type_version, true};
        }
        const auto step = capabilities_.find(endpoint.node);
        if (step == capabilities_.end()) {
            add(ErrorCode::PORT_UNKNOWN,
                std::string("connection ") + (source ? "source " : "target ") + text +
                    " names unknown step '" + endpoint.node + "'",
                pointer);
            return std::nullopt;
        }
        if (step->second == nullptr) {
            PortInfo unknown; // the step's capability is unknown, which is reported already
            unknown.known = false;
            return unknown;
        }
        const CapabilityDef& capability = *step->second;
        const auto& ports = source ? capability.outputs : capability.inputs;
        const auto it = ports.find(endpoint.port);
        if (it == ports.end()) {
            add(ErrorCode::PORT_UNKNOWN,
                std::string("connection ") + (source ? "source " : "target ") + text +
                    ": capability " + capability.id + "@" + to_string(capability.version) +
                    " has no " + (source ? "output" : "input") + " port '" + endpoint.port + "'",
                pointer, endpoint.node);
            return std::nullopt;
        }
        return PortInfo{it->second.type, it->second.type_version, it->second.required};
    }

    bool is_step(const Endpoint& endpoint) const {
        return endpoint.kind == Endpoint::Kind::step && capabilities_.count(endpoint.node) > 0;
    }

    // Whether a connection that starts (`source`) or ends at `endpoint`, of an existing step, names
    // a port of the other direction there: an input to start at, or an output to end at.
    bool is_other_way(const Endpoint& endpoint, bool source) const {
        const CapabilityDef* capability = capabilities_.at(endpoint.node);
        return capability != nullptr &&
               (source ? capability->inputs : capability->outputs).count(endpoint.port) > 0;
    }

    // Whether the steps that `connection` joins count for the cycles, given what resolve() found
    // at its ends. What else is wrong with the connection does not matter, else a cycle would be
    // found only once that is corrected. But one that is written backwards joins the steps in the
    // wrong direction: it names a port of the other direction, and no port in its place.
    bool joins_steps(const ConnectionDef& connection, const std::optional<PortInfo>& source,
                     const std::optional<PortInfo>& target) const {
        if (connection.delay != 0 || !is_step(connection.from) || !is_step(connection.to)) {
            return false;
        }
        const bool port_in_place = (source && source->known) || (target && target->known);
        return port_in_place ||
               !(is_other_way(connection.from, true) || is_other_way(connection.to, false));
    }

    void add_connection(std::size_t index) {
        const ConnectionDef& connection = definition_.connections[index];
        const std::string base = "/connections/" + std::to_string(index);
        const std::string text = connection.from.to_string() + " -> " + connection.to.to_string();
        if (connection.delay < 0 || connection.delay > 1) {
            add(ErrorCode::GRAPH_INVALID,
                "connection " + text + " has delay " + std::to_string(connection.delay) +
                    "; the delay of a connection is 0 or 1",
                base + "/delay");
        }
        const auto source = resolve(connection.from, true, base + "/from");
        const auto target = resolve(connection.to, false, base + "/to");
        if (joins_steps(connection, source, target)) {
            edges_[connection.from.node].insert(connection.to.node);
        }
        if (!target) {
            return;
        }
        const bool to_step = connection.to.kind == Endpoint::Kind::step;
        const bool taken = connected_.count(connection.to.to_string()) > 0;
        if (taken) {
            add(ErrorCode::GRAPH_INVALID,
                "connection " + text + ": " + connection.to.to_string() +
                    " already has an incoming connection (fan-in is not allowed)",
                base + "/to", to_step ? connection.to.node : std::string());
        }
        connected_.insert(connection.to.to_string());
        const bool both_known = source && source->known && target->known;
        if (both_known && source->type != target->type) {
            add(ErrorCode::PORT_TYPE_MISMATCH,
                "connection " + text + " carries " + source->type + "@" +
                    to_string(source->type_version) + " into a port of type " + target->type + "@" +
                    to_string(target->type_version),
                base);
        } else if (both_known && source->type_version != target->type_version) {
            add(ErrorCode::MESSAGE_TYPE_INCOMPATIBLE,
                "connection " + text + " carries " + source->type + "@" +
                    to_string(source->type_version) + " into a port that requires " + target->type +
                    "@" + to_string(target->type_version) +
                    "; both ends of a connection carry the same version of a message type",
                base);
        }
        if (connection.delay > 0) {
            if (!to_step) {
                add(ErrorCode::GRAPH_INVALID,
                    "connection " + text + ": a delayed connection cannot feed a workflow output",
                    base + "/delay");
            } else if (target->known && target->required) {
                add(ErrorCode::GRAPH_INVALID,
                    "connection " + text +
                        ": a delayed connection may feed only an optional "
                        "input, because at tick 0 there is no earlier message",
                    base + "/delay", connection.to.node);
            }
        } else if (both_known && to_step && target->required &&
                   connection.from.kind == Endpoint::Kind::step && !source->required) {
            add(ErrorCode::GRAPH_INVALID,
                "connection " + text + ": a required input is fed by an optional output",
                base + "/from", connection.to.node);
        }
        if (taken || !both_known) {
            return;
        }
        ResolvedConnection resolved{connection.from, connection.to, connection.delay, source->type,
                                    source->type_version};
        if (to_step) {
            graph_.incoming[connection.to.node].emplace(connection.to.port, std::move(resolved));
        } else {
            graph_.outputs.emplace(connection.to.port, std::move(resolved));
        }
    }

    void check_connected() {
        for (const auto& [id, capability] : capabilities_) {
            if (capability == nullptr) {
                continue;
            }
            for (const auto& [port, def] : capability->inputs) {
                if (def.required && connected_.count(id + "." + port) == 0) {
                    add(ErrorCode::PORT_UNCONNECTED,
                        "required input " + id + "." + port + " is not connected", "/steps/" + id,
                        id);
                }
            }
        }
        for (const auto& [name, port] : definition_.outputs) {
            (void)port;
            if (connected_.count("outputs." + name) == 0) {
                add(ErrorCode::PORT_UNCONNECTED,
                    "workflow output outputs." + name + " is not connected", "/outputs/" + name);
            }
        }
    }

    // Reports every cycle of the delay-0 connections between steps, up to kMaxCyclesPerGroup for
    // each group of steps that all reach one another, and says so when a group has more. True when
    // there is a cycle.
    bool report_cycles() {
        const std::vector<CycleGroup> groups = find_cycles(edges_, kMaxCyclesPerGroup);
        for (const CycleGroup& group : groups) {
            for (const std::vector<std::string>& cycle : group.cycles) {
                add(ErrorCode::GRAPH_CYCLE,
                    "the connections with delay 0 form a cycle: " + joined(cycle, " -> ") + " -> " +
                        cycle.front() + " (a feedback connection needs delay 1)",
                    "/connections", cycle.front());
            }
            if (!group.complete) {
                add(ErrorCode::GRAPH_CYCLE,
                    "the connections with delay 0 form more cycles than the " +
                        std::to_string(group.cycles.size()) + " reported between the steps " +
                        joined(group.steps, ", "),
                    "/connections");
            }
        }
        return !groups.empty();
    }

    // Kahn's algorithm over delay-0 connections, always taking the smallest ready step id.
    void compute_schedule() {
        std::map<std::string, int> indegree;
        for (const auto& [step, successors] : edges_) {
            indegree[step];
            for (const auto& next : successors) {
                ++indegree[next];
            }
        }
        std::set<std::string> ready;
        for (const auto& [step, count] : indegree) {
            if (count == 0) {
                ready.insert(step);
            }
        }
        while (!ready.empty()) {
            const std::string step = *ready.begin();
            ready.erase(ready.begin());
            graph_.schedule.push_back(step);
            for (const auto& next : edges_[step]) {
                if (--indegree[next] == 0) {
                    ready.insert(next);
                }
            }
        }
    }

    const WorkflowDef& definition_;
    const Catalog& catalog_;
    const std::string who_;
    ValidationReport report_;
    WorkflowGraph graph_;
    std::map<std::string, const CapabilityDef*> capabilities_;
    std::map<std::string, std::set<std::string>> edges_; // delay-0 step -> step
    std::set<std::string> connected_; // endpoints that have an incoming connection
};

} // namespace

ValidationReport validate_graph(const WorkflowDef& definition, const Catalog& catalog) {
    GraphAnalysis analysis(definition, catalog);
    return std::move(analysis.report());
}

WorkflowGraph build_graph(const WorkflowDef& definition, const Catalog& catalog) {
    GraphAnalysis analysis(definition, catalog);
    if (const Diagnostic* first = analysis.report().first_error()) {
        throw Error(first->code, first->message, first->location);
    }
    return std::move(analysis.graph());
}

} // namespace praenora::detail
