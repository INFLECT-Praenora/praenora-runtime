#include "array_store/digest.hpp"

#include "array_store/names.hpp"
#include "core/sha256.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <fstream>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace praenora::detail::array_store {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kBlockSize = std::size_t{1} << 20;

struct File {
    std::string name; // relative to the store
    fs::path path;
    std::string digest;
};

[[noreturn]] void unreadable(const std::string& name, const std::string& why) {
    fail(PRAENORA_STATUS_IO_ERROR, "cannot read '" + name + "' of the store: " + why);
}

// Adds the regular files below `directory` to `files`. The entries of a directory are taken in the
// order of their names, so that of several wrong ones it is always the same that is reported.
void collect(const fs::path& directory, const std::string& prefix, std::vector<File>& files,
             const Poll& poll) {
    std::vector<std::pair<std::string, fs::directory_entry>> entries;
    std::error_code ec;
    fs::directory_iterator it(directory, ec);
    for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) {
        poll.check();
        std::optional<std::string> name = file_name(it->path());
        if (!name) {
            unreadable(prefix + "?", "its name is not valid Unicode");
        }
        entries.emplace_back(*std::move(name), *it);
    }
    if (ec) {
        unreadable(prefix.empty() ? "." : prefix.substr(0, prefix.size() - 1), ec.message());
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [base, entry] : entries) {
        poll.check();
        const std::string name = prefix + base;
        const fs::file_status status = entry.symlink_status(ec);
        if (ec) {
            unreadable(name, ec.message());
        }
        if (fs::is_directory(status)) {
            if (base != "__pycache__") {
                collect(entry.path(), name + "/", files, poll);
            }
        } else if (fs::is_regular_file(status)) {
            files.push_back({name, entry.path(), {}});
        } else {
            fail(PRAENORA_STATUS_DATA_INVALID,
                 "'" + name + "' of the store is " +
                     (fs::is_symlink(status) ? "a symbolic link" : "no regular file") +
                     ", for which a digest cannot vouch",
                 {{"reason", "link"}});
        }
    }
}

// Writes the digest of a file to it, unless `wanted()` ends first.
template <class Wanted> void hash(File& file, std::vector<char>& block, Wanted&& wanted) {
    std::ifstream in(file.path, std::ios::binary);
    if (!in) {
        unreadable(file.name, "it cannot be opened");
    }
    Sha256 digest;
    while (wanted()) {
        in.read(block.data(), static_cast<std::streamsize>(block.size()));
        digest.update(block.data(), static_cast<std::size_t>(in.gcount()));
        if (in.eof()) {
            file.digest = digest.finish_hex();
            return;
        }
        if (!in) {
            unreadable(file.name, "reading it failed");
        }
    }
}

// Hashes the files with threads of its own while the calling thread polls the host. The threads
// take the files in their order, and one that fails ends the work on those after it only: the
// failure that is reported is that of the first file that has one.
class Hashing {
public:
    explicit Hashing(std::vector<File>& files) : files_(files), failed_(files.size()) {}
    Hashing(const Hashing&) = delete;
    Hashing& operator=(const Hashing&) = delete;
    ~Hashing() {
        stop_ = true;
        for (std::thread& thread : threads_) {
            thread.join();
        }
    }

    void run(unsigned threads, const Poll& poll) {
        threads_.reserve(threads);
        while (threads_.size() < threads) {
            try {
                threads_.emplace_back([this] { work(); });
            } catch (const std::system_error&) {
                if (threads_.empty()) {
                    fail(PRAENORA_STATUS_RESOURCE_EXHAUSTED, "no thread can be started");
                }
                break; // those that started do the work
            }
        }
        std::unique_lock<std::mutex> lock(mutex_);
        const bool finished =
            wait_or_cancel(changed_, lock, poll, [this] { return ended_ == threads_.size(); });
        if (failure_) {
            std::rethrow_exception(failure_);
        }
        if (!finished) {
            fail(PRAENORA_STATUS_CANCELLED, "the call was cancelled");
        }
    }

private:
    // Whether the digest of the file number `i` is still needed.
    bool wanted(std::size_t i) const noexcept { return i < failed_ && !stop_; }

    void work() noexcept {
        std::size_t i = 0;
        std::exception_ptr failure;
        try {
            std::vector<char> block(kBlockSize);
            while (wanted(i = next_++)) {
                hash(files_[i], block, [&] { return wanted(i); });
            }
        } catch (...) {
            failure = std::current_exception();
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        if (failure && (!failure_ || i < failed_)) {
            failure_ = failure;
            failed_ = i;
        }
        ++ended_;
        changed_.notify_all();
    }

    std::vector<File>& files_;
    std::atomic<std::size_t> next_{0};
    std::atomic<std::size_t> failed_; // the first file that failed, or their number
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::size_t ended_ = 0;
    std::exception_ptr failure_; // of the file failed_
    std::vector<std::thread> threads_;
};

// Threads taken from a session for a scope.
class TakenSlots {
public:
    TakenSlots(Slots& slots, unsigned most, const Poll& poll)
        : slots_(slots), count_(slots.take(most, poll)) {}
    TakenSlots(const TakenSlots&) = delete;
    TakenSlots& operator=(const TakenSlots&) = delete;
    ~TakenSlots() { slots_.give(count_); }
    unsigned count() const noexcept { return count_; }

private:
    Slots& slots_;
    unsigned count_;
};

} // namespace

unsigned Slots::take(unsigned most, const Poll& poll) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!wait_or_cancel(freed_, lock, poll, [this] { return free_ > 0; })) {
        lock.unlock();
        fail(PRAENORA_STATUS_CANCELLED, "the call was cancelled");
    }
    const unsigned taken = std::min(most, free_);
    free_ -= taken;
    return taken;
}

void Slots::give(unsigned count) noexcept {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        free_ += count;
    }
    freed_.notify_all();
}

std::string store_digest(const fs::path& directory, Slots& slots, const Poll& poll) {
    poll.check();
    std::vector<File> files;
    collect(directory, std::string(), files, poll);
    // std::string compares as unsigned bytes.
    std::sort(files.begin(), files.end(),
              [](const File& a, const File& b) { return a.name < b.name; });
    if (!files.empty()) {
        const auto most = static_cast<unsigned>(std::min<std::size_t>(files.size(), UINT32_MAX));
        const TakenSlots taken(slots, most, poll);
        Hashing(files).run(taken.count(), poll);
    }
    Sha256 listing;
    for (const File& file : files) {
        const std::string line = file.digest + "  " + file.name + "\n";
        listing.update(line.data(), line.size());
    }
    return listing.finish_hex();
}

} // namespace praenora::detail::array_store
