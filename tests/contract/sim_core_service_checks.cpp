// The service checks of praenora.sim-core@0 (sim_core_service_checks.hpp). Every check uses only
// the table, the parameter set, the provider's describe() document and the rules of
// docs/specs/sim-core-service.md, so that any provider of the service can be checked with a
// parameter set of its own: no engine is named here, "another engine" is always one that
// describe() lists.
#include "sim_core_service_checks.hpp"

#include "sim_core_request.hpp"

#include "instance/services.hpp"
#include "provider/provider_loader.hpp"
#include "provider/provider_manifest.hpp"

#include <praenora/runtime/error.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace praenora::test {

namespace {

using nlohmann::json;
namespace sim_core = praenora::detail::sim_core;

constexpr const char* kService = PRAENORA_SIM_CORE_SERVICE;

// An Antimony model that passes the rules of the model's text: a kind that a provider may not
// offer is checked with it.
constexpr const char* kAntimonyText = "S1 -> ; k1*S1; S1 = 10; k1 = 0.1";

// The four kinds of model the service knows, sorted.
const std::vector<std::string>& all_kinds() {
    static const std::vector<std::string> kinds = {"antimony", "composite", "curated", "sbml"};
    return kinds;
}

// ---------------------------------------------------------------------------------------------
// Sinks and a host API for the checks.

// A sink that collects what is written to it, or refuses every write with `refusal`.
class TextSink {
public:
    explicit TextSink(praenora_status refusal = PRAENORA_STATUS_OK) : refusal_(refusal) {}
    TextSink(const TextSink&) = delete;
    TextSink& operator=(const TextSink&) = delete;

    praenora_sink* get() noexcept { return &sink_; }
    const std::string& text() const noexcept { return text_; }

private:
    static praenora_status PRAENORA_CALL write(void* context, const char* data,
                                               std::size_t size) noexcept {
        auto* self = static_cast<TextSink*>(context);
        if (self->refusal_ != PRAENORA_STATUS_OK) {
            return self->refusal_;
        }
        if (data == nullptr && size != 0) {
            return PRAENORA_STATUS_INVALID_ARGUMENT;
        }
        try {
            self->text_.append(data == nullptr ? "" : data, size);
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
        return PRAENORA_STATUS_OK;
    }

    praenora_status refusal_;
    std::string text_;
    praenora_sink sink_{this, &TextSink::write};
};

// A host API that records log messages, counts the calls of cancel_requested() and lets a check
// decide what it reports: nonzero from its n-th call on. Thread-safe.
class CheckHost {
public:
    CheckHost() {
        api_.struct_size = static_cast<std::uint32_t>(sizeof(praenora_host_api));
        api_.abi_major = PRAENORA_ABI_MAJOR;
        api_.abi_minor = PRAENORA_ABI_MINOR;
        api_.context = this;
        api_.log = &CheckHost::log;
        api_.log_enabled = &CheckHost::log_enabled;
        api_.cancel_requested = &CheckHost::cancel_requested;
        api_.get_service = &CheckHost::get_service;
    }
    CheckHost(const CheckHost&) = delete;
    CheckHost& operator=(const CheckHost&) = delete;

    const praenora_host_api* api() const noexcept { return &api_; }

    // From the `poll`-th call of cancel_requested() on (1: every call), it reports nonzero; 0:
    // never.
    void cancel_from_poll(int poll) {
        const std::lock_guard<std::mutex> lock(mutex_);
        cancel_from_ = poll;
    }

    int polls() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return polls_;
    }

    std::size_t logged() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return logs_.size();
    }

    // Reports a smaller struct_size, as a host of an older minor version or one that lacks the
    // later callbacks; the callbacks beyond it must not be called.
    void set_struct_size(std::size_t size) { api_.struct_size = static_cast<std::uint32_t>(size); }

private:
    static CheckHost* self(void* context) noexcept { return static_cast<CheckHost*>(context); }

    static void PRAENORA_CALL log(void* context, std::int32_t, const char* message,
                                  std::size_t size) noexcept {
        try {
            const std::lock_guard<std::mutex> lock(self(context)->mutex_);
            self(context)->logs_.emplace_back(message == nullptr ? "" : message,
                                              message == nullptr ? 0 : size);
        } catch (...) {
        }
    }

    static std::int32_t PRAENORA_CALL log_enabled(void*, std::int32_t) noexcept { return 1; }

    static std::int32_t PRAENORA_CALL cancel_requested(void* context) noexcept {
        CheckHost* host = self(context);
        const std::lock_guard<std::mutex> lock(host->mutex_);
        ++host->polls_;
        return host->cancel_from_ > 0 && host->polls_ >= host->cancel_from_ ? 1 : 0;
    }

    static const void* PRAENORA_CALL get_service(void*, const char*, std::size_t,
                                                 std::uint32_t) noexcept {
        return nullptr;
    }

