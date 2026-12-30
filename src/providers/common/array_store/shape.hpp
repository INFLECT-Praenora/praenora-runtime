// The arithmetic of shapes that the rest of this directory shares: sizes that do not overflow, the
// default chunks, the strides of contiguous memory, and regions
// (docs/specs/array-store-service.md).
//
// Internal, C++17 standard library only; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_SHAPE_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_SHAPE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace praenora::detail::array_store {

// One entry for each axis, each at most kMaxExtent.
using Extents = std::vector<std::uint64_t>;

// The largest extent of a document and of a view, and the most bytes that an array spans in memory.
constexpr std::uint64_t kMaxExtent = INT64_MAX;

// The most bytes that an array of a new store spans, and the largest extent of a stored one. Every
// engine holds the indices of such an array (TensorStore's end before 2^62).
constexpr std::uint64_t kMaxStoredSize = std::uint64_t{1} << 60;

// A region of an array: its first index and its extent on each axis.
struct Region {
    Extents origin, shape;
};

// The product of the extents, or nothing when it exceeds kMaxExtent. 1 for no extents.
std::optional<std::uint64_t> element_count(const Extents& shape) noexcept;

// The bytes that an array of `shape` spans, an extent of 0 counting as 1, or nothing when they
// exceed kMaxExtent: with it, the strides of the array fit an std::int64_t also when it is empty.
std::optional<std::uint64_t> byte_span(const Extents& shape, std::size_t item) noexcept;

// The strides of a C-contiguous array, whose byte_span() is something.
std::vector<std::int64_t> contiguous_strides(const Extents& shape, std::size_t item);

// The bytes from the element `origin` of an array with the given strides to its element `at`.
inline std::int64_t byte_offset(const Extents& at, const Extents& origin,
                                const std::vector<std::int64_t>& strides) {
    std::int64_t offset = 0;
    for (std::size_t axis = 0; axis < at.size(); ++axis) {
        offset += static_cast<std::int64_t>(at[axis] - origin[axis]) * strides[axis];
    }
    return offset;
}

// The shape of a chunk where a module names none: the array's shape, an extent of 0 counting as 1,
// halved (rounding up) on its first axis longer than 1 until a chunk holds at most 8 MiB.
Extents default_chunks(const Extents& shape, std::size_t item);

// The number of chunks that `region` touches, or nothing when it exceeds kMaxExtent; 0 for a
// region without elements.
std::optional<std::uint64_t> chunks_touched(const Region& region, const Extents& chunks) noexcept;

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_SHAPE_HPP
