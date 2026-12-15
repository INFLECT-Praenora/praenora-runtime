// test-sim-core: the reference provider of the simulation core service praenora.sim-core@0.0
// (include/praenora/sdk/sim_core.h; normative: docs/specs/sim-core-service.md) for tests. It needs
// no engine: it implements every rule of the service for a toy model, so that the service checks
// (tests/contract/sim_core_service_checks.hpp) and modules that use the service can run without
// one.
//
// It offers the kinds "sbml" and "composite" and two engines, "test-exact" (the default) and
// "test-alternate", both of which apply to both kinds and compute the same values. Every
// structural refusal comes from the checks that all providers share
// (src/providers/common/sim_core_request.hpp), and every error document is written by it.
//
// An "sbml" model's text is checked (not empty, UTF-8, no NUL byte, the shared rules of the text:
// a document, without a document type declaration) and otherwise not interpreted:
// each requested observable, "y" when the request names none, has the values of the toy decay
//     y(t) = y0 * exp(-k * t)
// with k and y0 the request's parameters "k" and "y0" (0.1 and 10 when it leaves them out; other
// parameters are accepted and ignored). An observable named "time" is ignored: results.time is the
// grid. A "composite" model is "test.decay", the same decay with the observable "y" only, or
// "test.blowup", whose observable "y" is 1 / (1 - i) at the point of index i, so that the point of
// index 1 is the pole: its value is not finite and is written null. An observable that a composite
// lacks has no values (null); another composite id is DATA_INVALID with details.engine_error. The
// time grid has the request's n = max(2, round(duration / interval) + 1) points
// (Request::points), t_i = i * duration / (n - 1), the last one exactly the duration.
//
// The verification: ran (some observable has values), finite, admissible (an entry for each
// observable that has values and that bounds names; a value outside the bounds, or one that is not
// finite, is outside), cross_engine for an sbml model with another engine ({"engine",
// "max_rel_diff": 0, "within_tolerance": true, "compared": the observables with values}), the one
// note of a cross-engine check that does not apply (a composite's, whatever the engines; otherwise
// that of a cross engine equal to the engine, the request's engine or the default) and passed.
// reproduces_card is always null.
//
// The rule for engines that cannot share a process (docs/specs/sim-core-service.md): the first
// engine that runs an sbml model holds the process, and a later sbml request for the other engine
// is INVALID_STATE with details.reason "engine-clash"; a cross engine is not recorded, and a
// composite is not guarded. The record is one per process, behind a mutex.
//
// Each simulation logs a debug message through the calling instance's host; start() logs
// "test-sim-core started" to the provider's logger. C++17 with nlohmann/json. No exception leaves
// a function of the provider.
#include "provider_fixture.h"
#include "sim_core_request.hpp"

#include <praenora/sdk/sim_core.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using nlohmann::json;
namespace sim_core = praenora::detail::sim_core;

constexpr const char* kService = PRAENORA_SIM_CORE_SERVICE;
constexpr const char* kExact = "test-exact";
constexpr const char* kAlternate = "test-alternate";
constexpr const char* kDecay = "test.decay";
constexpr const char* kBlowup = "test.blowup";
constexpr const char* kSbml = "sbml";
constexpr const char* kComposite = "composite";
constexpr double kDefaultDuration = 3600.0;
constexpr double kDefaultInterval = 60.0;
constexpr double kDefaultRate = 0.1;
constexpr double kDefaultStart = 10.0;

// ---------------------------------------------------------------------------------------------
// Failures and the documents that report them.

// A failed call: its status, message and details, as the shared checks give them for a refusal.
using Failure = sim_core::Refusal;

[[noreturn]] void fail(praenora_status code, const std::string& message,
                       json details = json::object()) {
    throw Failure{code, std::string(kService) + ": " + message, std::move(details)};
}

