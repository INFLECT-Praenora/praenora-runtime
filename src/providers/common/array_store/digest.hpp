// The directory digest of a store (docs/specs/python-service.md#the-directory-digest): one value
// for the names and the bytes of all its files, computed with several threads, and cancellable.
//
// Internal, C++17 with the module SDK's C headers and the runtime's SHA-256; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_DIGEST_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_DIGEST_HPP

#include "array_store/cancel.hpp"

#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>

namespace praenora::detail::array_store {

// The threads that the calls of one session may use for digests, at any moment together.
class Slots {
public:
    explicit Slots(unsigned count) : free_(count) {}
    Slots(const Slots&) = delete;
    Slots& operator=(const Slots&) = delete;

    // Takes from 1 to `most` threads, waiting until one is free. Throws Failure (CANCELLED).
    unsigned take(unsigned most, const Poll& poll);
    void give(unsigned count) noexcept;

private:
    std::mutex mutex_;
    std::condition_variable freed_;
    unsigned free_;
};

// 64 lowercase hexadecimal digits: the SHA-256 of the lines "<SHA-256 of the file>  <path>\n" of
// the regular files below `directory` but those below a directory named __pycache__, each path
// relative to it, with '/' and in UTF-8, the lines sorted by the bytes of the path. Throws
// Failure: DATA_INVALID (reason "link") when the directory holds a symbolic link or anything else
// that is neither a directory nor a regular file, IO_ERROR when something cannot be read,
// CANCELLED. Of several failures it reports the same one every time.
std::string store_digest(const std::filesystem::path& directory, Slots& slots, const Poll& poll);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_DIGEST_HPP