    praenora_host_api api_{};
    mutable std::mutex mutex_;
    std::vector<std::string> logs_;
    int polls_ = 0;
    int cancel_from_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Calls and documents.

using Call = SimCoreResult;

praenora_bytes bytes(std::string_view text) { return praenora_bytes{text.data(), text.size()}; }

Call call_with(const praenora_sim_core_v0* t, std::string_view request, std::string_view model,
               const praenora_host_api* host = nullptr) {
    TextSink result, error;
    Call call;
    call.status =
        t->simulate(t->context, host, bytes(request), bytes(model), result.get(), error.get());
    call.result = result.text();
    call.error = error.text();
    return call;
}

Call call_json(const praenora_sim_core_v0* t, const json& request, std::string_view model,
               const praenora_host_api* host = nullptr) {
    return call_with(t, request.dump(), model, host);
}

std::string shown(const Call& call) {
    return std::string(praenora_status_name(call.status)) + " (" + std::to_string(call.status) +
           "), error '" + call.error + "', result '" + call.result.substr(0, 400) + "'";
}

json parse(const std::string& text) { return json::parse(text, nullptr, false); }

// Whether `text` is the canonical JSON of the document it holds: compact, keys sorted.
bool canonical(const std::string& text) {
    const json document = parse(text);
    return !document.is_discarded() && document.dump() == text;
}

// The details of a failed call's error document, or {} when it has none.
json details_of(const Call& call) {
    const json document = parse(call.error);
    if (!document.is_object() || !document.contains("details") ||
        !document.at("details").is_object()) {
        return json::object();
    }
    return document.at("details");
}

// Expects `call` to have failed with `code`: no result written, and an error document of the
// pmp-error shape, canonical, with details.service and, when given, details.pointer `pointer`.
void expect_failure(const Call& call, praenora_status code,
                    const std::optional<std::string>& pointer = std::nullopt) {
    EXPECT_EQ(call.status, code) << shown(call);
    EXPECT_EQ(call.result, "") << "a failed call wrote a result: " << shown(call);
    EXPECT_TRUE(canonical(call.error)) << "error document '" << call.error << "'";
    const json document = parse(call.error);
    ASSERT_TRUE(document.is_object()) << "error document: '" << call.error << "'";
    EXPECT_EQ(document.value("code", -1), code) << call.error;
    EXPECT_TRUE(document.contains("message") && document.at("message").is_string() &&
                !document.at("message").get<std::string>().empty())
        << call.error;
    ASSERT_TRUE(document.contains("details") && document.at("details").is_object()) << call.error;
    EXPECT_EQ(document.at("details").value("service", ""), kService) << call.error;
    if (pointer.has_value()) {
        EXPECT_EQ(document.at("details").value("pointer", "<none>"), *pointer) << call.error;
    }
}

// Merges the members of `extra` into `base`.
json merged(json base, const json& extra) {
    for (const auto& item : extra.items()) {
        base[item.key()] = item.value();
    }
    return base;
}

std::vector<std::string> strings_of(const json& value) {
    std::vector<std::string> result;
    if (value.is_array()) {
        for (const json& entry : value) {
            if (entry.is_string()) {
                result.push_back(entry.get<std::string>());
            }
        }
    }
    return result;
}

bool contains(const std::vector<std::string>& list, const std::string& name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

// ---------------------------------------------------------------------------------------------
// What describe() says, and what the checks take from it.

struct Description {
    json document;
    std::vector<std::string> kinds, engines;
    std::optional<std::vector<std::string>> sbml_engines;
    std::string default_engine;

    bool offers(const std::string& kind) const { return contains(kinds, kind); }

    // The engines that run models of the kind sbml: sbml_engines, or every engine when the
    // provider cannot say which apply.
    const std::vector<std::string>& sbml_applicable() const {
        return sbml_engines.has_value() ? *sbml_engines : engines;
    }

    // The engine the checks run SBML models with: the default one when it applies, else the first
    // that does.
    std::string first_sbml_engine() const {
        const std::vector<std::string>& applicable = sbml_applicable();
        if (contains(applicable, default_engine) || applicable.empty()) {
            return default_engine;
        }
        return applicable.front();
    }

    // Another engine that runs SBML models, when the provider has one.
    std::optional<std::string> other_sbml_engine() const {
        const std::string first = first_sbml_engine();
        for (const std::string& engine : sbml_applicable()) {
            if (engine != first) {
                return engine;
            }
        }
        return std::nullopt;
    }
};

Description describe_of(const praenora_sim_core_v0* t) {
    TextSink out;
    Description description;
    EXPECT_EQ(t->describe(t->context, out.get()), PRAENORA_STATUS_OK);
    description.document = parse(out.text());
    if (!description.document.is_object()) {
        ADD_FAILURE() << "describe wrote '" << out.text() << "'";
        description.document = json::object();
        return description;
    }
    description.kinds = strings_of(description.document.value("model_kinds", json()));
    description.engines = strings_of(description.document.value("engines", json()));
    const json sbml_engines = description.document.value("sbml_engines", json());
    if (sbml_engines.is_array()) {
        description.sbml_engines = strings_of(sbml_engines);
    }
    description.default_engine = description.document.value("default_engine", "");
    return description;
}

// ---------------------------------------------------------------------------------------------
// Requests and results.

// The grid of the checks: 5 points, 0, 30, 60, 90 and 120.
constexpr double kDuration = 120.0;
constexpr double kInterval = 30.0;
constexpr std::size_t kPoints = 5;

// A request for the parameter set's SBML model on the grid of the checks, reading its
// observables, with the members of `extra` set.
json sbml_request(const SimCoreCase& c, const json& extra = json::object()) {
    json request = {{"model", {{"kind", "sbml"}}},
                    {"duration", kDuration},
                    {"interval", kInterval},
                    {"observables", c.sbml_observables}};
    return merged(std::move(request), extra);
}

bool number(const json& value) { return value.is_number(); }

// Expects `call` to be a successful simulation of `request`: the result document's shape and the
// rules of docs/specs/sim-core-service.md that every provider follows, whatever its engine.
// `points` is the length of the time grid. Returns the result document.
json expect_result(const Call& call, const json& request, std::size_t points) {
    EXPECT_EQ(call.status, PRAENORA_STATUS_OK) << shown(call);
    EXPECT_EQ(call.error, "") << "a successful call wrote an error document";
    EXPECT_TRUE(canonical(call.result)) << "result '" << call.result.substr(0, 400) << "'";
    const json document = parse(call.result);
    if (!document.is_object()) {
        ADD_FAILURE() << "the result is not a JSON object: " << shown(call);
        return json::object();
    }
    for (const char* member : {"engine", "results", "settings", "verification"}) {
        if (!document.contains(member)) {
            ADD_FAILURE() << "the result has no " << member << ": " << shown(call);
            return json::object();
        }
    }
    const json& results = document.at("results");
    const json& settings = document.at("settings");
    const json& verification = document.at("verification");
    if (!document.at("engine").is_string() || !results.is_object() || !settings.is_object() ||
        !verification.is_object()) {
        ADD_FAILURE() << "a member of the result has the wrong type: " << shown(call);
        return document;
    }
    const std::string engine = document.at("engine").get<std::string>();
    EXPECT_FALSE(engine.empty());
    if (request.contains("engine")) {
        EXPECT_EQ(engine, request.at("engine").get<std::string>());
    }

    // The time grid: `points` numbers from 0 to the duration, evenly spaced.
    const double duration = request.value("duration", 3600.0);
    if (!results.contains("time") || !results.at("time").is_array()) {
        ADD_FAILURE() << "results has no array time: " << shown(call);
        return document;
    }
    const json& grid = results.at("time");
    if (points != 0) {
        EXPECT_EQ(grid.size(), points);
    }
    EXPECT_GE(grid.size(), 2u);
    if (!std::all_of(grid.begin(), grid.end(),
                     [](const json& point) { return point.is_number(); })) {
        ADD_FAILURE() << "time holds a value that is not a number: " << shown(call);
        return document;
    }
    const std::size_t count = grid.size();
    if (count >= 2) {
        EXPECT_EQ(grid.front().get<double>(), 0.0);
        EXPECT_NEAR(grid.back().get<double>(), duration, 1e-9 * duration);
        for (std::size_t i = 0; i < count; ++i) {
            EXPECT_NEAR(grid[i].get<double>(),
                        duration * static_cast<double>(i) / static_cast<double>(count - 1),
                        1e-9 * duration)
                << "time point " << i;
        }
    }

    // Every other member of results is an observable: an array as long as time, or null.
    bool ran = false;
    bool all_finite = true;
    for (const auto& item : results.items()) {
        if (item.key() == "time") {
            continue;
        }
        if (item.value().is_null()) {
            continue;
        }
        if (!item.value().is_array()) {
            ADD_FAILURE() << item.key() << " is neither an array nor null: " << shown(call);
            continue;
        }
        EXPECT_EQ(item.value().size(), count) << item.key();
        ran = true;
        for (const json& value : item.value()) {
            EXPECT_TRUE(value.is_null() || number(value)) << item.key();
            all_finite = all_finite && number(value);
        }
    }
    // Without observables in the request, results holds the provider's default observables of the
    // model, which may be none: a provider whose library simulates only what a request names has
    // no default (verification.ran is then false, as above).
    if (request.contains("observables")) {
        for (const std::string& name : strings_of(request.at("observables"))) {
            EXPECT_TRUE(results.contains(name)) << "results has no observable " << name;
        }
    }

    // The settings: what the run used.
    EXPECT_EQ(settings.value("model_kind", ""), request.at("model").at("kind").get<std::string>());
    EXPECT_EQ(settings.value("engine", ""), engine);
    if (!settings.contains("duration") || !settings.at("duration").is_number() ||
        !settings.contains("interval") || !settings.at("interval").is_number()) {
        ADD_FAILURE() << "settings has no duration and interval: " << settings.dump();
        return document;
    }
    EXPECT_DOUBLE_EQ(settings.at("duration").get<double>(), duration);
    EXPECT_DOUBLE_EQ(settings.at("interval").get<double>(), request.value("interval", 60.0));
    EXPECT_EQ(settings.value("observables", json("<none>")),
              request.value("observables", json(nullptr)));
    EXPECT_EQ(settings.value("parameters", json("<none>")),
              request.value("parameters", json::object()));
    EXPECT_EQ(settings.value("cross_engine", json("<none>")),
              request.value("cross_engine", json(nullptr)));

    // The verification: its members, and passed as the rules derive it.
    for (const char* member : {"admissible", "cross_engine", "finite", "notes", "passed", "ran",
                               "reproduces_card"}) {
        EXPECT_TRUE(verification.contains(member)) << "verification has no " << member;
    }
    if (!(verification.contains("ran") && verification.at("ran").is_boolean() &&
          verification.contains("finite") && verification.at("finite").is_boolean() &&
          verification.contains("passed") && verification.at("passed").is_boolean() &&
          verification.contains("notes") && verification.at("notes").is_array() &&
          verification.contains("admissible") && verification.contains("cross_engine") &&
          verification.contains("reproduces_card"))) {
        ADD_FAILURE() << "verification has the wrong shape: " << verification.dump();
        return document;
    }
    EXPECT_EQ(verification.at("ran").get<bool>(), ran);
    const bool asked_finite =
        !request.contains("verify") || contains(strings_of(request.at("verify")), "finite");
    EXPECT_EQ(verification.at("finite").get<bool>(), asked_finite ? all_finite : true);
    const bool asked_admissible =
        !request.contains("verify") || contains(strings_of(request.at("verify")), "admissible");
    bool all_admissible = true;
    const json& admissible = verification.at("admissible");
    if (asked_admissible) {
        if (!admissible.is_object()) {
            ADD_FAILURE() << "admissible is not an object: " << verification.dump();
        } else {
            for (const auto& item : admissible.items()) {
                EXPECT_TRUE(request.contains("bounds") && request.at("bounds").contains(item.key()))
                    << "admissible has an entry for " << item.key()
                    << ", which bounds does not name";
                EXPECT_TRUE(item.value().is_boolean()) << item.key();
                all_admissible = all_admissible && item.value() == true;
            }
            if (request.contains("bounds")) {
                for (const auto& item : request.at("bounds").items()) {
                    if (results.contains(item.key()) && results.at(item.key()).is_array()) {
                        EXPECT_TRUE(admissible.contains(item.key()))
                            << "admissible has no entry for " << item.key();
                    }
                }
            }
        }
    } else {
        EXPECT_TRUE(admissible.is_null()) << "admissible is not null: " << verification.dump();
    }
    const json& cross = verification.at("cross_engine");
    bool cross_ok = true;
    if (request.contains("cross_engine")) {
        const std::string name = request.at("cross_engine").get<std::string>();
        if (cross.is_object()) {
            EXPECT_EQ(cross.value("engine", ""), name);
            EXPECT_TRUE(cross.contains("max_rel_diff") &&
                        (cross.at("max_rel_diff").is_null() || number(cross.at("max_rel_diff"))))
                << cross.dump();
            EXPECT_TRUE(cross.contains("within_tolerance") &&
                        cross.at("within_tolerance").is_boolean())
                << cross.dump();
            EXPECT_TRUE(cross.contains("compared") &&
                        (cross.at("compared").is_null() || cross.at("compared").is_array()))
                << cross.dump();
            cross_ok = cross.value("within_tolerance", false);
        } else {
            // A check that cannot run: no object, passed false, and a note that names the engine.
            EXPECT_TRUE(cross.is_null()) << cross.dump();
            cross_ok = false;
            const std::string prefix = "cross-engine check (" + name + ") could not run: ";
            const std::vector<std::string> notes = strings_of(verification.at("notes"));
            EXPECT_TRUE(std::any_of(notes.begin(), notes.end(), [&](const std::string& note) {
                return note.rfind(prefix, 0) == 0;
            })) << "no note starts with '"
                << prefix << "': " << verification.dump();
        }
    } else {
        EXPECT_TRUE(cross.is_null()) << cross.dump();
    }
    const json& card = verification.at("reproduces_card");
    EXPECT_TRUE(card.is_null() || card.is_object()) << card.dump();
    for (const json& note : verification.at("notes")) {
        EXPECT_TRUE(note.is_string()) << note.dump();
    }
    EXPECT_EQ(verification.at("passed").get<bool>(),
              ran && verification.at("finite").get<bool>() && all_admissible && cross_ok)
        << verification.dump();
    return document;
}

// Expects `call` to be a successful simulation of `request` on the grid of the checks.
json expect_grid_result(const Call& call, const json& request) {
    return expect_result(call, request, kPoints);
}

// The verification object of a result document.
json verification_of(const json& document) {
    return document.value("verification", json::object());
}

// Whether a member named `name` is anywhere in `document`.
bool has_member_anywhere(const json& document, const std::string& name) {
    if (document.is_object()) {
        for (const auto& item : document.items()) {
            if (item.key() == name || has_member_anywhere(item.value(), name)) {
                return true;
            }
        }
    } else if (document.is_array()) {
        for (const json& element : document) {
            if (has_member_anywhere(element, name)) {
                return true;
            }
        }
    }
    return false;
}

// The members of an error document's details that decide what was refused.
const std::vector<const char*>& deciding_members() {
    static const std::vector<const char*> members = {"pointer", "limit", "reason", "problem",
                                                      "offset", "rule"};
    return members;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The loader.

void PrintTo(const SimCoreCase& sim_core_case, std::ostream* out) {
    *out << sim_core_case.name << " (" << sim_core_case.manifest.filename().u8string() << ")";
}

std::string sim_core_case_name(const ::testing::TestParamInfo<SimCoreCase>& info) {
    return info.param.name;
}

const praenora_sim_core_v0* load_sim_core_table(const std::filesystem::path& manifest_path) {
    const detail::ProviderManifest manifest = detail::load_provider_manifest(manifest_path);
    const detail::LoadedProvider& provider = detail::load_provider(
        manifest,
        {detail::ServiceVersion{PRAENORA_SIM_CORE_SERVICE, PRAENORA_SIM_CORE_SERVICE_MAJOR,
                                PRAENORA_SIM_CORE_SERVICE_MINOR}},
        std::nullopt, nullptr);
    return static_cast<const praenora_sim_core_v0*>(
        provider.service(PRAENORA_SIM_CORE_SERVICE, PRAENORA_SIM_CORE_SERVICE_MAJOR));
}

SimCoreResult simulate_request(const praenora_sim_core_v0* table, std::string_view request_json,
                               std::string_view model) {
    return call_with(table, request_json, model);
}

void SimCoreService::SetUp() {
    const SimCoreCase& c = GetParam();
    try {
        table_ = load_sim_core_table(c.manifest);
    } catch (const Error& error) {
        FAIL() << "the provider of " << c.manifest.u8string()
               << " does not load: " << error.what() << " " << error.details_json();
    }
    ASSERT_NE(table_, nullptr) << "the provider offers no praenora.sim-core@0 table";
    ASSERT_FALSE(c.sbml_text.empty()) << "a parameter set needs the text of an SBML model";
    ASSERT_FALSE(c.sbml_observables.empty()) << "a parameter set needs an observable of it";
    const Description description = describe_of(table_);
    ASSERT_TRUE(description.offers("sbml"))
        << "the checks simulate an SBML model, which the provider does not offer: "
        << description.document.dump();
    ASSERT_EQ(description.offers("composite"), c.composite_id.has_value())
        << "the parameter set names a composite exactly when the provider offers the kind: "
        << description.document.dump();
}

// ---------------------------------------------------------------------------------------------
// The table and describe.

TEST_P(SimCoreService, TableHeaderAndFunctions) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    EXPECT_EQ(t->header.abi_major, PRAENORA_SIM_CORE_SERVICE_MAJOR);
    EXPECT_EQ(t->header.reserved, 0u);
    EXPECT_GE(t->header.struct_size, PRAENORA_SIM_CORE_V0_BASE_SIZE);
    EXPECT_TRUE(t->describe != nullptr && t->simulate != nullptr)
        << "every function of the table is required";
    // The minor the table reports is the one the manifest offers.
    std::ifstream manifest_file(c.manifest, std::ios::binary);
    const json manifest = json::parse(manifest_file);
    bool offered = false;
    for (const json& service : manifest.at("services")) {
        if (service.at("name") == kService &&
            service.at("major") == PRAENORA_SIM_CORE_SERVICE_MAJOR) {
            offered = true;
            EXPECT_EQ(service.at("minor"), t->header.abi_minor) << manifest.dump();
        }
    }
    EXPECT_TRUE(offered) << "the manifest offers no praenora.sim-core@0: " << manifest.dump();
}

TEST_P(SimCoreService, DescribeIsStable) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    TextSink out;
    ASSERT_EQ(t->describe(t->context, out.get()), PRAENORA_STATUS_OK);
    EXPECT_TRUE(canonical(out.text())) << out.text();
    const json described = parse(out.text());
    ASSERT_TRUE(described.is_object()) << out.text();
    EXPECT_EQ(described.value("service", ""), kService) << out.text();
    EXPECT_EQ(described.value("version", json()),
              json({{"major", PRAENORA_SIM_CORE_SERVICE_MAJOR}, {"minor", t->header.abi_minor}}))
        << out.text();

    // The engine is the one of the provider's manifest, which the run fingerprint records.
    std::ifstream manifest_file(c.manifest, std::ios::binary);
    const json manifest = json::parse(manifest_file);
    EXPECT_EQ(described.value("engine", json()), manifest.at("engine")) << out.text();

    // The lists: strings, sorted by their UTF-8 bytes, without duplicates.
    const auto expect_list = [&](const json& list, const char* name) {
        ASSERT_TRUE(list.is_array()) << name << " is not an array: " << out.text();
        std::vector<std::string> names;
        for (const json& entry : list) {
            ASSERT_TRUE(entry.is_string() && !entry.get<std::string>().empty())
                << name << " holds " << entry.dump();
            names.push_back(entry.get<std::string>());
        }
        EXPECT_FALSE(names.empty()) << name << " is empty";
        EXPECT_TRUE(std::is_sorted(names.begin(), names.end())) << name << ": " << out.text();
        EXPECT_TRUE(std::adjacent_find(names.begin(), names.end()) == names.end())
            << name << ": " << out.text();
    };
    ASSERT_TRUE(described.contains("model_kinds") && described.contains("engines") &&
                described.contains("sbml_engines") && described.contains("default_engine"))
        << out.text();
    expect_list(described.at("model_kinds"), "model_kinds");
    expect_list(described.at("engines"), "engines");
    const Description d = describe_of(t);
    for (const std::string& kind : d.kinds) {
        EXPECT_TRUE(contains(all_kinds(), kind)) << "model_kinds holds " << kind;
    }
    EXPECT_TRUE(d.offers("sbml"));
    // sbml_engines: null, or a list of engines that is not empty, since the provider offers sbml.
    if (!described.at("sbml_engines").is_null()) {
        expect_list(described.at("sbml_engines"), "sbml_engines");
        for (const std::string& engine : d.sbml_applicable()) {
            EXPECT_TRUE(contains(d.engines, engine))
                << "sbml_engines holds " << engine << ", which engines does not";
        }
    }
    ASSERT_TRUE(described.at("default_engine").is_string()) << out.text();
    EXPECT_TRUE(contains(d.engines, d.default_engine))
        << "default_engine " << d.default_engine << " is not one of engines";

    // Free of side effects: the same bytes every time, from any thread.
    TextSink again;
    ASSERT_EQ(t->describe(t->context, again.get()), PRAENORA_STATUS_OK);
    EXPECT_EQ(again.text(), out.text());
    std::string from_thread;
    std::thread([&] {
        TextSink other;
        if (t->describe(t->context, other.get()) == PRAENORA_STATUS_OK) {
            from_thread = other.text();
        }
    }).join();
    EXPECT_EQ(from_thread, out.text());
}

// ---------------------------------------------------------------------------------------------
// Simulations.

TEST_P(SimCoreService, SimulatesSbmlOnTheGrid) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const Description d = describe_of(t);