// Canonical JSON (compact, keys sorted), with any text that is not valid UTF-8 replaced by U+FFFD.
std::string dump(const json& document) {
    return document.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool usable(const praenora_sink* sink) noexcept {
    return sink != nullptr && sink->write != nullptr;
}

// Writes `text` to `sink`; a refused write fails the call with the sink's status.
void write_to(praenora_sink* sink, const std::string& text, const char* what) {
    const praenora_status status = sink->write(sink->context, text.data(), text.size());
    if (status != PRAENORA_STATUS_OK) {
        fail(status, std::string("the sink refused ") + what);
    }
}

// The error document of a failure, written when the sink takes it.
void write_error(praenora_sink* error_json, const Failure& failure) noexcept {
    try {
        const std::string text = sim_core::error_document(failure);
        static_cast<void>(error_json->write(error_json->context, text.data(), text.size()));
    } catch (...) {
        // Out of memory: the status alone reports the failure.
    }
}

// Runs `body`, turning what it throws into a status and an error document.
template <class Body> praenora_status guarded(praenora_sink* error_json, Body&& body) noexcept {
    try {
        body();
        return PRAENORA_STATUS_OK;
    } catch (const Failure& failure) {
        write_error(error_json, failure);
        return failure.code;
    } catch (const std::bad_alloc&) {
        write_error(error_json,
                    Failure{PRAENORA_STATUS_RESOURCE_EXHAUSTED,
                            std::string(kService) + ": out of memory", json::object()});
        return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
    } catch (const std::exception& error) {
        write_error(error_json, Failure{PRAENORA_STATUS_INTERNAL,
                                        std::string(kService) + ": " + error.what(),
                                        json::object()});
        return PRAENORA_STATUS_INTERNAL;
    } catch (...) {
        write_error(error_json, Failure{PRAENORA_STATUS_INTERNAL,
                                        std::string(kService) + ": an unknown exception",
                                        json::object()});
        return PRAENORA_STATUS_INTERNAL;
    }
}

// ---------------------------------------------------------------------------------------------
// The host API of the calling instance.

bool host_has(const praenora_host_api* host, std::size_t offset, std::size_t size) noexcept {
    return host != nullptr && host->struct_size >= offset + size;
}

void log_to(const praenora_host_api* host, std::int32_t level, const std::string& message) {
    if (!host_has(host, offsetof(praenora_host_api, log_enabled), sizeof host->log_enabled) ||
        host->log == nullptr || host->log_enabled == nullptr ||
        host->log_enabled(host->context, level) == 0) {
        return;
    }
    host->log(host->context, level, message.data(), message.size());
}

// Whether the host asks the call to stop; false for a host that cannot be polled.
bool cancel_requested(const praenora_host_api* host) noexcept {
    return host_has(host, offsetof(praenora_host_api, cancel_requested),
                    sizeof host->cancel_requested) &&
           host->cancel_requested != nullptr && host->cancel_requested(host->context) != 0;
}

// ---------------------------------------------------------------------------------------------
// The engines, and the one that holds the process for SBML models.

// What describe() lists, sorted by UTF-8 bytes.
json engines_json() { return json::array({kAlternate, kExact}); }
json kinds_json() { return json::array({kComposite, kSbml}); }

bool is_engine(const std::string& name) { return name == kExact || name == kAlternate; }

// The engine that ran the first sbml model of the process, if one did.
std::mutex& engine_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::optional<std::string>& engine_in_use() {
    static std::optional<std::string> engine;
    return engine;
}

// Records `engine` as the one that runs SBML models in this process when none does yet. Returns the
// engine that holds the process when it is another one, nothing otherwise.
std::optional<std::string> claim_sbml_engine(const std::string& engine) {
    const std::lock_guard<std::mutex> lock(engine_mutex());
    std::optional<std::string>& in_use = engine_in_use();
    if (!in_use.has_value()) {
        in_use = engine;
        return std::nullopt;
    }
    if (*in_use == engine) {
        return std::nullopt;
    }
    return *in_use;
}

// ---------------------------------------------------------------------------------------------
// The toy model.

// An observable: its id and its values on the grid, when the model has it.
struct Series {
    std::string name;
    std::optional<std::vector<double>> values;
};

// The grid: `points` time points from 0 to `duration`.
std::vector<double> time_grid(double duration, std::uint64_t points) {
    std::vector<double> grid(static_cast<std::size_t>(points));
    for (std::size_t i = 0; i < grid.size(); ++i) {
        grid[i] = i + 1 == grid.size()
                      ? duration
                      : duration * static_cast<double>(i) / static_cast<double>(grid.size() - 1);
    }
    return grid;
}

std::vector<double> decay(const std::vector<double>& grid, double rate, double start) {
    std::vector<double> values(grid.size());
    for (std::size_t i = 0; i < grid.size(); ++i) {
        values[i] = start * std::exp(-rate * grid[i]);
    }
    return values;
}

// y = 1 / (1 - i) at the point of index i; the point of index 1 is the pole.
std::vector<double> blowup(std::size_t points) {
    std::vector<double> values(points);
    for (std::size_t i = 0; i < points; ++i) {
        values[i] = i == 1 ? std::numeric_limits<double>::infinity()
                           : 1.0 / (1.0 - static_cast<double>(i));
    }
    return values;
}

// A number as JSON, null when it is not finite.
json number_json(double value) { return std::isfinite(value) ? json(value) : json(nullptr); }

json values_json(const std::vector<double>& values) {
    json array = json::array();
    for (const double value : values) {
        array.push_back(number_json(value));
    }
    return array;
}

bool all_finite(const std::vector<double>& values) {
    return std::all_of(values.begin(), values.end(),
                       [](double value) { return std::isfinite(value); });
}

// Whether every value lies within [lower, upper], a null limit being no limit.
bool within(const std::vector<double>& values, const json& bounds) {
    return std::all_of(values.begin(), values.end(), [&bounds](double value) {
        return std::isfinite(value) &&
               (bounds.at(0).is_null() || value >= bounds.at(0).get<double>()) &&
               (bounds.at(1).is_null() || value <= bounds.at(1).get<double>());
    });
}

// ---------------------------------------------------------------------------------------------
// The service's functions.

const std::string& description() {
    static const std::string text =
        dump(json{{"service", kService},
                  {"version",
                   {{"major", PRAENORA_SIM_CORE_SERVICE_MAJOR},
                    {"minor", PRAENORA_SIM_CORE_SERVICE_MINOR}}},
                  {"engine", json::parse(PRAENORA_PROVIDER_ENGINE)},
                  {"model_kinds", kinds_json()},
                  {"engines", engines_json()},
                  {"sbml_engines", engines_json()},
                  {"default_engine", kExact}});
    return text;
}

praenora_status PRAENORA_CALL describe(void*, praenora_sink* out_json) noexcept {
    if (!usable(out_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    try {
        const std::string& text = description();
        return out_json->write(out_json->context, text.data(), text.size());
    } catch (...) {
        return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
    }
}

// What the provider does not offer, in the order the service says: the kind, the engine, the cross
// engine.
void check_offered(const sim_core::Request& request) {
    const json& document = request.document;
    if (request.model.kind != kSbml && request.model.kind != kComposite) {
        fail(PRAENORA_STATUS_UNSUPPORTED,
             "test-sim-core does not offer models of the kind " + request.model.kind,
             {{"reason", "model-kind"}, {"pointer", "/model/kind"}, {"model_kinds", kinds_json()}});
    }
    for (const char* member : {"engine", "cross_engine"}) {
        if (document.contains(member) && !is_engine(document.at(member).get<std::string>())) {
            const std::string engine = document.at(member).get<std::string>();
            fail(PRAENORA_STATUS_UNSUPPORTED, "test-sim-core has no engine " + engine,
                 {{"reason", "engine-not-installed"},
                  {"engine", engine},
                  {"pointer", std::string("/") + member}});
        }
    }
}

// The series of the request's model on `grid`.
std::vector<Series> simulate_model(const sim_core::Request& request,
                                   const std::vector<double>& grid) {
    const json& document = request.document;
    std::vector<std::string> names;
    if (document.contains("observables")) {
        names = document.at("observables").get<std::vector<std::string>>();
        names.erase(std::remove(names.begin(), names.end(), "time"), names.end());
    } else {
        names.push_back("y");
    }
    std::vector<Series> series;
    if (request.model.kind == kSbml) {
        const json parameters =
            document.contains("parameters") ? document.at("parameters") : json::object();
        const double rate = parameters.value("k", kDefaultRate);
        const double start = parameters.value("y0", kDefaultStart);
        const std::vector<double> values = decay(grid, rate, start);
        for (const std::string& name : names) {
            series.push_back({name, values});
        }
        return series;
    }
    const std::string& id = *request.model.id;
    if (id != kDecay && id != kBlowup) {
        fail(PRAENORA_STATUS_DATA_INVALID, "test-sim-core has no composite " + id,
             {{"engine_error", "no composite '" + id + "': the composites are " + kBlowup +
                                   " and " + kDecay}});
    }
    const json parameters =
        document.contains("parameters") ? document.at("parameters") : json::object();
    const std::vector<double> values =
        id == kDecay ? decay(grid, parameters.value("k", kDefaultRate),
                             parameters.value("y0", kDefaultStart))
                     : blowup(grid.size());
    for (const std::string& name : names) {
        series.push_back(
            {name, name == "y" ? std::optional<std::vector<double>>(values) : std::nullopt});
    }
    return series;
}

// The verification of the series, as the request's verify, bounds and cross_engine ask.
json verify(const sim_core::Request& request, const std::vector<Series>& series,
            const std::string& engine) {
    const json& document = request.document;
    const json checks = document.contains("verify")
                            ? document.at("verify")
                            : json::array({"ran", "finite", "admissible"});
    const auto asked = [&checks](const char* name) {
        return std::find(checks.begin(), checks.end(), json(name)) != checks.end();
    };

    bool ran = false;
    bool finite = true;
    std::vector<std::string> compared;
    for (const Series& entry : series) {
        if (entry.values.has_value()) {
            ran = true;
            finite = finite && all_finite(*entry.values);
            compared.push_back(entry.name);
        }
    }
    if (!asked("finite")) {
        finite = true;
    }

    json admissible = nullptr;
    bool all_admissible = true;
    if (asked("admissible")) {
        admissible = json::object();
        if (document.contains("bounds")) {
            for (const Series& entry : series) {
                if (entry.values.has_value() && document.at("bounds").contains(entry.name)) {
                    const bool inside = within(*entry.values, document.at("bounds").at(entry.name));
                    admissible[entry.name] = inside;
                    all_admissible = all_admissible && inside;
                }
            }
        }
    }

    // The cross-engine check: it runs only for an sbml model and another engine.
    json cross = nullptr;
    json notes = json::array();
    bool cross_ok = true;
    if (document.contains("cross_engine")) {
        const std::string other = document.at("cross_engine").get<std::string>();
        std::string problem;
        if (request.model.kind == kComposite) {
            problem = "cross-engine checks apply to SBML models only; a composite runs its own "
                      "engine";
        } else if (other == engine) {
            problem = "cross engine equals primary engine (" + engine +
                      "), so it is not an independent check";
        }
        if (problem.empty()) {
            cross = {{"compared", compared},
                     {"engine", other},
                     {"max_rel_diff", 0.0},
                     {"within_tolerance", true}};
        } else {
            notes.push_back("cross-engine check (" + other + ") could not run: " + problem);
            cross_ok = false;
        }
    }
    return json{{"admissible", admissible},
                {"cross_engine", cross},
                {"finite", finite},
                {"notes", notes},
                {"passed", ran && finite && all_admissible && cross_ok},
                {"ran", ran},
                {"reproduces_card", nullptr}};
}

// The result document of the request.
json simulate_document(const sim_core::Request& request, const std::string& engine) {
    const json& document = request.document;
    const double duration =
        document.contains("duration") ? document.at("duration").get<double>() : kDefaultDuration;
    const double interval =
        document.contains("interval") ? document.at("interval").get<double>() : kDefaultInterval;
    const std::vector<double> grid = time_grid(duration, request.points);
    const std::vector<Series> series = simulate_model(request, grid);

    json results = {{"time", values_json(grid)}};
    for (const Series& entry : series) {
        results[entry.name] = entry.values.has_value() ? values_json(*entry.values) : json(nullptr);
    }
    const json settings = {
        {"cross_engine", document.contains("cross_engine") ? document.at("cross_engine")
                                                           : json(nullptr)},
        {"duration", duration},
        {"engine", engine},
        {"interval", interval},
        {"model_kind", request.model.kind},
        {"observables",
         document.contains("observables") ? document.at("observables") : json(nullptr)},
        {"parameters", document.contains("parameters") ? document.at("parameters")
                                                       : json::object()}};
    return json{{"engine", engine},
                {"results", std::move(results)},
                {"settings", settings},
                {"verification", verify(request, series, engine)}};
}

praenora_status PRAENORA_CALL simulate(void*, const praenora_host_api* host,
                                       praenora_bytes request_json, praenora_bytes model,
                                       praenora_sink* result_json,
                                       praenora_sink* error_json) noexcept {
    if (!usable(error_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    return guarded(error_json, [&] {
        // The arguments, then what every provider checks the same way: sizes, the request, the
        // model's bytes and the size of the grid.
        if (!usable(result_json)) {
            fail(PRAENORA_STATUS_INVALID_ARGUMENT,
                 "simulate: result_json is NULL or has no write function");
        }
        const std::variant<sim_core::Request, sim_core::Refusal> checked =
            sim_core::check_request(request_json, model);
        if (const auto* refusal = std::get_if<sim_core::Refusal>(&checked)) {
            throw Failure(*refusal);
        }
        const sim_core::Request& request = std::get<sim_core::Request>(checked);

        // What the provider does not offer, then cancellation, then the rule for engines.
        check_offered(request);
        const std::string engine = request.document.contains("engine")
                                       ? request.document.at("engine").get<std::string>()
                                       : std::string(kExact);
        if (cancel_requested(host)) {
            fail(PRAENORA_STATUS_CANCELLED, "the call was cancelled");
        }
        if (request.model.kind == kSbml) {
            const std::optional<std::string> in_use = claim_sbml_engine(engine);
            if (in_use.has_value()) {
                fail(PRAENORA_STATUS_INVALID_STATE,
                     "the engine " + *in_use + " runs SBML models in this process, so " + engine +
                         " cannot: run the step in a module host (isolation: process)",
                     {{"reason", "engine-clash"}, {"engine", engine}, {"engine_in_use", *in_use}});
            }
        }

        // The simulation and its result.
        const std::string text = dump(simulate_document(request, engine));
        log_to(host, PRAENORA_LOG_DEBUG,
               "test-sim-core: simulated a model of the kind " + request.model.kind + " with " +
                   engine + ", " + std::to_string(request.points) + " points");
        write_to(result_json, text, "the result");
    });
}

const praenora_sim_core_v0 sim_core_table = {
    {PRAENORA_SIM_CORE_SERVICE_MAJOR, PRAENORA_SIM_CORE_SERVICE_MINOR,
     static_cast<std::uint32_t>(sizeof(praenora_sim_core_v0)), 0u},
    nullptr,
    &describe,
    &simulate,
};

// ---------------------------------------------------------------------------------------------
// The provider.

praenora_status PRAENORA_CALL start(const praenora_provider_host* host, praenora_sink*) noexcept {
    provider_fixture_log(host, PRAENORA_LOG_INFO, "test-sim-core started");
    return PRAENORA_STATUS_OK;
}

const void* PRAENORA_CALL get_service(const char* name, std::size_t name_size,
                                      std::uint32_t major) noexcept {
    if (major == PRAENORA_SIM_CORE_SERVICE_MAJOR &&
        provider_fixture_name_is(name, name_size, PRAENORA_SIM_CORE_SERVICE)) {
        return &sim_core_table;
    }
    return nullptr;
}

const praenora_provider_api_v0 provider_table = {
    {PRAENORA_PROVIDER_ABI_MAJOR, PRAENORA_PROVIDER_ABI_MINOR,
     static_cast<std::uint32_t>(sizeof(praenora_provider_api_v0)), 0u},
    &provider_fixture_describe,
    &start,
    &get_service,
};

} // namespace

const praenora_provider_api_v0* PRAENORA_CALL praenora_provider_get_api(void) {
    return &provider_table;
}
