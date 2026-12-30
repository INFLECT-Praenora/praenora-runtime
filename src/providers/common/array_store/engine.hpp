// What a provider of praenora.array-store@0 implements: an engine that reads and writes regions of
// arrays whose metadata was checked. The service around it (service.hpp) does everything that
// does not depend on the engine.
//
// Internal, C++17 with the module SDK's C headers and the standard library only, so that an
// implementation may include an engine's headers whatever else those bring; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_ENGINE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_ENGINE_HPP

#include "array_store/shape.hpp"
#include "array_store/view.hpp"

#include <praenora/sdk/abi.h>
#include <praenora/sdk/array_store.h>
#include <praenora/sdk/status.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace praenora::detail::array_store {

// How an engine's functions fail: what they throw. `message` says in the provider's words what
// failed, and names no path. `text` is the engine's own, in which paths stand as they are, without
// quoting's escapes: the service takes the directories out of them. The codes are DATA_INVALID (a
// chunk cannot be decoded), IO_ERROR, RESOURCE_EXHAUSTED, CANCELLED and INTERNAL. Any other
// exception is taken for a failure of the engine too: std::bad_alloc for RESOURCE_EXHAUSTED,
// std::filesystem::filesystem_error for IO_ERROR, the rest for INTERNAL.
struct EngineFailure {
    praenora_status code;
    std::string message;
    std::string text;
};

// An array in the directory of a store, whose zarr.json is there and was checked.
struct StoredArray {
    // Absolute, without '.', '..' or separators that follow each other.
    std::filesystem::path directory;
    // The metadata as JSON text, with every member that shapes the data and nothing else
    // (ArrayMetadata::engine). The engine takes it as it is and does not read the file.
    std::string metadata;
    std::uint32_t dtype = 0;
    Extents shape;
    Extents chunks;   // what is decoded as a whole
    Extents files;    // what one file holds: a chunk, or a shard
    std::string fill; // the bytes of one element
};

// Memory that an engine fills, as SourceView is memory that it reads: the first element of a part of
// a buffer, which `data` keeps alive as a whole, and the strides, in bytes, of every axis.
struct TargetView {
    std::shared_ptr<char> data;
    std::vector<std::int64_t> strides;
};

class EngineArray {
public:
    EngineArray() = default;
    EngineArray(const EngineArray&) = delete;
    EngineArray& operator=(const EngineArray&) = delete;
    virtual ~EngineArray() = default;

    // Reads the elements of `region`, which has some, into `target`. Called with whole chunks or
    // parts of them, at most kMaxPieceBytes of elements or one chunk, in at most kMaxPieceFiles
    // files, one call after the other.
    //
    // Polls `host` on the caller's thread, at least every 100 ms, with
    // praenora::providers::cancel_requested() (cancellable_lock.hpp), which knows a host that is
    // NULL or older than the callback, and gives up with CANCELLED at once, without waiting for
    // work in progress. After that, as after any failure, the array is destroyed at once and its
    // session perhaps soon after: work that is left keeps what it needs of them alive, `target`
    // too.
    virtual void read(const Region& region, const TargetView& target,
                      const praenora_host_api* host) = 0;

    // Writes the elements of `source`, which has some, to the region of its shape at `origin`.
    //
    // When it returns, the files are written and closed. When it throws, some may be missing; but
    // either way nothing of the call is running any more, no file is open, and nothing reads the
    // memory of `source`. Called with whole files or parts of them, at most kMaxPieceBytes of
    // elements in at most kMaxPieceFiles files, one call after the other. What the files hold in
    // the end depends on the elements only, not on the pieces in which they came nor their order.
    virtual void write(const Extents& origin, const SourceView& source) = 0;
};

// How much one call of an EngineArray gets at most, and so how much is written between two polls of
// the host, and how much of a read may go on when it was cancelled. (No file that is written holds
// more: its chunk or shard has at most 128 MiB of elements.)
constexpr std::uint64_t kMaxPieceBytes = PRAENORA_ARRAY_STORE_MAX_WRITE_CHUNK_SIZE;
constexpr std::uint64_t kMaxPieceFiles = 256;

// The engine's resources for one session, shared by the arrays that it opened, which keep what they
// need of them. Used by several threads at once.
class EngineSession {
public:
    EngineSession() = default;
    EngineSession(const EngineSession&) = delete;
    EngineSession& operator=(const EngineSession&) = delete;
    virtual ~EngineSession() = default;

    // Opens an array to read it, from several threads at once, or to write it.
    enum class Access { read, write };
    virtual std::unique_ptr<EngineArray> open(const StoredArray& array, Access access) = 0;
};

class Engine {
public:
    Engine() = default;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    virtual ~Engine() = default;

    // Opens the resources of one session, which uses at most `concurrency` threads for decoding
    // and encoding and as many for files. Called from several threads at once.
    virtual std::unique_ptr<EngineSession> open_session(unsigned concurrency) const = 0;
};

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_ENGINE_HPP