    // The grid of the checks, on a host: one poll of cancel_requested(), and a log record.
    const json request = sbml_request(c);
    CheckHost host;
    const Call call = call_json(t, request, c.sbml_text, host.api());
    const json document = expect_grid_result(call, request);
    EXPECT_EQ(host.polls(), 1) << "a call polls cancel_requested() once";
    EXPECT_GE(host.logged(), 1u) << "a call logs the simulation it made";
    EXPECT_EQ(document.value("engine", ""), d.default_engine);
    EXPECT_EQ(document.value("results", json::object()).size(), c.sbml_observables.size() + 1);
    const json verification = verification_of(document);
    EXPECT_EQ(verification.value("ran", false), true) << call.result;
    EXPECT_EQ(verification.value("finite", false), true) << call.result;
    EXPECT_EQ(verification.value("admissible", json()), json::object()) << call.result;
    EXPECT_EQ(verification.value("passed", false), true) << call.result;

    // 150 over 60: round(2.5) is 2, half to even, so 3 points.
    const json three = sbml_request(c, {{"duration", 150.0}, {"interval", 60.0}});
    expect_result(call_json(t, three, c.sbml_text), three, 3);

    // The defaults: 3600 over 60, 61 points, and the model's observables when none is named.
    const json defaults = {{"model", {{"kind", "sbml"}}}};
    expect_result(call_json(t, defaults, c.sbml_text), defaults, 61);

