#include "io/timing_writer.hpp"

#include "core/paths.hpp"

#include <praenora/runtime/error.hpp>

#include <system_error>
#include <utility>

namespace praenora::detail {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// Lines kept in memory beyond this many bytes are handed to the operating system before the next
// flush().
constexpr std::size_t kPendingBytes = 1u << 20;

std::string quoted(const fs::path& path) { return "'" + path_to_utf8(path) + "'"; }

// An IO_ERROR located at `path`.
Error io_error(std::string message, const fs::path& path) {
    SourceLocation location;
    location.file = path_to_utf8(path);
    return Error(ErrorCode::IO_ERROR, std::move(message), std::move(location));
}

// Compact JSON; text that is not UTF-8 is replaced, not refused.
std::string dump(const json& value) {
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::int64_t nanoseconds(std::chrono::steady_clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

bool has_args(const json& args) { return !args.is_null() && !(args.is_object() && args.empty()); }

} // namespace

std::string microseconds_text(std::int64_t ns) {
    if (ns <= 0) {
        return "0.000";
    }
    const std::string fraction = std::to_string(ns % 1000);
    return std::to_string(ns / 1000) + "." + std::string(3 - fraction.size(), '0') + fraction;
}

TimingWriter::TimingWriter(const fs::path& file, Clock::time_point origin)
    : file_(file), origin_(origin) {
    std::error_code ec;
    if (file_.has_parent_path()) {
        fs::create_directories(file_.parent_path(), ec);
        if (ec) {
            throw io_error("cannot create directory " + quoted(file_.parent_path()) + ": " +
                               ec.message(),
                           file_.parent_path());
        }
    }
    // The stream keeps its own buffer: write_out() hands it whole lines in one write and flushes
    // it at once, so the file ends after a complete line whatever the standard library buffers.
    stream_.open(file_, std::ios::binary | std::ios::trunc);
    if (!stream_) {
        throw io_error("cannot create " + quoted(file_), file_);
    }
    // The array begins at once, so the file is never empty.
    pending_ = "[\n";
    digest_.update(pending_.data(), pending_.size());
    flush();
}

void TimingWriter::process(std::int64_t pid, const std::string& name, int sort_index) {
    metadata("process_name", pid, 0, {{"name", name}});
    metadata("process_sort_index", pid, 0, {{"sort_index", sort_index}});
}

void TimingWriter::thread(std::int64_t pid, int tid, const std::string& name, int sort_index) {
    metadata("thread_name", pid, tid, {{"name", name}});
    metadata("thread_sort_index", pid, tid, {{"sort_index", sort_index}});
}

void TimingWriter::complete(const char* cat, const std::string& name, Clock::time_point start,
                            Clock::time_point end, std::int64_t pid, int tid, const json& args) {
    if (closed_) {
        throw Error(ErrorCode::INVALID_STATE, "the timing profile is already closed");
    }
    add(complete_line(cat, name, start, end, pid, tid, args), ",\n");
}

void TimingWriter::flush() {
    if (closed_) {
        return;
    }
    write_out();
}

TimingFileSummary TimingWriter::close(const std::string& last_name, const char* cat,
                                      Clock::time_point start, Clock::time_point end,
                                      std::int64_t pid, int tid, const json& args) {
    if (closed_) {
        throw Error(ErrorCode::INVALID_STATE, "the timing profile is already closed");
    }
    add(complete_line(cat, last_name, start, end, pid, tid, args), "\n]\n");
    closed_ = true;
    write_out();
    stream_.close();
    if (!stream_) {
        throw io_error("cannot write " + quoted(file_), file_);
    }
    TimingFileSummary summary;
    summary.file = kTimingFile;
    summary.sha256 = digest_.finish_hex();
    summary.events = events_;
    return summary;
}

std::string TimingWriter::complete_line(const char* cat, const std::string& name,
                                        Clock::time_point start, Clock::time_point end,
                                        std::int64_t pid, int tid, const json& args) const {
    std::string line = "{\"name\":" + dump(name) + ",\"cat\":" + dump(cat) +
                       ",\"ph\":\"X\",\"ts\":" + microseconds_text(nanoseconds(start - origin_)) +
                       ",\"dur\":" + microseconds_text(nanoseconds(end - start)) +
                       ",\"pid\":" + std::to_string(pid) + ",\"tid\":" + std::to_string(tid);
    if (has_args(args)) {
        line += ",\"args\":" + dump(args);
    }
    line += '}';
    return line;
}

void TimingWriter::metadata(const char* name, std::int64_t pid, int tid, const json& args) {
    if (closed_) {
        throw Error(ErrorCode::INVALID_STATE, "the timing profile is already closed");
    }
    add("{\"name\":" + dump(name) + ",\"cat\":\"__metadata\",\"ph\":\"M\",\"ts\":0.000,\"pid\":" +
            std::to_string(pid) + ",\"tid\":" + std::to_string(tid) + ",\"args\":" + dump(args) +
            "}",
        ",\n");
}

void TimingWriter::add(const std::string& line, const char* ending) {
    const std::size_t start = pending_.size();
    pending_ += line;
    pending_ += ending;
    digest_.update(pending_.data() + start, pending_.size() - start);
    ++events_;
    if (pending_.size() > kPendingBytes) {
        write_out();
    }
}

void TimingWriter::write_out() {
    if (pending_.empty()) {
        return;
    }
    // One write of whole lines, then the stream's buffer to the operating system.
    stream_.write(pending_.data(), static_cast<std::streamsize>(pending_.size()));
    stream_.flush();
    if (!stream_) {
        throw io_error("cannot write " + quoted(file_), file_);
    }
    pending_.clear();
}

} // namespace praenora::detail
