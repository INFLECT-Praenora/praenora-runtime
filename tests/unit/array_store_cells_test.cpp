// The cells of a chunk grid that a region touches, the pieces in which a write goes to an engine
// (src/providers/common/array_store/cells.hpp), and the text of an engine without the run's
// directories (redact.hpp).
#include "array_store/cells.hpp"
#include "array_store/redact.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace as = praenora::detail::array_store;
using as::Extents;
using as::Region;

struct Cell {
    Extents index, origin, shape;
};

bool operator==(const Cell& a, const Cell& b) {
    return a.index == b.index && a.origin == b.origin && a.shape == b.shape;
}

void PrintTo(const Cell& cell, std::ostream* out) {
    *out << ::testing::PrintToString(cell.index) << " " << ::testing::PrintToString(cell.origin)
         << " " << ::testing::PrintToString(cell.shape);
}

std::vector<Cell> cells(const Region& region, const Extents& grid) {
    std::vector<Cell> result;
    as::for_each_cell(region, grid, [&](const Extents& index, const Region& part) {
        result.push_back({index, part.origin, part.shape});
    });
    return result;
}

} // namespace

TEST(ArrayStoreCells, CutARegionAtTheGridInCOrder) {
    EXPECT_EQ(cells({{1, 3}, {3, 4}}, {2, 5}),
              (std::vector<Cell>{{{0, 0}, {1, 3}, {1, 2}},
                                 {{0, 1}, {1, 5}, {1, 2}},
                                 {{1, 0}, {2, 3}, {2, 2}},
                                 {{1, 1}, {2, 5}, {2, 2}}}));
}

TEST(ArrayStoreCells, ARegionInOneCellIsThatCellsPart) {
    EXPECT_EQ(cells({{6, 1}, {1, 2}}, {4, 4}), (std::vector<Cell>{{{1, 0}, {6, 1}, {1, 2}}}));
}

TEST(ArrayStoreCells, AnArrayWithoutAxesHasOneCell) {
    EXPECT_EQ(cells({{}, {}}, {}), (std::vector<Cell>{{{}, {}, {}}}));
}

TEST(ArrayStoreCells, ARegionWithoutElementsHasNone) {
    EXPECT_TRUE(cells({{0, 0}, {3, 0}}, {2, 2}).empty());
    EXPECT_TRUE(cells({{4}, {0}}, {2}).empty());
}

TEST(ArrayStoreCells, TheLargestExtentsDoNotOverflow) {
    const std::uint64_t end = as::kMaxStoredSize;
    EXPECT_EQ(cells({{end - 1}, {1}}, {end}), (std::vector<Cell>{{{0}, {end - 1}, {1}}}));
    EXPECT_EQ(cells({{end - 1}, {1}}, {1}), (std::vector<Cell>{{{end - 1}, {end - 1}, {1}}}));
}

TEST(ArrayStorePieces, AreWholeCellsWithinTheLimitOfBytes) {
    // 8 bytes an element; a cell holds 4 * 5 of them, 160 bytes.
    const Extents array = {100, 20}, grid = {4, 5};
    const std::uint64_t cells = 1000;
    EXPECT_EQ(as::piece_shape(array, grid, 8, 160, cells), (Extents{4, 5}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, 479, cells), (Extents{4, 10}));
    // The last axis is covered before the first one grows.
    EXPECT_EQ(as::piece_shape(array, grid, 8, 640, cells), (Extents{4, 20}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, 1300, cells), (Extents{8, 20}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, 1 << 20, cells), (Extents{100, 20}));
}