    // An interval equal to the duration: 2 points.
    const json two = sbml_request(c, {{"duration", 60.0}, {"interval", 60.0}});
    expect_result(call_json(t, two, c.sbml_text), two, 2);
}

TEST_P(SimCoreService, SameRequestSameBytes) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const json plain = sbml_request(c);
    const json checked =
        sbml_request(c, {{"verify", {"ran", "finite", "admissible"}},
                         {"bounds", {{c.sbml_observables.front(), {nullptr, nullptr}}}}});
    for (const json& request : {plain, checked}) {
        const Call first = call_json(t, request, c.sbml_text);
        expect_grid_result(first, request);
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(call_json(t, request, c.sbml_text), first) << request.dump();
        }
    }
    // The same error, too.
    const json bad = merged(sbml_request(c), {{"frobnicate", 1}});
    const Call refused = call_json(t, bad, c.sbml_text);
    expect_failure(refused, PRAENORA_STATUS_INVALID_ARGUMENT, "/frobnicate");
    EXPECT_EQ(call_json(t, bad, c.sbml_text), refused);
}

TEST_P(SimCoreService, VerificationFollowsVerifyAndBounds) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const std::string first = c.sbml_observables.front();
    const auto run = [&](const json& extra) {
        const json request = sbml_request(c, extra);
        const Call call = call_json(t, request, c.sbml_text);
        return verification_of(expect_grid_result(call, request));
    };

    // By default: the three checks, no bounds, so admissible is {}.
    json verification = run(json::object());
    EXPECT_EQ(verification.value("admissible", json()), json::object()) << verification.dump();
    EXPECT_TRUE(verification.value("passed", false)) << verification.dump();

    // Bounds without a limit hold; one that no value meets does not.
    verification = run({{"bounds", {{first, {nullptr, nullptr}}}}});
    EXPECT_EQ(verification.value("admissible", json()), json({{first, true}}))
        << verification.dump();
    EXPECT_TRUE(verification.value("passed", false)) << verification.dump();
    verification = run({{"bounds", {{first, {1e300, nullptr}}}}});
    EXPECT_EQ(verification.value("admissible", json()), json({{first, false}}))
        << verification.dump();
    EXPECT_FALSE(verification.value("passed", true)) << verification.dump();

    // A check that is not named is not run: admissible is null, whatever bounds say, and finite is
    // true; a name that is no check is ignored; ran is always run.
    verification = run({{"verify", {"ran"}}, {"bounds", {{first, {1e300, nullptr}}}}});
    EXPECT_TRUE(verification.at("admissible").is_null()) << verification.dump();
    EXPECT_TRUE(verification.value("finite", false)) << verification.dump();
    EXPECT_TRUE(verification.value("ran", false)) << verification.dump();
    EXPECT_TRUE(verification.value("passed", false)) << verification.dump();
    verification = run({{"verify", json::array()}});
    EXPECT_TRUE(verification.at("admissible").is_null()) << verification.dump();
    EXPECT_TRUE(verification.value("ran", false)) << verification.dump();
    verification =
        run({{"verify", {"finite", "no-such-check", "admissible"}}, {"bounds", json::object()}});
    EXPECT_EQ(verification.value("admissible", json()), json::object()) << verification.dump();
    EXPECT_TRUE(verification.value("passed", false)) << verification.dump();
}

