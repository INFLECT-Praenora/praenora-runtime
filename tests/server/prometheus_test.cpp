// The Prometheus text of the control API's GET /metrics (src/server/prometheus.hpp): metric names,
// labels, escaping, the summary's quantiles, and what the encoder leaves out.
#include "prometheus.hpp"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

using praenora::server::prometheus_text;
using praenora::server::RunMetrics;

namespace {

// The metrics document of a run with one step `step` of module `module` and workflow `workflow`,
// in the form of Workflow::metrics_json().
std::string metrics_document(const std::string& step, const std::string& module,
                             const std::string& workflow, int succeeded, int failed, int count,
                             int sum, int min, int max, int last, int ticks, int tick_duration,
                             int uptime) {
    const std::string labels =
        R"("praenora.module":")" + module + R"(","praenora.step":")" + step + R"(")";
    std::string points;
    const std::pair<const char*, int> outcomes[] = {
        {"succeeded", succeeded}, {"failed", failed}, {"timed_out", 0}, {"cancelled", 0}};
    for (const auto& [outcome, value] : outcomes) {
        points += R"({"attributes":{)" + labels + R"(,"praenora.outcome":")" + outcome +
                  R"("},"kind":"counter","name":"praenora.step.invocations","unit":"{invocation}",)"
                  R"("value":)" +
                  std::to_string(value) + "},";
    }
    points += R"({"attributes":{)" + labels +
              R"(},"kind":"summary","name":"praenora.step.invocation.duration","summary":{)"
              R"("count":)" +
              std::to_string(count) + R"(,"last":)" + std::to_string(last) + R"(,"max":)" +
              std::to_string(max) + R"(,"min":)" + std::to_string(min) + R"(,"sum":)" +
              std::to_string(sum) + R"(},"unit":"ns"},)";
    const std::string workflow_label = R"({"praenora.workflow":")" + workflow + R"("})";
    points += R"({"attributes":)" + workflow_label +
              R"(,"kind":"counter","name":"praenora.workflow.ticks","unit":"{tick}","value":)" +
              std::to_string(ticks) + "},";
    // The ticks' durations all alike: `ticks` of `tick_duration` each.
    points += R"({"attributes":)" + workflow_label +
              R"(,"kind":"summary","name":"praenora.workflow.tick.duration","summary":{"count":)" +
              std::to_string(ticks) + R"(,"last":)" + std::to_string(tick_duration) +
              R"(,"max":)" + std::to_string(tick_duration) + R"(,"min":)" +
              std::to_string(tick_duration) + R"(,"sum":)" +
              std::to_string(ticks * tick_duration) + R"(},"unit":"ns"},)";
    points += R"({"attributes":)" + workflow_label +
              R"(,"kind":"gauge","name":"praenora.workflow.uptime","unit":"ns","value":)" +
              std::to_string(uptime) + "}";
    return R"({"metrics":[)" + points + "]}";
}

} // namespace

