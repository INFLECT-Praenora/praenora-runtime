// Additions that stop at a limit instead of overflowing, for totals that add up numbers a module
// host reported (untrusted, each as large as a report may hold; isolation/timing_report.hpp): a
// signed overflow would be undefined behaviour, and a count past 2^53 - 1 would leave the status
// snapshot and the run record, whose counts go no higher.
#ifndef PRAENORA_RUNTIME_CORE_SATURATING_HPP
#define PRAENORA_RUNTIME_CORE_SATURATING_HPP

#include <cstdint>
#include <limits>

namespace praenora::detail {

// 2^53 - 1: the largest count of the status snapshot and the run record (their schemas' `count`),
// the largest integer that every JSON implementation represents exactly.
inline constexpr std::uint64_t kMaxCount = 9007199254740991ULL;

// a + b, or the largest (smallest) std::int64_t where the sum would be larger (smaller).
constexpr std::int64_t saturating_add(std::int64_t a, std::int64_t b) noexcept {
    constexpr std::int64_t largest = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t smallest = std::numeric_limits<std::int64_t>::min();
    if (b > 0 && a > largest - b) {
        return largest;
    }
    if (b < 0 && a < smallest - b) {
        return smallest;
    }
    return a + b;
}

// The count a + b, or kMaxCount where it would be larger.
constexpr std::uint64_t add_count(std::uint64_t a, std::uint64_t b) noexcept {
    return a > kMaxCount || b > kMaxCount - a ? kMaxCount : a + b;
}

} // namespace praenora::detail

#endif // PRAENORA_RUNTIME_CORE_SATURATING_HPP
