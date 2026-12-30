// The implementation of tensorstore_engine.hpp: the only C++20 of the repository, which the headers
// of TensorStore need.
//
// Every session has a TensorStore context of its own, so that no default of the process is used:
// its limits on threads, no cache, no fsync, and no locks on files, which not every network file
// system offers and which a store does not need, because one writer writes it in a directory of its
// own and nothing changes it afterwards. TensorStore still writes a file under a temporary name and
// renames it, so that a file is there as a whole or not at all.
#include "tensorstore_engine.hpp"

#include "cancellable_lock.hpp"

#include "absl/status/status.h"
#include "absl/strings/escaping.h"
#include "absl/time/time.h"
#include "tensorstore/array.h"
#include "tensorstore/context.h"
#include "tensorstore/data_type.h"
#include "tensorstore/index.h"
#include "tensorstore/index_space/dim_expression.h"
#include "tensorstore/open.h"
#include "tensorstore/open_mode.h"
#include "tensorstore/strided_layout.h"
#include "tensorstore/tensorstore.h"
#include "tensorstore/transaction.h"
#include "tensorstore/util/future.h"
#include "tensorstore/util/result.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace praenora::tensorstore_provider {

namespace as = detail::array_store;
namespace ts = ::tensorstore;
using json = nlohmann::json;

namespace {

// TensorStore's `message` with the paths in it as they are. It quotes them as C does, and a path
// that it was about to walk along has a NUL where a '/' was.
std::string as_written(std::string_view message) {
    std::string text;
    if (!absl::CUnescape(message, &text)) {
        return std::string(message);
    }
    std::replace(text.begin(), text.end(), '\0', '/');
    return text;
}

// Throws what `status` says, unless it is OK. TensorStore attaches the system's error number to the
// failure of a file; without one, a file was read and what it holds is wrong.
void check(const absl::Status& status, const char* file_failed) {
    if (status.ok()) {
        return;
    }
    const std::string text = as_written(status.message());
    if (status.GetPayload("os_error_code")) {
        throw as::EngineFailure{PRAENORA_STATUS_IO_ERROR, file_failed, text};
    }
    switch (status.code()) {
    case absl::StatusCode::kDataLoss:
    case absl::StatusCode::kFailedPrecondition:
        throw as::EngineFailure{PRAENORA_STATUS_DATA_INVALID, "a chunk cannot be decoded", text};
    case absl::StatusCode::kResourceExhausted:
        throw as::EngineFailure{PRAENORA_STATUS_RESOURCE_EXHAUSTED, "out of memory", text};
    default:
        throw as::EngineFailure{PRAENORA_STATUS_INTERNAL, "the engine failed", text};
    }
}

// The path that TensorStore gets, which ends with '/'. It takes a '\' for a '/' on every platform,
// and keeps the suffix of its own temporary files to itself.
std::string engine_path(const std::filesystem::path& directory) {
    const std::u8string text = directory.generic_u8string();
    const std::string path(text.begin(), text.end());
    if (path.find('\\') != std::string::npos ||
        (path + '/').find(".__lock/") != std::string::npos) {
        throw as::EngineFailure{PRAENORA_STATUS_IO_ERROR,
                                "the engine cannot use the path of the store's directory, in "
                                "which a name holds '\\' or ends with '.__lock'",
                                ""};
    }
    return path + '/';
}

std::vector<ts::Index> indices(const as::Extents& extents) {
    return {extents.begin(), extents.end()};
}

class TensorstoreArray final : public as::EngineArray {
public:
    explicit TensorstoreArray(ts::TensorStore<> store) : store_(std::move(store)) {}

    void read(const as::Region& region, const as::TargetView& target,
              const praenora_host_api* host) override {
        // The target and the store live as long as the reading, also when it is given up.
        const ts::SharedArray<void> memory(
            ts::SharedElementPointer<void>(std::shared_ptr<void>(target.data), store_.dtype()),
            ts::StridedLayout<>(indices(region.shape), target.strides));
        const ts::Future<void> done = ts::Read(part(region), memory);
        while (!done.WaitFor(absl::FromChrono(providers::kPollInterval))) {
            if (providers::cancel_requested(host)) {
                throw as::EngineFailure{PRAENORA_STATUS_CANCELLED, "the call was cancelled", ""};
            }
        }
        check(done.status(), "cannot read a chunk");
    }

    void write(const as::Extents& origin, const as::SourceView& source) override {
        // Without a transaction, a write that failed ends at its first failure, while the files of
        // other chunks are still being written: they would come after the store was given up. The
        // commit of a transaction starts when the operations in it ended, which read `source`, and
        // ends when all files did, whether they failed or not.
        const ts::Transaction all(ts::isolated);
        const auto target = part({origin, source.shape}) | all;
        check(target.status(), "cannot use a transaction");
        // Not owned: nothing uses the memory after the commit.
        const ts::SharedArray<const void> memory(
            ts::SharedElementPointer<const void>(
                std::shared_ptr<const void>(std::shared_ptr<const void>(), source.data),
                store_.dtype()),
            ts::StridedLayout<>(indices(source.shape), source.strides));
        absl::Status status = ts::Write(memory, *target).commit_future.status();
        status.Update(all.CommitAsync().status());
        check(status, "cannot write a chunk");
    }

private:
    ts::TensorStore<> part(const as::Region& region) const {
        auto result =
            store_ | ts::AllDims().SizedInterval(indices(region.origin), indices(region.shape));
        check(result.status(), "cannot use a region");
        return *std::move(result);
    }

    ts::TensorStore<> store_;
};

class TensorstoreSession final : public as::EngineSession {
public:
    explicit TensorstoreSession(ts::Context context) : context_(std::move(context)) {}

    std::unique_ptr<as::EngineArray> open(const as::StoredArray& array, Access access) override {
        // assume_metadata: the metadata was read and checked already, and is what is given here.
        const auto opened =
            ts::Open<>(json{{"driver", "zarr3"},
                            {"kvstore",
                             {{"driver", "file"}, {"path", engine_path(array.directory)}}},
                            {"metadata", json::parse(array.metadata)}},
                       context_, ts::OpenMode::open | ts::OpenMode::assume_metadata,
                       access == Access::read ? ts::ReadWriteMode::read
                                              : ts::ReadWriteMode::read_write);
        if (!opened.status().ok()) {
            // Nothing was read, so it is not the store that is wrong.
            throw as::EngineFailure{PRAENORA_STATUS_INTERNAL, "the engine cannot open the array",
                                    as_written(opened.status().message())};
        }
        return std::make_unique<TensorstoreArray>(*opened.result());
    }

private:
    ts::Context context_;
};

class TensorstoreEngine final : public as::Engine {
public:
    std::unique_ptr<as::EngineSession> open_session(unsigned concurrency) const override {
        const auto spec = ts::Context::Spec::FromJson(
            json{{"data_copy_concurrency", {{"limit", concurrency}}},
                 {"file_io_concurrency", {{"limit", concurrency}}},
                 {"file_io_locking", {{"mode", "none"}}},
                 {"file_io_sync", false},
                 {"cache_pool", {{"total_bytes_limit", 0}}}});
        check(spec.status(), "cannot open a session");
        return std::make_unique<TensorstoreSession>(ts::Context(*spec));
    }
};

} // namespace

as::Capabilities capabilities() {
    return {{"blosc", "bytes", "crc32c", "gzip", "sharding_indexed", "transpose", "zstd"},
            {"gzip", "none", "zstd"},
            true};
}

std::unique_ptr<const as::Engine> make_engine() { return std::make_unique<TensorstoreEngine>(); }

} // namespace praenora::tensorstore_provider