TEST(Prometheus, TextOfAFixedSnapshot) {
    std::vector<RunMetrics> runs;
    runs.push_back({1, "f1",
                    metrics_document("a", "fx-echo@0.1.0", "test.single@0.1.0", 2, 1, 3, 60, 10, 30,
                                     20, 3, 25, 1000)});
    // A step whose name needs escaping, and no invocation yet: no quantiles.
    runs.push_back(
        {12, "f2", metrics_document(R"(q\"x\\y\n)", "m@1", "w@1", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)});
    const std::string labels1 = R"(praenora_module="fx-echo@0.1.0",praenora_step="a",)"
                                R"(praenora_run_number="1",praenora_run_fingerprint="f1")";
    const std::string labels2 = R"(praenora_module="m@1",praenora_step="q\"x\\y\n",)"
                                R"(praenora_run_number="12",praenora_run_fingerprint="f2")";
    const std::string workflow1 = R"(praenora_workflow="test.single@0.1.0",)"
                                  R"(praenora_run_number="1",praenora_run_fingerprint="f1")";
    const std::string workflow2 = R"(praenora_workflow="w@1",)"
                                  R"(praenora_run_number="12",praenora_run_fingerprint="f2")";
    const std::string expected =
        "# HELP praenora_step_invocations_total The invocations of a step's module, by outcome.\n"
        "# TYPE praenora_step_invocations_total counter\n"
        R"(praenora_step_invocations_total{praenora_module="fx-echo@0.1.0",)"
        R"(praenora_outcome="succeeded",praenora_step="a",praenora_run_number="1",)"
        R"(praenora_run_fingerprint="f1"} 2)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="fx-echo@0.1.0",)"
        R"(praenora_outcome="failed",praenora_step="a",praenora_run_number="1",)"
        R"(praenora_run_fingerprint="f1"} 1)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="fx-echo@0.1.0",)"
        R"(praenora_outcome="timed_out",praenora_step="a",praenora_run_number="1",)"
        R"(praenora_run_fingerprint="f1"} 0)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="fx-echo@0.1.0",)"
        R"(praenora_outcome="cancelled",praenora_step="a",praenora_run_number="1",)"
        R"(praenora_run_fingerprint="f1"} 0)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="m@1",praenora_outcome="succeeded",)"
        R"(praenora_step="q\"x\\y\n",praenora_run_number="12",praenora_run_fingerprint="f2"} 0)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="m@1",praenora_outcome="failed",)"
        R"(praenora_step="q\"x\\y\n",praenora_run_number="12",praenora_run_fingerprint="f2"} 0)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="m@1",praenora_outcome="timed_out",)"
        R"(praenora_step="q\"x\\y\n",praenora_run_number="12",praenora_run_fingerprint="f2"} 0)"
        "\n"
        R"(praenora_step_invocations_total{praenora_module="m@1",praenora_outcome="cancelled",)"
        R"(praenora_step="q\"x\\y\n",praenora_run_number="12",praenora_run_fingerprint="f2"} 0)"
        "\n"
        "# HELP praenora_step_invocation_duration_nanoseconds The durations of a step's "
        "invocations: the minimum (quantile 0), the maximum (quantile 1), their sum and their "
        "count.\n"
        "# TYPE praenora_step_invocation_duration_nanoseconds summary\n"
        "praenora_step_invocation_duration_nanoseconds{" +
        labels1 + R"(,quantile="0"} 10)" + "\n" + "praenora_step_invocation_duration_nanoseconds{" +
        labels1 + R"(,quantile="1"} 30)" + "\n" +
        "praenora_step_invocation_duration_nanoseconds_sum{" + labels1 + "} 60\n" +
        "praenora_step_invocation_duration_nanoseconds_count{" + labels1 + "} 3\n" +
        "praenora_step_invocation_duration_nanoseconds_sum{" + labels2 + "} 0\n" +
        "praenora_step_invocation_duration_nanoseconds_count{" + labels2 + "} 0\n" +
        "# HELP praenora_step_invocation_last_duration_nanoseconds The duration of a step's last "
        "invocation.\n"
        "# TYPE praenora_step_invocation_last_duration_nanoseconds gauge\n"
        "praenora_step_invocation_last_duration_nanoseconds{" +
        labels1 + "} 20\n" + "praenora_step_invocation_last_duration_nanoseconds{" + labels2 +
        "} 0\n" +
        "# HELP praenora_workflow_ticks_total The ticks the run completed.\n"
        "# TYPE praenora_workflow_ticks_total counter\n"
        R"(praenora_workflow_ticks_total{praenora_workflow="test.single@0.1.0",)"
        R"(praenora_run_number="1",praenora_run_fingerprint="f1"} 3)"
        "\n"
        R"(praenora_workflow_ticks_total{praenora_workflow="w@1",praenora_run_number="12",)"
        R"(praenora_run_fingerprint="f2"} 0)"
        "\n"
        "# HELP praenora_workflow_tick_duration_nanoseconds The durations of the run's ticks: the "
        "minimum (quantile 0), the maximum (quantile 1), their sum and their count.\n"
        "# TYPE praenora_workflow_tick_duration_nanoseconds summary\n"
        "praenora_workflow_tick_duration_nanoseconds{" +
        workflow1 + R"(,quantile="0"} 25)" + "\n" + "praenora_workflow_tick_duration_nanoseconds{" +
        workflow1 + R"(,quantile="1"} 25)" + "\n" +
        "praenora_workflow_tick_duration_nanoseconds_sum{" + workflow1 + "} 75\n" +
        "praenora_workflow_tick_duration_nanoseconds_count{" + workflow1 + "} 3\n" +
        "praenora_workflow_tick_duration_nanoseconds_sum{" + workflow2 + "} 0\n" +
        "praenora_workflow_tick_duration_nanoseconds_count{" + workflow2 + "} 0\n" +
        "# HELP praenora_workflow_tick_last_duration_nanoseconds The duration of the run's last "
        "tick.\n"
        "# TYPE praenora_workflow_tick_last_duration_nanoseconds gauge\n"
        "praenora_workflow_tick_last_duration_nanoseconds{" +
        workflow1 + "} 25\n" + "praenora_workflow_tick_last_duration_nanoseconds{" + workflow2 +
        "} 0\n"
        "# HELP praenora_workflow_uptime_nanoseconds The time since the run started, frozen "
        "when it ends.\n"
        "# TYPE praenora_workflow_uptime_nanoseconds gauge\n"
        R"(praenora_workflow_uptime_nanoseconds{praenora_workflow="test.single@0.1.0",)"
        R"(praenora_run_number="1",praenora_run_fingerprint="f1"} 1000)"
        "\n"
        R"(praenora_workflow_uptime_nanoseconds{praenora_workflow="w@1",praenora_run_number="12",)"
        R"(praenora_run_fingerprint="f2"} 0)"
        "\n";
    EXPECT_EQ(prometheus_text(runs), expected);
}