// ---------------------------------------------------------------------------------------------
// What every provider refuses the same way.

TEST_P(SimCoreService, RefusesWhatTheChecksRefuse) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    struct Case {
        std::string name, request, model;
        praenora_status code;
    };
    const std::string sbml = R"({"model":{"kind":"sbml"}})";
    const std::string text = c.sbml_text;
    const std::vector<Case> cases = {
        {"UnknownMember", R"({"model":{"kind":"sbml"},"frobnicate":1})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"UnknownKind", R"({"model":{"kind":"mystery"}})", text, PRAENORA_STATUS_INVALID_ARGUMENT},
        {"WrongType", R"({"model":{"kind":"sbml"},"duration":"60"})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"IntervalAboveDuration", R"({"model":{"kind":"sbml"},"duration":10,"interval":20})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"DuplicateObservable", R"({"model":{"kind":"sbml"},"observables":["a","b","a"]})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"NullMember", R"({"model":{"kind":"sbml"},"engine":null})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"NotAnObject", "[]", text, PRAENORA_STATUS_INVALID_ARGUMENT},
        {"NotJson", "{", text, PRAENORA_STATUS_INVALID_ARGUMENT},
        {"NoDoubleHoldsIt", R"({"model":{"kind":"sbml"},"duration":1e999})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"CompositeWithoutId", R"({"model":{"kind":"composite"}})", "",
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"IdForText", R"({"model":{"kind":"sbml","id":"x"}})", text,
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"BytesForAComposite", R"({"model":{"kind":"composite","id":"x"}})", "<sbml/>",
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"BytesForACuratedModel", R"({"model":{"kind":"curated","id":"x"}})", "<sbml/>",
         PRAENORA_STATUS_INVALID_ARGUMENT},
        {"EmptyText", sbml, "", PRAENORA_STATUS_INVALID_ARGUMENT},
        {"NulInText", sbml, std::string("<sbml>\0</sbml>", 14), PRAENORA_STATUS_INVALID_ARGUMENT},
        {"InvalidUtf8", sbml, "<sbml>\xC3\x28</sbml>", PRAENORA_STATUS_INVALID_ARGUMENT},
        // The request is checked before the model's bytes.
        {"RequestBeforeModel", R"({"model":{"kind":"sbml"},"frobnicate":1})", "",
         PRAENORA_STATUS_INVALID_ARGUMENT},
        // The sizes, before anything is parsed: the request, then the model.
        {"RequestTooLarge", std::string(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE + 1, ' '), "",
         PRAENORA_STATUS_RESOURCE_EXHAUSTED},
        {"ModelTooLarge", sbml, std::string(PRAENORA_SIM_CORE_MAX_MODEL_SIZE + 1, 'a'),
         PRAENORA_STATUS_RESOURCE_EXHAUSTED},
        {"RequestBeforeModelSize", std::string(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE + 1, '['),
         std::string(PRAENORA_SIM_CORE_MAX_MODEL_SIZE + 1, 'a'),
         PRAENORA_STATUS_RESOURCE_EXHAUSTED},
    };
    for (const Case& refusal : cases) {
        SCOPED_TRACE(refusal.name);
        // The case is one that the shared checks refuse, with the status the case names.
        const auto checked = sim_core::check_request(bytes(refusal.request), bytes(refusal.model));
        const auto* expected = std::get_if<sim_core::Refusal>(&checked);
        ASSERT_NE(expected, nullptr) << "the shared checks accept the case";
        EXPECT_EQ(expected->code, refusal.code);

        // The provider refuses it with the same status and details, before the engine: the host is
        // not polled.
        CheckHost host;
        const Call call = call_with(t, refusal.request, refusal.model, host.api());
        expect_failure(call, expected->code);
        const json details = details_of(call);
        for (const char* member : deciding_members()) {
            EXPECT_EQ(details.value(member, json("<none>")),
                      expected->details.value(member, json("<none>")))
                << member << ": " << call.error;
        }
        EXPECT_EQ(host.polls(), 0) << "the request reached the engine";
    }
}

