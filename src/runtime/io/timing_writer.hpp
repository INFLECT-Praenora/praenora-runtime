// The timing profile of a run (trace/timings.json below the output directory, written when
// outputs.trace_timings is on): where the run's time went, as a timeline in the Chrome trace event
// format's JSON array form, which Perfetto (ui.perfetto.dev) and its trace processor read
// (docs/specs/observability.md#timing-profile).
#ifndef PRAENORA_RUNTIME_IO_TIMING_WRITER_HPP
#define PRAENORA_RUNTIME_IO_TIMING_WRITER_HPP

#include "core/sha256.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

namespace praenora::detail {

// The profile's place in a run's output directory, as the run record names it.
inline constexpr char kTimingFile[] = "trace/timings.json";

// `ns` nanoseconds as microseconds, a decimal number with exactly three fractional digits ("0.000",
// "0.001", "1234.567"), made from the integer: never through a double. A negative value is
// "0.000".
std::string microseconds_text(std::int64_t ns);

// What the profile holds once it is closed: its place in the output directory (kTimingFile), the
// SHA-256 of its bytes and the number of its events.
struct TimingFileSummary {
    std::string file;
    std::string sha256;
    std::uint64_t events = 0;
};

// Writes the profile. The file starts with "[" and a line feed; each event is one line, its JSON
// (fields in the order name, cat, ph, ts, dur (complete events only), pid, tid, args; args left out
// when empty) followed by "," and a line feed, written whole; close() writes the last event
// without the comma, then "]" and a line feed. A file whose writer never closed it (a process
// killed) ends after a complete line, without "]", which the format allows. `ts` counts from
// `origin`, `ts` and `dur` are microseconds_text(). Lines are kept in memory until flush() hands
// them to the operating system, which the writer also does by itself once they pass 1 MiB: whole
// lines only, in one write to the stream followed by its flush, so the file on disk ends after a
// complete line whatever the standard library's stream buffers. Not thread-safe: one thread
// writes. The methods that write throw praenora::Error: IO_ERROR when writing fails, INVALID_STATE
// once the profile is closed (flush() then does nothing).
class TimingWriter {
public:
    using Clock = std::chrono::steady_clock;

    // Creates `file`, and its parent directories, replacing any earlier file. Throws
    // praenora::Error(IO_ERROR).
    TimingWriter(const std::filesystem::path& file, Clock::time_point origin);
    TimingWriter(const TimingWriter&) = delete;
    TimingWriter& operator=(const TimingWriter&) = delete;

    // The metadata events (ph "M", cat "__metadata", ts 0) that name process `pid`
    // (process_name, args {"name"}) and order it (process_sort_index, args {"sort_index"}); its
    // tid is 0.
    void process(std::int64_t pid, const std::string& name, int sort_index);
    // The same of thread `tid` of process `pid`: thread_name and thread_sort_index.
    void thread(std::int64_t pid, int tid, const std::string& name, int sort_index);
    // A complete event (ph "X"): `name` in category `cat` from `start` to `end` (a duration of 0
    // when `end` comes first) on thread `tid` of process `pid`, with `args` (an object; null or
    // empty for none). Strings that are not valid UTF-8 are written with U+FFFD in their place.
    void complete(const char* cat, const std::string& name, Clock::time_point start,
                  Clock::time_point end, std::int64_t pid, int tid, const nlohmann::json& args);
    // Hands the lines written so far to the operating system.
    void flush();
    // Writes the last event (a complete event, as complete() does) and the end of the array,
    // closes the file and returns what it holds.
    TimingFileSummary close(const std::string& last_name, const char* cat, Clock::time_point start,
                            Clock::time_point end, std::int64_t pid, int tid,
                            const nlohmann::json& args);

    // The events written so far, metadata events included.
    std::uint64_t events() const noexcept { return events_; }

private:
    // The line of a complete event, without its ending.
    std::string complete_line(const char* cat, const std::string& name, Clock::time_point start,
                              Clock::time_point end, std::int64_t pid, int tid,
                              const nlohmann::json& args) const;
    void metadata(const char* name, std::int64_t pid, int tid, const nlohmann::json& args);
    // Appends `line` and `ending` to the lines kept, as one event.
    void add(const std::string& line, const char* ending);
    // Hands the lines kept to the stream, in one write, and flushes it.
    void write_out();

    std::filesystem::path file_;
    Clock::time_point origin_;
    std::ofstream stream_;
    std::string pending_; // whole lines not yet handed to the stream
    Sha256 digest_;
    std::uint64_t events_ = 0;
    bool closed_ = false;
};

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_IO_TIMING_WRITER_HPP