TEST(Prometheus, NoRunsIsEmpty) { EXPECT_EQ(prometheus_text({}), ""); }

TEST(Prometheus, LeavesOutWhatItDoesNotKnow) {
    // A point of another name, a counter without a value, a summary without its fields, label
    // keys with characters that labels cannot hold, and a document that is not JSON.
    const std::vector<RunMetrics> runs = {
        {1, "f",
         R"({"metrics":[{"name":"praenora.other","kind":"gauge","unit":"1","attributes":{},)"
         R"("value":1},)"
         R"({"name":"praenora.workflow.ticks","kind":"counter","unit":"{tick}",)"
         R"("attributes":{"praenora.workflow":"w@1"}},)"
         R"({"name":"praenora.step.invocation.duration","kind":"summary","unit":"ns",)"
         R"("attributes":{"praenora.step":"a"},"summary":{"count":1}},)"
         R"({"name":"praenora.workflow.uptime","kind":"gauge","unit":"ns",)"
         R"("attributes":{"praenora.odd-key/x":"v"},"value":5}]})"},
        {2, "g", "not json"},
    };
    EXPECT_EQ(prometheus_text(runs),
              "# HELP praenora_workflow_uptime_nanoseconds The time since the run started, "
              "frozen when it ends.\n"
              "# TYPE praenora_workflow_uptime_nanoseconds gauge\n"
              R"(praenora_workflow_uptime_nanoseconds{praenora_odd_key_x="v",)"
              R"(praenora_run_number="1",praenora_run_fingerprint="f"} 5)"
              "\n");
}

namespace {

// One point of a metrics document; `attributes` and `body` (`"value":N` or `"summary":{...}`)
// are JSON text.
std::string point(const char* name, const char* kind, const char* unit,
                  const std::string& attributes, const std::string& body) {
    return R"({"attributes":)" + attributes + R"(,"kind":")" + kind + R"(","name":")" + name +
           R"(","unit":")" + unit + R"(",)" + body + "}";
}

} // namespace