TEST_P(SimCoreService, TextThatNamesAFileIsRefused) {
    // The rules of the model's text that every provider shares, so that no engine reads a file or
    // an address that the text names: an sbml text that is not the document (a path or a URI) or
    // that has a document type declaration, and an antimony text that is XML or that imports a
    // file, are DATA_INVALID with details.reason "model" and details.rule, compared with the
    // request checks; they come before the kinds a provider offers (an antimony text too, where
    // the provider offers no antimony) and before the engine: the host is not polled. No file that
    // a text names exists.
    const praenora_sim_core_v0* t = table();
    struct Case {
        std::string kind, text, rule;
    };
    const std::vector<Case> cases = {
        {"sbml", "absent-model.xml", "not_document"},
        {"sbml", "file:///nonexistent-directory/absent-model.xml", "not_document"},
        {"sbml", "\xEF\xBB\xBF\n  absent-model.xml", "not_document"},
        {"sbml", "<!DOCTYPE sbml [<!ENTITY e SYSTEM \"absent-model.xml\">]><sbml>&e;</sbml>",
         "document_type"},
        {"antimony", "import \"absent-model.ant\"\nS1 -> ; k1*S1; S1 = 10; k1 = 0.1", "import"},
        {"antimony", "S1 -> ; k1*S1; S1 = 10; k1 = 0.1 /* a comment left open", "unterminated"},
        {"antimony", "<sbml/>", "xml"},
    };
    for (const Case& refusal : cases) {
        SCOPED_TRACE(refusal.kind + " '" + refusal.text + "'");
        const json request = {{"model", {{"kind", refusal.kind}}}, {"observables", {"S1"}}};
        const auto checked = sim_core::check_request(bytes(request.dump()), bytes(refusal.text));
        const auto* expected = std::get_if<sim_core::Refusal>(&checked);
        ASSERT_NE(expected, nullptr) << "the shared checks accept the case";
        EXPECT_EQ(expected->code, PRAENORA_STATUS_DATA_INVALID);
        EXPECT_EQ(expected->details.value("rule", ""), refusal.rule);

        CheckHost host;
        const Call call = call_json(t, request, refusal.text, host.api());
        expect_failure(call, PRAENORA_STATUS_DATA_INVALID);
        const json details = details_of(call);
        EXPECT_EQ(details.value("reason", ""), "model") << call.error;
        EXPECT_EQ(details.value("rule", ""), refusal.rule) << call.error;
        for (const char* member : deciding_members()) {
            EXPECT_EQ(details.value(member, json("<none>")),
                      expected->details.value(member, json("<none>")))
                << member << ": " << call.error;
        }
        EXPECT_EQ(host.polls(), 0) << "the request reached the engine";
    }
}

TEST_P(SimCoreService, TooManyPointsIsRefused) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    // 2,000,001 points: the size is known.
    {
        CheckHost host;
        const json request = sbml_request(c, {{"duration", 2000000.0}, {"interval", 1.0}});
        const Call call = call_json(t, request, c.sbml_text, host.api());
        expect_failure(call, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
        const json details = details_of(call);
        EXPECT_EQ(details.value("limit", ""), "points") << call.error;
        EXPECT_EQ(details.value("maximum", std::uint64_t{0}), PRAENORA_SIM_CORE_MAX_POINTS)
            << call.error;
        EXPECT_EQ(details.value("size", std::uint64_t{0}), 2000001u) << call.error;
        EXPECT_EQ(host.polls(), 0) << "the request reached the engine";
    }
    // A grid too large to count exactly: no size.
    {
        const json request = sbml_request(c, {{"duration", 1e300}, {"interval", 1.0}});
        const Call call = call_json(t, request, c.sbml_text);
        expect_failure(call, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
        const json details = details_of(call);
        EXPECT_EQ(details.value("limit", ""), "points") << call.error;
        EXPECT_EQ(details.value("maximum", std::uint64_t{0}), PRAENORA_SIM_CORE_MAX_POINTS)
            << call.error;
        EXPECT_FALSE(details.contains("size")) << call.error;
    }
    // The defaults for a left-out member: an interval of 0.0001 over the default 3600 makes
    // 36,000,001 points.
    {
        const json request = {{"model", {{"kind", "sbml"}}}, {"interval", 0.0001}};
        expect_failure(call_json(t, request, c.sbml_text), PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    }
}

TEST_P(SimCoreService, UnknownModelKindForProvider) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const Description d = describe_of(t);
    std::vector<std::string> absent;
    for (const std::string& kind : all_kinds()) {
        if (!d.offers(kind)) {
            absent.push_back(kind);
        }
    }
    if (absent.empty()) {
        GTEST_SKIP() << "the provider offers every kind of model";
    }
    for (const std::string& kind : absent) {
        SCOPED_TRACE(kind);
        const bool is_text = kind == "sbml" || kind == "antimony";
        const json model = is_text ? json({{"kind", kind}}) : json({{"kind", kind}, {"id", "x"}});
        const std::string text = kind == "sbml"       ? c.sbml_text
                                 : kind == "antimony" ? std::string(kAntimonyText)
                                                      : std::string();
        // Valid for the shared checks, refused for what the provider offers, at the kind, with
        // describe's list; the kind comes before the engine.
        for (const json& extra : {json::object(), json({{"engine", "no-such-engine"}})}) {
            CheckHost host;
            const json request = merged({{"model", model}}, extra);
            const Call call = call_json(t, request, text, host.api());
            expect_failure(call, PRAENORA_STATUS_UNSUPPORTED, "/model/kind");
            const json details = details_of(call);
            EXPECT_EQ(details.value("reason", ""), "model-kind") << call.error;
            EXPECT_EQ(details.value("model_kinds", json()), d.document.at("model_kinds"))
                << call.error;
            EXPECT_EQ(host.polls(), 0) << "the request reached the engine";
        }
    }
}

TEST_P(SimCoreService, UnknownEngineIsUnsupported) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const std::string unknown = "no-such-engine";
    ASSERT_FALSE(contains(describe_of(t).engines, unknown));
    // The engine, then the cross engine: each at its pointer, before the engine is called.
    for (const char* member : {"engine", "cross_engine"}) {
        SCOPED_TRACE(member);
        CheckHost host;
        const json request = sbml_request(c, {{member, unknown}});
        const Call call = call_json(t, request, c.sbml_text, host.api());
        expect_failure(call, PRAENORA_STATUS_UNSUPPORTED, std::string("/") + member);
        const json details = details_of(call);
        EXPECT_EQ(details.value("reason", ""), "engine-not-installed") << call.error;
        EXPECT_EQ(details.value("engine", ""), unknown) << call.error;
        EXPECT_EQ(host.polls(), 0) << "the request reached the engine";
    }
    const json both =
        sbml_request(c, {{"engine", unknown}, {"cross_engine", "another-missing-engine"}});
    const Call call = call_json(t, both, c.sbml_text);
    expect_failure(call, PRAENORA_STATUS_UNSUPPORTED, "/engine");
    EXPECT_EQ(details_of(call).value("engine", ""), unknown) << call.error;
}

