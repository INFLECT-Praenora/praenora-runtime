// The checks of a view and of a region that every provider of praenora.array-store@0 shares
// (src/providers/common/array_store/view.hpp and shape.hpp; docs/specs/array-store-service.md, "The
// array view"): a view that is refused is never read.
#include "array_store/failure.hpp"
#include "array_store/shape.hpp"
#include "array_store/view.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace store = praenora::detail::array_store;
using store::Extents;
using store::Failure;
using store::Region;

constexpr std::uint64_t kHuge = std::uint64_t{1} << 62;
constexpr std::int64_t kLowest = std::numeric_limits<std::int64_t>::min();

// Memory for the views, aligned for every data type.
alignas(16) unsigned char memory[256] = {};

// A view of memory whose shape and strides it holds.
struct TestView {
    std::vector<std::uint64_t> shape;
    std::vector<std::int64_t> strides;
    praenora_array_view view{};

    TestView(std::uint32_t dtype, std::vector<std::uint64_t> extents,
             std::vector<std::int64_t> steps)
        : shape(std::move(extents)), strides(std::move(steps)) {
        view = {static_cast<std::uint32_t>(sizeof view), dtype,
                static_cast<std::uint32_t>(shape.size()), 0u, memory, shape.data(),
                strides.empty() ? nullptr : strides.data()};
    }
};

Failure failure_of(const std::function<void()>& call) {
    try {
        call();
    } catch (const Failure& failure) {
        return failure;
    }
    ADD_FAILURE() << "the call succeeded";
    return Failure{PRAENORA_STATUS_OK, "", store::json::object()};
}

void expect_member(const praenora_array_view& view, const std::string& member) {
    const Failure failure = failure_of([&] { store::check_view(&view); });
    EXPECT_EQ(failure.code, PRAENORA_STATUS_INVALID_ARGUMENT) << failure.message;
    EXPECT_EQ(failure.details.value("reason", ""), "view");
    EXPECT_EQ(failure.details.value("member", ""), member) << failure.message;
}

void expect_pointer(const std::function<void()>& call, const std::string& pointer) {
    const Failure failure = failure_of(call);
    EXPECT_EQ(failure.code, PRAENORA_STATUS_INVALID_ARGUMENT) << failure.message;
    EXPECT_EQ(failure.details.value("pointer", "none"), pointer) << failure.message;
}

} // namespace

TEST(ArrayStoreView, StridesThatAreLeftOutAreContiguous) {
    const TestView given(PRAENORA_DTYPE_FLOAT64, {2, 3, 4}, {});
    const store::SourceView view = store::check_view(&given.view);
    EXPECT_EQ(view.dtype, PRAENORA_DTYPE_FLOAT64);
    EXPECT_EQ(view.data, static_cast<const void*>(memory));
    EXPECT_EQ(view.shape, (Extents{2, 3, 4}));
    EXPECT_EQ(view.strides, (std::vector<std::int64_t>{96, 32, 8}));
}

TEST(ArrayStoreView, StridesOfEveryKindAreTaken) {
    for (const std::vector<std::int64_t>& strides :
         {std::vector<std::int64_t>{8, 16}, {-16, -8}, {0, 0}, {1024, -8}}) {
        const TestView given(PRAENORA_DTYPE_FLOAT64, {2, 3}, strides);
        EXPECT_EQ(store::check_view(&given.view).strides, strides);
    }
    // The stride of an axis with one index, or of an array without elements, is never used. Whoever
    // gets the checked view finds one there that leads nowhere.
    const TestView single(PRAENORA_DTYPE_FLOAT64, {1, 3}, {kLowest, -8});
    EXPECT_EQ(store::check_view(&single.view).strides, (std::vector<std::int64_t>{24, -8}));
    const TestView empty(PRAENORA_DTYPE_FLOAT64, {0, 3}, {3, 5});
    EXPECT_EQ(store::check_view(&empty.view).strides, (std::vector<std::int64_t>{24, 8}));
}

TEST(ArrayStoreView, AScalarNeedsNoShape) {
    TestView given(PRAENORA_DTYPE_INT8, {}, {});
    given.view.shape = nullptr;
    const store::SourceView view = store::check_view(&given.view);
    EXPECT_TRUE(view.shape.empty());
    EXPECT_TRUE(view.strides.empty());
}