TEST(ArrayStorePieces, AreWholeCellsWithinTheLimitOfCells) {
    // 25 * 4 cells.
    const Extents array = {100, 20}, grid = {4, 5};
    const std::uint64_t bytes = 1 << 20;
    EXPECT_EQ(as::piece_shape(array, grid, 8, bytes, 1), (Extents{4, 5}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, bytes, 3), (Extents{4, 15}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, bytes, 7), (Extents{4, 20}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, bytes, 8), (Extents{8, 20}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, bytes, 100), (Extents{100, 20}));
    // The smaller of the two limits holds.
    EXPECT_EQ(as::piece_shape(array, grid, 8, 1300, 5), (Extents{4, 20}));
    EXPECT_EQ(as::piece_shape(array, grid, 8, 479, 5), (Extents{4, 10}));
}

TEST(ArrayStorePieces, GrowNoFurtherOnceAnAxisIsNotCovered) {
    // Half of the last axis fits: growing the first one would leave gaps in a row.
    EXPECT_EQ(as::piece_shape({100, 100}, {1, 10}, 1, 50, 1000), (Extents{1, 50}));
    EXPECT_EQ(as::piece_shape({100, 100}, {1, 10}, 1, 1000, 5), (Extents{1, 50}));
}

TEST(ArrayStorePieces, OfOddArrays) {
    EXPECT_EQ(as::piece_shape({}, {}, 8, 100, 10), Extents{});
    // A cell that is larger than the limit is one piece; an axis without extent has one cell.
    EXPECT_EQ(as::piece_shape({10}, {10}, 8, 16, 10), Extents{10});
    EXPECT_EQ(as::piece_shape({0, 6}, {2, 3}, 1, 100, 10), (Extents{2, 6}));
    // The last cell of an axis may reach beyond the array.
    EXPECT_EQ(as::piece_shape({7}, {3}, 1, 100, 10), Extents{9});
}

TEST(ArrayStoreRedact, ReplacesTheStoresDirectoryByItsName) {
    const std::filesystem::path directory = "/run/work/analysis/.a.zarr.staging-0";
    const auto redacted = [&](const std::string& text) {
        return as::without_directory(text, directory, "a.zarr");
    };
    EXPECT_EQ(redacted("cannot open \"/run/work/analysis/.a.zarr.staging-0/x/c/0\": "
                       "/run/work/analysis/.a.zarr.staging-0"),
              "cannot open \"a.zarr/x/c/0\": a.zarr");
    EXPECT_EQ(redacted("nothing to replace"), "nothing to replace");
    EXPECT_EQ(redacted(""), "");
}

TEST(ArrayStoreRedact, ReplacesTheDirectoriesAboveTheStoreToo) {
    // An engine that creates or opens directories on the way to a file may fail at any of them.
    const std::filesystem::path directory =
        std::filesystem::u8path("/r\xC3\xA9sum\xC3\xA9/work/step/.s.staging-0");
    const auto redacted = [&](const std::string& text) {
        return as::without_directory(text, directory, "s");
    };
    const std::string top = "/r\xC3\xA9sum\xC3\xA9";
    EXPECT_EQ(redacted("not a directory: \"" + top + "/work/step\""),
              "not a directory: \"s/..\"");
    EXPECT_EQ(redacted(top + "/work: no space"), "s/../..: no space");
    EXPECT_EQ(redacted("(" + top + "/)"), "(s/../../../)");
    // Beside the directories, not in them.
    EXPECT_EQ(redacted("'" + top + "/work-2/x'"), "'s/../../../work-2/x'");
    EXPECT_EQ(redacted("'" + top + "2'"), "'" + top + "2'");
}

TEST(ArrayStoreRedact, TakesNoPartOfAnotherPathForADirectory) {
    EXPECT_EQ(as::without_directory("open /c/s/a/c/0 of x/c/1", "/c/s", "s"),
              "open s/a/c/0 of x/c/1");
}

TEST(ArrayStoreRedact, LeavesTheSeparatorsAloneForARootDirectory) {
    EXPECT_EQ(as::without_directory("cannot open /a/c/0", "/", "/"), "cannot open /a/c/0");
    EXPECT_EQ(as::without_directory("cannot open /a/c/0", "/", "s"), "cannot open /a/c/0");
    EXPECT_EQ(as::without_directory("text", "", "s"), "text");
}