// ---------------------------------------------------------------------------------------------
// Cross-engine checks that do not run.

TEST_P(SimCoreService, CrossEngineEqualToEngineIsANote) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const std::string engine = describe_of(t).first_sbml_engine();
    const json request = sbml_request(c, {{"engine", engine}, {"cross_engine", engine}});
    const Call call = call_json(t, request, c.sbml_text);
    const json document = expect_grid_result(call, request);
    // Not an error: the first run's values, no cross-engine object, passed false and the note.
    const json verification = verification_of(document);
    EXPECT_TRUE(verification.at("cross_engine").is_null()) << call.result;
    EXPECT_FALSE(verification.value("passed", true)) << call.result;
    EXPECT_EQ(verification.value("notes", json()),
              json::array({"cross-engine check (" + engine +
                           ") could not run: cross engine equals primary engine (" + engine +
                           "), so it is not an independent check"}))
        << call.result;
    EXPECT_EQ(document.at("settings").value("cross_engine", json()), engine) << call.result;
    EXPECT_TRUE(verification.value("ran", false)) << call.result;
}

TEST_P(SimCoreService, CrossEngineWithAnotherEngine) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const Description d = describe_of(t);
    const std::optional<std::string> other = d.other_sbml_engine();
    if (!other.has_value()) {
        GTEST_SKIP() << "the provider has one engine for SBML models";
    }
    // The values are the first engine's; the cross-engine check ran or says why it did not.
    const std::string first = d.first_sbml_engine();
    const json request = sbml_request(c, {{"engine", first}, {"cross_engine", *other}});
    const Call call = call_json(t, request, c.sbml_text);
    const json document = expect_grid_result(call, request);
    EXPECT_EQ(document.value("engine", ""), first);
    // The other engine ran only as the cross engine: it is not in use for the process, so the
    // first one still runs, and the other one as the engine still clashes.
    expect_grid_result(call_json(t, sbml_request(c, {{"engine", first}}), c.sbml_text),
                       sbml_request(c, {{"engine", first}}));
    const Call clash = call_json(t, sbml_request(c, {{"engine", *other}}), c.sbml_text);
    expect_failure(clash, PRAENORA_STATUS_INVALID_STATE);
    EXPECT_EQ(details_of(clash).value("reason", ""), "engine-clash") << clash.error;
}

// ---------------------------------------------------------------------------------------------
// Sinks, host, cancellation.

TEST_P(SimCoreService, NullSinkIsInvalidArgument) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const std::string request = sbml_request(c).dump();
    praenora_sink no_write{nullptr, nullptr};

    // describe's sink.
    EXPECT_EQ(t->describe(t->context, nullptr), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(t->describe(t->context, &no_write), PRAENORA_STATUS_INVALID_ARGUMENT);

    for (praenora_sink* missing : {static_cast<praenora_sink*>(nullptr), &no_write}) {
        SCOPED_TRACE(missing == nullptr ? "NULL sink" : "sink without write");
        {
            // result_json: INVALID_ARGUMENT, with an error document.
            TextSink error;
            EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text), missing,
                                  error.get()),
                      PRAENORA_STATUS_INVALID_ARGUMENT);
            const json document = parse(error.text());
            ASSERT_TRUE(document.is_object()) << "error document '" << error.text() << "'";
            EXPECT_EQ(document.value("code", -1), PRAENORA_STATUS_INVALID_ARGUMENT)
                << error.text();
            EXPECT_EQ(document.value("details", json::object()).value("service", ""), kService)
                << error.text();
        }
        {
            // error_json: INVALID_ARGUMENT, and nothing is written.
            TextSink result;
            EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text),
                                  result.get(), missing),
                      PRAENORA_STATUS_INVALID_ARGUMENT);
            EXPECT_EQ(result.text(), "");
        }
        {
            // Both: INVALID_ARGUMENT.
            EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text), missing,
                                  missing),
                      PRAENORA_STATUS_INVALID_ARGUMENT);
        }
    }

    // Bytes that have a size and no data.
    const praenora_bytes no_data{nullptr, 5};
    {
        TextSink result, error;
        EXPECT_EQ(t->simulate(t->context, nullptr, no_data, bytes(c.sbml_text), result.get(),
                              error.get()),
                  PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(result.text(), "");
        EXPECT_TRUE(canonical(error.text())) << error.text();
    }
    {
        TextSink result, error;
        EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), no_data, result.get(),
                              error.get()),
                  PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(result.text(), "");
        EXPECT_TRUE(canonical(error.text())) << error.text();
    }
    // A request of no bytes is not a JSON object, whatever its data: INVALID_ARGUMENT at "".
    {
        TextSink result, error;
        EXPECT_EQ(t->simulate(t->context, nullptr, praenora_bytes{nullptr, 0},
                              bytes(c.sbml_text), result.get(), error.get()),
                  PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(result.text(), "");
        Call call;
        call.status = PRAENORA_STATUS_INVALID_ARGUMENT;
        call.error = error.text();
        expect_failure(call, PRAENORA_STATUS_INVALID_ARGUMENT, "");
    }
}

TEST_P(SimCoreService, RefusedWritesEndTheCall) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const std::string request = sbml_request(c).dump();
    const praenora_status refusal = PRAENORA_STATUS_IO_ERROR; // what the refusing sinks return
    const praenora_status other = 4242;                       // a status of no code of status.h
    {
        // describe's sink refuses: its status.
        TextSink refusing(other);
        EXPECT_EQ(t->describe(t->context, refusing.get()), other);
    }
    {
        // result_json refuses: the call ends with the sink's status, after an error document of
        // that status.
        TextSink refusing(refusal), error;
        EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text),
                              refusing.get(), error.get()),
                  refusal);
        const json document = parse(error.text());
        ASSERT_TRUE(document.is_object()) << "error document '" << error.text() << "'";
        EXPECT_EQ(document.value("code", -1), refusal) << error.text();
        EXPECT_EQ(document.value("details", json::object()).value("service", ""), kService)
            << error.text();
    }
    {
        // Any status a sink returns ends the call with it.
        TextSink refusing(other), error;
        EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text),
                              refusing.get(), error.get()),
                  other);
    }
    {
        // error_json refuses: a successful call never writes it; a failed call keeps its status.
        TextSink result, refusing(refusal);
        EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text),
                              result.get(), refusing.get()),
                  PRAENORA_STATUS_OK);
        EXPECT_TRUE(canonical(result.text()));
        TextSink other_result, other_refusing(refusal);
        EXPECT_EQ(t->simulate(t->context, nullptr, bytes("[]"), bytes(c.sbml_text),
                              other_result.get(), other_refusing.get()),
                  PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(other_result.text(), "");
    }
    {
        // Both refuse: the status of result_json.
        TextSink result_refusing(other), error_refusing(refusal);
        EXPECT_EQ(t->simulate(t->context, nullptr, bytes(request), bytes(c.sbml_text),
                              result_refusing.get(), error_refusing.get()),
                  other);
    }
}