TEST(ArrayStoreView, WrongMembersAreNamed) {
    const TestView good(PRAENORA_DTYPE_FLOAT64, {2, 3}, {24, 8});
    praenora_array_view view = good.view;
    view.struct_size = static_cast<std::uint32_t>(PRAENORA_ARRAY_VIEW_V0_SIZE) - 1;
    expect_member(view, "struct_size");
    view = good.view;
    view.reserved = 1;
    expect_member(view, "reserved");
    for (const std::uint32_t dtype : {0u, 15u}) {
        view = good.view;
        view.dtype = dtype;
        expect_member(view, "dtype");
    }
    view = good.view;
    view.rank = PRAENORA_ARRAY_MAX_RANK + 1;
    expect_member(view, "rank");
    view = good.view;
    view.shape = nullptr;
    expect_member(view, "shape");
    view = good.view;
    view.data = nullptr;
    expect_member(view, "data");
    // The address of an element is a multiple of its size.
    view = good.view;
    view.data = memory + 4;
    expect_member(view, "data");
    const Failure none = failure_of([] { store::check_view(nullptr); });
    EXPECT_EQ(none.code, PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(none.details.value("reason", ""), "view");
}

TEST(ArrayStoreView, TheFirstWrongMemberIsNamed) {
    // From the last member to the first: each view has every fault of the one before it.
    TestView given(PRAENORA_DTYPE_FLOAT64, {2, 3}, {24, 8});
    given.view.data = memory + 4;
    expect_member(given.view, "data");
    given.strides[1] = 3;
    expect_member(given.view, "strides");
    given.shape[0] = kHuge;
    expect_member(given.view, "shape");
    given.view.rank = PRAENORA_ARRAY_MAX_RANK + 1;
    expect_member(given.view, "rank");
    given.view.dtype = 0;
    expect_member(given.view, "dtype");
    given.view.reserved = 1;
    expect_member(given.view, "reserved");
    given.view.struct_size = 0;
    expect_member(given.view, "struct_size");
}

TEST(ArrayStoreView, TheMostAxesAreTaken) {
    const TestView given(PRAENORA_DTYPE_INT8,
                         std::vector<std::uint64_t>(PRAENORA_ARRAY_MAX_RANK, 1), {});
    EXPECT_EQ(store::check_view(&given.view).shape.size(), PRAENORA_ARRAY_MAX_RANK);
}

TEST(ArrayStoreView, MembersOfALaterMinorMustBeZero) {
    // The view of a module of a later minor, with members this provider does not know: it must not
    // ignore one that says something.
    struct LaterView {
        praenora_array_view view;
        std::uint64_t later[2];
    };
    const TestView good(PRAENORA_DTYPE_FLOAT64, {2, 3}, {24, 8});
    LaterView later{good.view, {0, 0}};
    later.view.struct_size = static_cast<std::uint32_t>(sizeof later);
    EXPECT_NO_THROW(store::check_view(&later.view));
    later.later[1] = std::uint64_t{1} << 40;
    expect_member(later.view, "struct_size");
    // No struct has this size, so its bytes are not read.
    later.view.struct_size = std::numeric_limits<std::uint32_t>::max();
    expect_member(later.view, "struct_size");
}

TEST(ArrayStoreView, SizesThatOverflowAreRefused) {
    expect_member(TestView(PRAENORA_DTYPE_INT8, {std::uint64_t{1} << 63}, {}).view, "shape");
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {kHuge, 2}, {}).view, "shape");
    // So are the sizes of an array without elements, whose strides must fit too.
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {0, kHuge, kHuge}, {}).view, "shape");
    const auto large = static_cast<std::int64_t>(kHuge);
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {3}, {large}).view, "strides");
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {4}, {-large}).view, "strides");
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {2, 2}, {large, large}).view, "strides");
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {2}, {kLowest}).view, "strides");
    // The bytes of the elements count: the last one of these ends where an std::int64_t does.
    constexpr std::int64_t kMost = std::numeric_limits<std::int64_t>::max();
    expect_member(TestView(PRAENORA_DTYPE_INT8, {2}, {kMost}).view, "strides");
    for (const std::int64_t stride : {kMost - 1, -kMost}) {
        const TestView given(PRAENORA_DTYPE_INT8, {2}, {stride});
        EXPECT_NO_THROW(store::check_view(&given.view)) << stride;
    }
    // Offsets of both signs do not add up.
    const TestView both(PRAENORA_DTYPE_FLOAT64, {2, 2}, {large, -large});
    EXPECT_NO_THROW(store::check_view(&both.view));
}

TEST(ArrayStoreView, StridesAreMultiplesOfTheElementsAlignment) {
    expect_member(TestView(PRAENORA_DTYPE_FLOAT64, {2}, {12}).view, "strides");
    expect_member(TestView(PRAENORA_DTYPE_INT16, {2}, {-3}).view, "strides");
    // A complex number is aligned as its parts are.
    TestView complex(PRAENORA_DTYPE_COMPLEX128, {2}, {24});
    complex.view.data = memory + 8;
    EXPECT_NO_THROW(store::check_view(&complex.view));
    TestView small(PRAENORA_DTYPE_COMPLEX64, {2}, {12});
    small.view.data = memory + 4;
    EXPECT_NO_THROW(store::check_view(&small.view));
    small.view.data = memory + 2;
    expect_member(small.view, "data");
}

TEST(ArrayStoreView, AnEmptyArrayNeedsNoMemory) {
    TestView empty(PRAENORA_DTYPE_FLOAT64, {2, 0}, {});
    empty.view.data = nullptr;
    EXPECT_NO_THROW(store::check_view(&empty.view));
    // Nor is an address of an element needed where there is none.
    empty.view.data = memory + 1;
    EXPECT_NO_THROW(store::check_view(&empty.view));
}

