// The cells of a regular grid, such as the chunks of an array, that a region touches, and the
// pieces in which a large region goes through an engine.
//
// Internal, header-only C++17 with the standard library only; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_CELLS_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_CELLS_HPP

#include "array_store/shape.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace praenora::detail::array_store {

// Calls visit(index, part) for each cell of the grid that `region` touches, in C order: the cell's
// index on each axis, and the part of the region that lies in it. A region without elements
// touches none. The grid's extents are at least 1, and no sum of an index of the region and one of
// them exceeds kMaxExtent.
template <class Visit>
void for_each_cell(const Region& region, const Extents& grid, Visit&& visit) {
    const std::size_t rank = grid.size();
    if (std::find(region.shape.begin(), region.shape.end(), std::uint64_t{0}) !=
        region.shape.end()) {
        return;
    }
    Extents index(rank);
    Region part{region.origin, region.shape};
    // Moves to the cell `cell` of the axis `k`.
    const auto enter = [&](std::size_t k, std::uint64_t cell) {
        const std::uint64_t end = region.origin[k] + region.shape[k];
        index[k] = cell;
        part.origin[k] = std::max(region.origin[k], cell * grid[k]);
        part.shape[k] = std::min(end, cell * grid[k] + grid[k]) - part.origin[k];
    };
    for (std::size_t k = 0; k < rank; ++k) {
        enter(k, region.origin[k] / grid[k]);
    }
    for (;;) {
        visit(static_cast<const Extents&>(index), static_cast<const Region&>(part));
        std::size_t k = rank;
        for (; k > 0; --k) {
            if (part.origin[k - 1] + part.shape[k - 1] <
                region.origin[k - 1] + region.shape[k - 1]) {
                enter(k - 1, index[k - 1] + 1);
                break;
            }
            enter(k - 1, region.origin[k - 1] / grid[k - 1]);
        }
        if (k == 0) {
            return;
        }
    }
}

// The shape of the pieces of an array that are taken one after the other: whole cells of `grid`,
// at most `most_cells` and as many as `most_bytes` hold, but at least one; first along the last
// axis, and along an axis only when those after it are covered, so that a piece is contiguous in C
// order as far as it can be.
inline Extents piece_shape(const Extents& array, const Extents& grid, std::size_t item,
                           std::uint64_t most_bytes, std::uint64_t most_cells) {
    Extents piece = grid;
    std::uint64_t bytes = item;
    for (const std::uint64_t extent : grid) {
        bytes *= extent;
    }
    for (std::size_t k = grid.size(); k > 0; --k) {
        const std::uint64_t cells =
            std::max<std::uint64_t>((array[k - 1] + grid[k - 1] - 1) / grid[k - 1], 1);
        // Once an axis is not covered, less than twice this is left of a limit, so 1 is taken.
        const std::uint64_t taken =
            std::clamp<std::uint64_t>(std::min(most_bytes / bytes, most_cells), 1, cells);
        piece[k - 1] *= taken;
        bytes *= taken;
        most_cells /= taken;
    }
    return piece;
}

// Calls visit(piece) for each of the pieces that `region` of an array is taken in, one after the
// other: at most `most_bytes` of elements of `item` bytes, in at most `most_files` files. A piece
// has all of the region's elements in its files; only the elements in a file that holds more than
// `most_bytes`, a large shard, are taken in several pieces, of whole chunks and one at least,
// before those in the next file, so that the index of a shard is not read more often than that
// needs.
template <class Visit>
void for_each_piece(const Region& region, const Extents& array, const Extents& files,
                    const Extents& chunks, std::size_t item, std::uint64_t most_bytes,
                    std::uint64_t most_files, Visit&& visit) {
    std::uint64_t file = item;
    for (const std::uint64_t extent : files) {
        file *= extent;
    }
    const Extents whole = piece_shape(array, files, item, most_bytes, most_files);
    const Extents cut = file <= most_bytes
                            ? whole
                            : piece_shape(files, chunks, item, most_bytes, UINT64_MAX);
    for_each_cell(region, whole, [&](const Extents&, const Region& part) {
        for_each_cell(part, cut, [&](const Extents&, const Region& piece) { visit(piece); });
    });
}

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_CELLS_HPP
