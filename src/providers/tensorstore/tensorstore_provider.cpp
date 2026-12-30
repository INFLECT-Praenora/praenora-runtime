// The tensorstore provider: offers praenora.array-store@0.0 (include/praenora/sdk/array_store.h;
// normative: docs/specs/array-store-service.md) with TensorStore as its engine. This file holds the
// provider interface (src/runtime/provider/provider_abi.h); the service's table is the one that all
// its providers share (src/providers/common/array_store), and tensorstore_engine.cpp holds what
// uses TensorStore. No exception leaves a function of the provider.
#include "provider_abi.h"
#include "tensorstore_engine.hpp"

#include "array_store/failure.hpp"
#include "array_store/service.hpp"

#include <praenora/sdk/array_store.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace {

using praenora::detail::array_store::Failure;
using praenora::detail::array_store::Service;
using praenora::detail::array_store::usable;

// The provider's one service, immutable once it is made: the first call makes it, which is start().
// Never destroyed: a module's thread may be in a call while the process exits.
const Service& service() {
    static const auto* const instance =
        new Service(praenora::tensorstore_provider::capabilities(), PRAENORA_PROVIDER_ENGINE,
                    praenora::tensorstore_provider::make_engine());
    return *instance;
}

const char kDescription[] =
    "{\"name\":\"" PRAENORA_PROVIDER_NAME "\",\"version\":\"" PRAENORA_PROVIDER_VERSION
    "\",\"services\":" PRAENORA_PROVIDER_SERVICES ",\"engine\":" PRAENORA_PROVIDER_ENGINE "}";

praenora_status PRAENORA_CALL provider_describe(praenora_sink* out_json) noexcept {
    if (!usable(out_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    return out_json->write(out_json->context, kDescription, std::strlen(kDescription));
}

// Logs `message` to the provider's own logger.
void log_info(const praenora_provider_host* host, const std::string& message) noexcept {
    if (host == nullptr ||
        host->struct_size <
            offsetof(praenora_provider_host, log_enabled) + sizeof host->log_enabled ||
        host->log == nullptr || host->log_enabled == nullptr ||
        host->log_enabled(host->context, PRAENORA_LOG_INFO) == 0) {
        return;
    }
    host->log(host->context, PRAENORA_LOG_INFO, message.data(), message.size());
}

praenora_status PRAENORA_CALL start(const praenora_provider_host* host,
                                    praenora_sink* error_json) noexcept {
    try {
        service();
        log_info(host, "tensorstore started: " PRAENORA_PROVIDER_ENGINE);
        return PRAENORA_STATUS_OK;
    } catch (...) {
        const Failure failure = praenora::detail::array_store::current_failure();
        if (usable(error_json)) {
            praenora::detail::array_store::write_error(error_json, failure);
        }
        return failure.code;
    }
}

const void* PRAENORA_CALL get_service(const char* name, std::size_t name_size,
                                      std::uint32_t major) noexcept {
    const std::size_t length = std::strlen(PRAENORA_ARRAY_STORE_SERVICE);
    if (major == PRAENORA_ARRAY_STORE_SERVICE_MAJOR && name != nullptr && name_size == length &&
        std::memcmp(name, PRAENORA_ARRAY_STORE_SERVICE, length) == 0) {
        return service().table();
    }
    return nullptr;
}

const praenora_provider_api_v0 provider_table = {
    {PRAENORA_PROVIDER_ABI_MAJOR, PRAENORA_PROVIDER_ABI_MINOR,
     static_cast<std::uint32_t>(sizeof(praenora_provider_api_v0)), 0u},
    &provider_describe,
    &start,
    &get_service,
};

} // namespace

const praenora_provider_api_v0* PRAENORA_CALL praenora_provider_get_api(void) {
    return &provider_table;
}