TEST(ArrayStoreView, OnlyTheMembersThatFitAreFilled) {
    const std::uint64_t shape[] = {2};
    const std::int64_t strides[] = {8};
    praenora_array_view view{};
    EXPECT_EQ(failure_of([&] { store::check_out_view(nullptr); }).code,
              PRAENORA_STATUS_INVALID_ARGUMENT);
    const Failure small = failure_of([&] { store::check_out_view(&view); });
    EXPECT_EQ(small.code, PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(small.details.value("member", ""), "struct_size");
    // No struct has this size: the member was not set.
    view.struct_size = 4097;
    const Failure large = failure_of([&] { store::check_out_view(&view); });
    EXPECT_EQ(large.details.value("member", ""), "struct_size");
    // A caller of a later minor has a larger struct: it is told what this provider filled.
    view.struct_size = static_cast<std::uint32_t>(PRAENORA_ARRAY_VIEW_V0_SIZE) + 16;
    EXPECT_NO_THROW(store::check_out_view(&view));
    store::fill_view(view, PRAENORA_DTYPE_FLOAT64, 1, memory, shape, strides);
    EXPECT_EQ(view.struct_size, PRAENORA_ARRAY_VIEW_V0_SIZE);
    EXPECT_EQ(view.dtype, PRAENORA_DTYPE_FLOAT64);
    EXPECT_EQ(view.rank, 1u);
    EXPECT_EQ(view.reserved, 0u);
    EXPECT_EQ(view.data, static_cast<void*>(memory));
    EXPECT_EQ(view.shape, shape);
    EXPECT_EQ(view.strides, strides);
}

TEST(ArrayStoreRegion, ReadsDefaultToTheRest) {
    const Extents array{10, 4};
    Region region = store::region_to_read(std::nullopt, std::nullopt, array);
    EXPECT_EQ(region.origin, (Extents{0, 0}));
    EXPECT_EQ(region.shape, array);
    region = store::region_to_read(Extents{3, 4}, std::nullopt, array);
    EXPECT_EQ(region.shape, (Extents{7, 0}));
    region = store::region_to_read(std::nullopt, Extents{0, 4}, array);
    EXPECT_EQ(region.origin, (Extents{0, 0}));
    EXPECT_EQ(region.shape, (Extents{0, 4}));
    EXPECT_NO_THROW(store::region_to_read(Extents{}, Extents{}, {}));
}

TEST(ArrayStoreRegion, ReadsStayInsideTheArray) {
    const Extents array{10, 4};
    const auto refused = [&](std::optional<Extents> origin, std::optional<Extents> shape,
                             const std::string& pointer) {
        expect_pointer([&] { store::region_to_read(origin, shape, array); }, pointer);
    };
    refused(Extents{0}, std::nullopt, "/origin");
    refused(std::nullopt, Extents{1, 1, 1}, "/shape");
    refused(Extents{11, 0}, std::nullopt, "/origin/0");
    refused(Extents{0, 5}, Extents{1, 0}, "/origin/1");
    refused(Extents{9, 0}, Extents{2, 1}, "/shape/0");
    // No sum of an origin and an extent wraps around.
    refused(Extents{1, 0}, Extents{store::kMaxExtent, 1}, "/shape/0");
}

TEST(ArrayStoreRegion, WritesHaveTheShapeOfTheView) {
    const Extents array{10, 4};
    const Region region = store::region_to_write(Extents{8, 0}, {2, 4}, array);
    EXPECT_EQ(region.origin, (Extents{8, 0}));
    EXPECT_EQ(region.shape, (Extents{2, 4}));
    EXPECT_EQ(store::region_to_write(std::nullopt, {1, 1}, array).origin, (Extents{0, 0}));
    expect_pointer([&] { store::region_to_write(Extents{9, 0}, {2, 4}, array); }, "/origin");
    expect_pointer([&] { store::region_to_write(std::nullopt, {11, 1}, array); }, "/origin");
    expect_pointer([&] { store::region_to_write(Extents{1}, {1, 1}, array); }, "/origin");
}

TEST(ArrayStoreRegion, ChunksAreCounted) {
    const Extents chunks{4, 10};
    EXPECT_EQ(store::chunks_touched({{0, 0}, {4, 10}}, chunks), 1u);
    EXPECT_EQ(store::chunks_touched({{3, 9}, {2, 2}}, chunks), 4u);
    EXPECT_EQ(store::chunks_touched({{0, 0}, {0, 10}}, chunks), 0u);
    EXPECT_EQ(store::chunks_touched({{}, {}}, {}), 1u);
    EXPECT_EQ(store::chunks_touched({{0, 0}, {kHuge, kHuge}}, {1, 1}), std::nullopt);
    // The last index of the largest extent.
    EXPECT_EQ(store::chunks_touched({{store::kMaxExtent - 1}, {1}}, {store::kMaxExtent}), 1u);
}
