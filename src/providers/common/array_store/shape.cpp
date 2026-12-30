#include "array_store/shape.hpp"

#include <algorithm>

namespace praenora::detail::array_store {

namespace {

constexpr std::uint64_t kDefaultChunkSize = std::uint64_t{8} * 1024 * 1024;

// a * b, or nothing when it exceeds kMaxExtent.
std::optional<std::uint64_t> product(std::uint64_t a, std::uint64_t b) noexcept {
    if (b != 0 && a > kMaxExtent / b) {
        return std::nullopt;
    }
    return a * b;
}

} // namespace

std::optional<std::uint64_t> element_count(const Extents& shape) noexcept {
    if (std::find(shape.begin(), shape.end(), std::uint64_t{0}) != shape.end()) {
        return 0;
    }
    std::optional<std::uint64_t> count = 1;
    for (const std::uint64_t extent : shape) {
        count = product(*count, extent);
        if (!count) {
            return std::nullopt;
        }
    }
    return count;
}

std::optional<std::uint64_t> byte_span(const Extents& shape, std::size_t item) noexcept {
    std::optional<std::uint64_t> bytes = item;
    for (const std::uint64_t extent : shape) {
        bytes = product(*bytes, std::max(extent, std::uint64_t{1}));
        if (!bytes) {
            return std::nullopt;
        }
    }
    return bytes;
}

std::vector<std::int64_t> contiguous_strides(const Extents& shape, std::size_t item) {
    std::vector<std::int64_t> strides(shape.size());
    std::uint64_t stride = item;
    for (std::size_t axis = shape.size(); axis-- > 0;) {
        strides[axis] = static_cast<std::int64_t>(stride);
        stride *= std::max(shape[axis], std::uint64_t{1});
    }
    return strides;
}

Extents default_chunks(const Extents& shape, std::size_t item) {
    Extents chunks = shape;
    for (std::uint64_t& extent : chunks) {
        extent = std::max(extent, std::uint64_t{1});
    }
    for (std::size_t axis = 0; axis < chunks.size();) {
        const std::optional<std::uint64_t> bytes = byte_span(chunks, item);
        if (bytes && *bytes <= kDefaultChunkSize) {
            break;
        }
        if (chunks[axis] > 1) {
            chunks[axis] = chunks[axis] / 2 + chunks[axis] % 2;
        } else {
            ++axis;
        }
    }
    return chunks;
}

std::optional<std::uint64_t> chunks_touched(const Region& region, const Extents& chunks) noexcept {
    std::optional<std::uint64_t> count = 1;
    for (std::size_t axis = 0; axis < chunks.size(); ++axis) {
        if (region.shape[axis] == 0) {
            return 0;
        }
    }
    for (std::size_t axis = 0; count && axis < chunks.size(); ++axis) {
        const std::uint64_t first = region.origin[axis] / chunks[axis];
        const std::uint64_t last =
            (region.origin[axis] + (region.shape[axis] - 1)) / chunks[axis];
        count = product(*count, last - first + 1);
    }
    return count;
}

} // namespace praenora::detail::array_store