TEST(Prometheus, TickDurationSummaryAndLastGauge) {
    const std::string workflow = R"({"praenora.workflow":"w@1"})";
    const std::string document =
        R"({"metrics":[)" +
        point("praenora.workflow.tick.duration", "summary", "ns", workflow,
              R"("summary":{"count":4,"last":30,"max":40,"min":10,"sum":100})") +
        "]}";
    const std::string labels =
        R"(praenora_workflow="w@1",praenora_run_number="5",praenora_run_fingerprint="fp")";
    EXPECT_EQ(
        prometheus_text({{5, "fp", document}}),
        "# HELP praenora_workflow_tick_duration_nanoseconds The durations of the run's ticks: the "
        "minimum (quantile 0), the maximum (quantile 1), their sum and their count.\n"
        "# TYPE praenora_workflow_tick_duration_nanoseconds summary\n"
        "praenora_workflow_tick_duration_nanoseconds{" +
            labels + R"(,quantile="0"} 10)" + "\n" +
            "praenora_workflow_tick_duration_nanoseconds{" + labels + R"(,quantile="1"} 40)" +
            "\n" +
            "praenora_workflow_tick_duration_nanoseconds_sum{" + labels + "} 100\n" +
            "praenora_workflow_tick_duration_nanoseconds_count{" + labels + "} 4\n" +
            "# HELP praenora_workflow_tick_last_duration_nanoseconds The duration of the run's "
            "last tick.\n"
            "# TYPE praenora_workflow_tick_last_duration_nanoseconds gauge\n"
            "praenora_workflow_tick_last_duration_nanoseconds{" +
            labels + "} 30\n");

    // At count 0 the quantiles are left out; the last duration is still there.
    const std::string idle =
        R"({"metrics":[)" +
        point("praenora.workflow.tick.duration", "summary", "ns", workflow,
              R"("summary":{"count":0,"last":0,"max":0,"min":0,"sum":0})") +
        "]}";
    const std::string text = prometheus_text({{5, "fp", idle}});
    EXPECT_EQ(text.find("quantile="), std::string::npos) << text;
    EXPECT_NE(text.find("praenora_workflow_tick_duration_nanoseconds_count{" + labels + "} 0\n"),
              std::string::npos)
        << text;
    EXPECT_NE(text.find("praenora_workflow_tick_last_duration_nanoseconds{" + labels + "} 0\n"),
              std::string::npos)
        << text;

    // The earlier form of the point, a gauge with a value, is no summary and is left out.
    const std::string gauge =
        R"({"metrics":[)" +
        point("praenora.workflow.tick.duration", "gauge", "ns", workflow, R"("value":25)") + "]}";
    EXPECT_EQ(prometheus_text({{5, "fp", gauge}}), "");
}