TEST_P(SimCoreService, NullHostIsAccepted) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const json request = sbml_request(c);
    // A NULL host: no logging and no cancellation; the same bytes as with a host.
    const Call without = call_json(t, request, c.sbml_text, nullptr);
    expect_grid_result(without, request);
    CheckHost host;
    EXPECT_EQ(call_json(t, request, c.sbml_text, host.api()), without);
    // A host whose struct_size ends before a callback: the callbacks beyond it are not called.
    for (const std::size_t size :
         {offsetof(praenora_host_api, log), offsetof(praenora_host_api, cancel_requested)}) {
        SCOPED_TRACE("struct_size " + std::to_string(size));
        CheckHost short_host;
        short_host.cancel_from_poll(1); // a call that polls anyway is cancelled
        short_host.set_struct_size(size);
        EXPECT_EQ(call_json(t, request, c.sbml_text, short_host.api()), without);
        EXPECT_EQ(short_host.polls(), 0);
        if (size <= offsetof(praenora_host_api, log)) {
            EXPECT_EQ(short_host.logged(), 0u);
        }
    }
}

TEST_P(SimCoreService, CancelledBeforeTheRun) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const Description d = describe_of(t);
    const json request = sbml_request(c);
    CheckHost cancelled;
    cancelled.cancel_from_poll(1);
    expect_failure(call_json(t, request, c.sbml_text, cancelled.api()), PRAENORA_STATUS_CANCELLED);
    EXPECT_EQ(cancelled.polls(), 1) << "a call polls cancel_requested() once";

    // A request that a check refuses is refused before the poll.
    CheckHost refused_host;
    refused_host.cancel_from_poll(1);
    expect_failure(
        call_json(t, merged(request, {{"frobnicate", 1}}), c.sbml_text, refused_host.api()),
        PRAENORA_STATUS_INVALID_ARGUMENT, "/frobnicate");
    EXPECT_EQ(refused_host.polls(), 0);

    // Nothing is left behind: a cancelled request records no engine, so the next call runs, and
    // with another engine that applies to SBML models, as the first one in the process.
    const std::optional<std::string> other = d.other_sbml_engine();
    if (other.has_value()) {
        CheckHost other_cancelled;
        other_cancelled.cancel_from_poll(1);
        expect_failure(
            call_json(t, sbml_request(c, {{"engine", *other}}), c.sbml_text,
                      other_cancelled.api()),
            PRAENORA_STATUS_CANCELLED);
    }
    expect_grid_result(call_json(t, request, c.sbml_text), request);
}

// ---------------------------------------------------------------------------------------------
// Engines that cannot share a process.

TEST_P(SimCoreService, AnotherEngineClashes) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const Description d = describe_of(t);
    const std::optional<std::string> other = d.other_sbml_engine();
    if (!other.has_value()) {
        GTEST_SKIP() << "the provider has one engine for SBML models";
    }
    // The first engine that runs an SBML model holds the process, whatever ran before in it (a
    // check never runs another engine first, so this one is the one in use).
    const std::string first = d.first_sbml_engine();
    const json first_request = sbml_request(c, {{"engine", first}});
    expect_grid_result(call_json(t, first_request, c.sbml_text), first_request);

    // A request for another engine is refused, before the engine is called, naming both.
    const json clash_request = sbml_request(c, {{"engine", *other}});
    CheckHost host;
    const Call clash = call_json(t, clash_request, c.sbml_text, host.api());
    expect_failure(clash, PRAENORA_STATUS_INVALID_STATE);
    const json details = details_of(clash);
    EXPECT_EQ(details.value("reason", ""), "engine-clash") << clash.error;
    EXPECT_EQ(details.value("engine", ""), *other) << clash.error;
    EXPECT_EQ(details.value("engine_in_use", ""), first) << clash.error;
    EXPECT_EQ(host.polls(), 1) << "the clash comes after the poll for cancellation";
    // Cancellation comes before the rule.
    CheckHost cancelled;
    cancelled.cancel_from_poll(1);
    expect_failure(call_json(t, clash_request, c.sbml_text, cancelled.api()),
                   PRAENORA_STATUS_CANCELLED);
    // The same error every time, and a refusal records nothing: the first engine still runs.
    EXPECT_EQ(call_json(t, clash_request, c.sbml_text), clash);
    expect_grid_result(call_json(t, first_request, c.sbml_text), first_request);
}

// ---------------------------------------------------------------------------------------------
// Threads and the clock.

TEST_P(SimCoreService, ConcurrentCallsGiveTheSameBytes) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const json request = sbml_request(c);
    const Call expected = call_json(t, request, c.sbml_text);
    expect_grid_result(expected, request);
    constexpr std::size_t kThreads = 2;
    constexpr int kCalls = 20;
    std::vector<std::string> problems(kThreads);
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
            CheckHost host;
            for (int round = 0; round < kCalls; ++round) {
                const Call call = call_json(t, request, c.sbml_text, host.api());
                if (!(call == expected)) {
                    problems[i] = "call " + std::to_string(round) + ": " + shown(call) +
                                  " instead of " + shown(expected);
                    return;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    for (std::size_t i = 0; i < kThreads; ++i) {
        EXPECT_EQ(problems[i], "") << "thread " << i;
    }
}

TEST_P(SimCoreService, ResultHasNoWallClock) {
    const SimCoreCase& c = GetParam();
    const praenora_sim_core_v0* t = table();
    const json request = sbml_request(
        c, {{"verify", {"ran", "finite", "admissible"}},
            {"bounds", {{c.sbml_observables.front(), {nullptr, nullptr}}}}});
    std::vector<json> requests = {request};
    std::vector<std::string> models = {c.sbml_text};
    if (c.composite_id.has_value()) {
        requests.push_back({{"model", {{"kind", "composite"}, {"id", *c.composite_id}}},
                            {"duration", kDuration},
                            {"interval", kInterval}});
        models.push_back("");
    }
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const Call call = call_json(t, requests[i], models[i]);
        ASSERT_EQ(call.status, PRAENORA_STATUS_OK) << shown(call);
        const json document = parse(call.result);
        ASSERT_TRUE(document.is_object()) << call.result;
        EXPECT_FALSE(has_member_anywhere(document, "wall_s"))
            << "the result holds a time measured on a clock: " << call.result.substr(0, 400);
        // Nothing in it differs between two runs.
        EXPECT_EQ(call_json(t, requests[i], models[i]), call);
    }
}

// ---------------------------------------------------------------------------------------------
// Composite models.

TEST_P(SimCoreService, CompositeWhenOffered) {
    const SimCoreCase& c = GetParam();
    if (!c.composite_id.has_value()) {
        GTEST_SKIP() << "the provider does not offer composite models";
    }
    const praenora_sim_core_v0* t = table();
    const json request = {{"model", {{"kind", "composite"}, {"id", *c.composite_id}}},
                          {"duration", kDuration},
                          {"interval", kInterval}};
    CheckHost host;
    const Call call = call_json(t, request, "", host.api());
    const json document = expect_grid_result(call, request);
    EXPECT_EQ(document.at("settings").value("model_kind", ""), "composite") << call.result;
    EXPECT_EQ(host.polls(), 1) << "a call polls cancel_requested() once";
    EXPECT_TRUE(verification_of(document).value("passed", false)) << call.result;
    EXPECT_EQ(call_json(t, request, ""), call);
}

} // namespace praenora::test
