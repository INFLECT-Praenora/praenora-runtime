// Cancellation of the calls of praenora.array-store@0 (docs/specs/array-store-service.md, "Host,
// logging and cancellation"): the caller's thread polls the calling instance's host, and only that
// thread; whatever works for the call on another thread is told through a flag.
//
// Internal, C++17 with the module SDK's C headers; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_CANCEL_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_CANCEL_HPP

#include "array_store/failure.hpp"
#include "cancellable_lock.hpp"

#include <praenora/sdk/abi.h>

#include <condition_variable>
#include <mutex>

namespace praenora::detail::array_store {

// How long a call waits between two polls; the service allows at most 100 ms.
using praenora::providers::kPollInterval;

// The host of one call, which may be NULL.
class Poll {
public:
    explicit Poll(const praenora_host_api* host) noexcept : host_(host) {}

    bool requested() const noexcept { return praenora::providers::cancel_requested(host_); }

    // Throws Failure (CANCELLED) when the host asks the call to stop.
    void check() const {
        if (requested()) {
            fail(PRAENORA_STATUS_CANCELLED, "the call was cancelled");
        }
    }

private:
    const praenora_host_api* host_;
};

// Waits until `done()` holds, polling every kPollInterval; returns false when the host asked the
// call to stop first.
template <class Done>
bool wait_or_cancel(std::condition_variable& changed, std::unique_lock<std::mutex>& lock,
                    const Poll& poll, Done&& done) {
    while (!changed.wait_for(lock, kPollInterval, done)) {
        lock.unlock();
        const bool stop = poll.requested();
        lock.lock();
        if (stop) {
            return done();
        }
    }
    return true;
}

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_CANCEL_HPP