TEST(Prometheus, NewFamiliesInOrder) {
    const std::string step = R"("praenora.module":"m@1","praenora.step":"a")";
    const auto of_step = [&](const std::string& extra) {
        // The keys sort: praenora.call, .module, .part and .service come before .step.
        return std::string(R"({"praenora.module":"m@1",)") + extra + R"("praenora.step":"a"})";
    };
    const auto of_call = [&](const char* call) {
        return std::string(R"({"praenora.call":")") + call + R"(",)" + step + "}";
    };
    const std::string workflow = R"({"praenora.workflow":"w@1"})";
    const auto of_part = [&](const char* part) {
        return std::string(R"({"praenora.part":")") + part + R"(","praenora.workflow":"w@1"})";
    };
    // The document lists the points in the order of metrics_json(); the text does not follow it.
    std::string points;
    const std::pair<const char*, int> parts[] = {{"prepare", 1},  {"library_wait", 2},
                                                 {"transport", 3}, {"module", 4},
                                                 {"services", 5},  {"check", 6},
                                                 {"validation", 7}};
    for (const auto& [part, value] : parts) {
        points += point("praenora.step.invocation.time", "counter", "ns",
                        of_step(std::string(R"("praenora.part":")") + part + R"(",)"),
                        R"("value":)" + std::to_string(value)) +
                  ",";
    }
    points += point("praenora.step.call.duration", "gauge", "ns", of_call("create"),
                    R"("value":900)") +
              ",";
    points += point("praenora.step.call.duration", "gauge", "ns", of_call("finalize"),
                    R"("value":300)") +
              ",";
    points += point("praenora.step.load.duration", "gauge", "ns", "{" + step + "}",
                    R"("value":700)") +
              ",";
    const std::pair<const char*, std::pair<int, int>> services[] = {
        {"praenora.model-conversion@0", {0, 0}},
        {"praenora.sim-core@0", {2, 40}},
        {"praenora.simulation@0", {3, 90}}};
    for (const auto& [service, used] : services) {
        const std::string attributes = of_step(std::string(R"("praenora.service":")") + service +
                                               R"(",)");
        points += point("praenora.step.service.calls", "counter", "{call}", attributes,
                        R"("value":)" + std::to_string(used.first)) +
                  ",";
        points += point("praenora.step.service.time", "counter", "ns", attributes,
                        R"("value":)" + std::to_string(used.second)) +
                  ",";
    }
    points += point("praenora.workflow.ticks", "counter", "{tick}", workflow, R"("value":3)") + ",";
    points += point("praenora.workflow.tick.duration", "summary", "ns", workflow,
                    R"("summary":{"count":3,"last":70,"max":100,"min":40,"sum":210})") +
              ",";
    points += point("praenora.workflow.uptime", "gauge", "ns", workflow, R"("value":1000)") + ",";
    const std::pair<const char*, int> ticks[] = {
        {"inputs", 20}, {"steps", 100}, {"outputs", 30}, {"other", 50}};
    for (const auto& [part, value] : ticks) {
        points += point("praenora.workflow.tick.time", "counter", "ns", of_part(part),
                        R"("value":)" + std::to_string(value)) +
                  ",";
    }
    points += point("praenora.workflow.start.duration", "gauge", "ns", workflow,
                    R"("value":2000)") +
              ",";
    points += point("praenora.workflow.teardown.duration", "gauge", "ns", workflow,
                    R"("value":4000)");
    const std::string document = R"({"metrics":[)" + points + "]}";

    const std::string run = R"(,praenora_run_number="3",praenora_run_fingerprint="fp")";
    // The labels sort as the attributes do: praenora_call, _module, _part and _service, _step.
    const auto step_labels = [&](const std::string& between_module_and_step) {
        return std::string(R"(praenora_module="m@1",)") + between_module_and_step +
               R"(praenora_step="a")" + run;
    };
    const auto call_labels = [&](const char* call) {
        return std::string(R"(praenora_call=")") + call + R"(",)" + step_labels("");
    };
    const auto part_labels = [&](const char* part) {
        return std::string(R"(praenora_part=")") + part + R"(",praenora_workflow="w@1")" + run;
    };
    const std::string workflow_labels = R"(praenora_workflow="w@1")" + run;
    std::string expected =
        "# HELP praenora_workflow_ticks_total The ticks the run completed.\n"
        "# TYPE praenora_workflow_ticks_total counter\n"
        "praenora_workflow_ticks_total{" +
        workflow_labels + "} 3\n" +
        "# HELP praenora_workflow_tick_duration_nanoseconds The durations of the run's ticks: the "
        "minimum (quantile 0), the maximum (quantile 1), their sum and their count.\n"
        "# TYPE praenora_workflow_tick_duration_nanoseconds summary\n"
        "praenora_workflow_tick_duration_nanoseconds{" +
        workflow_labels + R"(,quantile="0"} 40)" + "\n" +
        "praenora_workflow_tick_duration_nanoseconds{" + workflow_labels + R"(,quantile="1"} 100)" +
        "\n" + "praenora_workflow_tick_duration_nanoseconds_sum{" + workflow_labels + "} 210\n" +
        "praenora_workflow_tick_duration_nanoseconds_count{" + workflow_labels + "} 3\n" +
        "# HELP praenora_workflow_tick_last_duration_nanoseconds The duration of the run's last "
        "tick.\n"
        "# TYPE praenora_workflow_tick_last_duration_nanoseconds gauge\n"
        "praenora_workflow_tick_last_duration_nanoseconds{" +
        workflow_labels + "} 70\n" +
        "# HELP praenora_workflow_uptime_nanoseconds The time since the run started, frozen when "
        "it ends.\n"
        "# TYPE praenora_workflow_uptime_nanoseconds gauge\n"
        "praenora_workflow_uptime_nanoseconds{" +
        workflow_labels + "} 1000\n" +
        "# HELP praenora_step_invocation_time_nanoseconds_total Where the time of a step's "
        "invocations went, by part.\n"
        "# TYPE praenora_step_invocation_time_nanoseconds_total counter\n";
    for (const auto& [part, value] : parts) {
        expected += "praenora_step_invocation_time_nanoseconds_total{" +
                    step_labels(std::string(R"(praenora_part=")") + part + R"(",)") + "} " +
                    std::to_string(value) + "\n";
    }
    expected +=
        "# HELP praenora_step_call_duration_nanoseconds The duration of a step's create, "
        "initialize, finalize or destroy call, for each call made.\n"
        "# TYPE praenora_step_call_duration_nanoseconds gauge\n"
        "praenora_step_call_duration_nanoseconds{" +
        call_labels("create") + "} 900\n" + "praenora_step_call_duration_nanoseconds{" +
        call_labels("finalize") + "} 300\n" +
        "# HELP praenora_step_load_duration_nanoseconds The time taken to load a step's module.\n"
        "# TYPE praenora_step_load_duration_nanoseconds gauge\n"
        "praenora_step_load_duration_nanoseconds{" +
        step_labels("") + "} 700\n" +
        "# HELP praenora_step_service_calls_total The calls a step made through a service's "
        "functions.\n"
        "# TYPE praenora_step_service_calls_total counter\n"
        "praenora_step_service_calls_total{" +
        step_labels(R"(praenora_service="praenora.model-conversion@0",)") + "} 0\n" +
        "praenora_step_service_calls_total{" +
        step_labels(R"(praenora_service="praenora.sim-core@0",)") + "} 2\n" +
        "praenora_step_service_calls_total{" +
        step_labels(R"(praenora_service="praenora.simulation@0",)") + "} 3\n" +
        "# HELP praenora_step_service_time_nanoseconds_total The time of the calls a step made "
        "through a service's functions.\n"
        "# TYPE praenora_step_service_time_nanoseconds_total counter\n"
        "praenora_step_service_time_nanoseconds_total{" +
        step_labels(R"(praenora_service="praenora.model-conversion@0",)") + "} 0\n" +
        "praenora_step_service_time_nanoseconds_total{" +
        step_labels(R"(praenora_service="praenora.sim-core@0",)") + "} 40\n" +
        "praenora_step_service_time_nanoseconds_total{" +
        step_labels(R"(praenora_service="praenora.simulation@0",)") + "} 90\n" +
        "# HELP praenora_workflow_tick_time_nanoseconds_total Where the time of the run's ticks "
        "went, by part.\n"
        "# TYPE praenora_workflow_tick_time_nanoseconds_total counter\n";
    for (const auto& [part, value] : ticks) {
        expected += "praenora_workflow_tick_time_nanoseconds_total{" + part_labels(part) + "} " +
                    std::to_string(value) + "\n";
    }
    expected +=
        "# HELP praenora_workflow_start_duration_nanoseconds The time the run took to start.\n"
        "# TYPE praenora_workflow_start_duration_nanoseconds gauge\n"
        "praenora_workflow_start_duration_nanoseconds{" +
        workflow_labels + "} 2000\n" +
        "# HELP praenora_workflow_teardown_duration_nanoseconds The time the run took to tear "
        "down.\n"
        "# TYPE praenora_workflow_teardown_duration_nanoseconds gauge\n"
        "praenora_workflow_teardown_duration_nanoseconds{" +
        workflow_labels + "} 4000\n";
    EXPECT_EQ(prometheus_text({{3, "fp", document}}), expected);
}
