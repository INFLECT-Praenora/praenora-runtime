// sim-core-module: a module that uses the simulation core service praenora.sim-core@0
// (include/praenora/sdk/sim_core.h), which its manifest requires, end to end through the runtime
// and a service provider (the fixture provider test-sim-core in the tests).
//
// create() gets the service's table from the host API. initialize() asks the service to describe
// itself and fails when its document does not name the service. Each invoke() simulates the model
// of parameter `model` ({"kind", "id"?, "text"?}; by default the composite test.decay) for a
// duration of 10 with an interval of 1 (with the engine of parameter `engine` and the observables
// of parameter `observables`, when they are given), and writes the service's result document to
// output out as it is. The request names the model's kind and id; the model's `text`, empty when
// the parameter has none, is the model of the call.
// A call of the service that fails fails the module call with the service's status, a message
// that quotes the service's, and its error document as details.cause.
#include <praenora/sdk/module.hpp>
#include <praenora/sdk/sim_core.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace sdk = praenora::sdk;

using nlohmann::json;

// A sink that appends what it receives to a string.
struct Collected {
    std::string text;
    praenora_sink sink{this, &Collected::write};

    Collected() = default;
    Collected(const Collected&) = delete;
    Collected& operator=(const Collected&) = delete;

    static praenora_status PRAENORA_CALL write(void* context, const char* data,
                                               std::size_t size) noexcept {
        if (context == nullptr || (data == nullptr && size != 0)) {
            return PRAENORA_STATUS_INVALID_ARGUMENT;
        }
        try {
            static_cast<Collected*>(context)->text.append(data == nullptr ? "" : data, size);
            return PRAENORA_STATUS_OK;
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
    }
};

praenora_bytes bytes(const std::string& text) { return praenora_bytes{text.data(), text.size()}; }

json parse(std::string_view text, const char* what) {
    try {
        return json::parse(text.begin(), text.end());
    } catch (const json::exception& e) {
        throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                         std::string("sim-core-module: ") + what + " is not JSON: " + e.what());
    }
}

// Fails the module call with the status of a failed service call, its message and its error
// document.
[[noreturn]] void service_failed(const char* call, praenora_status status, const Collected& error) {
    const json cause = json::parse(error.text, nullptr, false);
    std::string message = std::string("sim-core-module: ") + call + " failed";
    if (cause.is_object() && cause.contains("message") && cause.at("message").is_string()) {
        message += ": " + cause.at("message").get<std::string>();
    }
    throw sdk::Error(status, message,
                     json{{"cause", cause.is_discarded() ? json(error.text) : cause}}.dump());
}

class SimCoreModule final : public sdk::Module {
public:
    explicit SimCoreModule(const sdk::CreateContext& context) : host_(context.host) {
        const json parameters =
            parse(context.create_json, "the create document").value("parameters", json::object());
        json model = parameters.value("model", json{{"kind", "composite"}, {"id", "test.decay"}});
        if (model.contains("text")) {
            text_ = model.at("text").get<std::string>();
            model.erase("text");
        }
        request_ = {{"model", std::move(model)}, {"duration", 10}, {"interval", 1}};
        if (parameters.contains("engine")) {
            request_["engine"] = parameters.at("engine");
        }
        if (parameters.contains("observables")) {
            request_["observables"] = parameters.at("observables");
        }

        // The table, once; tables live until the process ends.
        service_ = static_cast<const praenora_sim_core_v0*>(
            host_.service(PRAENORA_SIM_CORE_SERVICE, PRAENORA_SIM_CORE_SERVICE_MAJOR));
        if (service_ == nullptr || service_->header.abi_major != PRAENORA_SIM_CORE_SERVICE_MAJOR ||
            service_->header.reserved != 0u ||
            service_->header.struct_size < PRAENORA_SIM_CORE_V0_BASE_SIZE) {
            throw sdk::Error(PRAENORA_STATUS_UNSUPPORTED,
                             "sim-core-module: the runtime serves no usable "
                             "praenora.sim-core@0");
        }
    }

    void initialize(const sdk::InitializeContext&) override {
        Collected description;
        const praenora_status status = service_->describe(service_->context, &description.sink);
        if (status != PRAENORA_STATUS_OK) {
            throw sdk::Error(status, "sim-core-module: describe failed");
        }
        const json document = json::parse(description.text, nullptr, false);
        if (!document.is_object() ||
            document.value("service", std::string()) != "praenora.sim-core") {
            throw sdk::Error(PRAENORA_STATUS_UNSUPPORTED,
                             "sim-core-module: describe does not name praenora.sim-core");
        }
    }

    std::string invoke(std::string_view invocation_json) override {
        // The invocation names no input this module reads, but it must be a document.
        static_cast<void>(parse(invocation_json, "the invocation document"));
        const std::string request = request_.dump();
        Collected result, error;
        const praenora_status status =
            service_->simulate(service_->context, host_.api(), bytes(request), bytes(text_),
                               &result.sink, &error.sink);
        if (status != PRAENORA_STATUS_OK) {
            service_failed("simulate", status, error);
        }
        json document;
        document["outputs"]["out"]["data"] = parse(result.text, "the simulation's result");
        return document.dump();
    }

private:
    const sdk::Host& host_;
    const praenora_sim_core_v0* service_ = nullptr;
    json request_;
    std::string text_;
};

} // namespace

PRAENORA_SDK_DEFINE_MODULE(SimCoreModule)
