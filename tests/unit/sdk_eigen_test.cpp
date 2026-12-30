// The SDK's Eigen adapter (praenora/sdk/eigen.hpp): views of arrays as Eigen maps and Eigen
// objects as views, on the same memory in both directions. Built when Eigen is found
// (tests/CMakeLists.txt); CI requires it.
#include <praenora/sdk/eigen.hpp>

#include <Eigen/Dense>
#include <gtest/gtest.h>

#include <array>
#include <complex>
#include <cstdint>
#include <numeric>
#include <type_traits>
#include <vector>

namespace sdk = praenora::sdk;

namespace {

using Extents = std::vector<std::uint64_t>;
using Strides = std::vector<std::int64_t>;

template <class T> std::vector<T> counted(std::size_t count) {
    std::vector<T> values(count);
    std::iota(values.begin(), values.end(), T(0));
    return values;
}

template <class Call> praenora_status refused(Call&& call) {
    try {
        call();
    } catch (const sdk::Error& error) {
        return error.code();
    }
    return PRAENORA_STATUS_OK;
}

} // namespace

TEST(SdkEigen, MapsAMatrixWithContiguousRows) {
    std::vector<double> values = counted<double>(12);
    const auto field = sdk::as_eigen<double>(sdk::ArrayView(values.data(), {3, 4}));
    ASSERT_EQ(field.rows(), 3);
    ASSERT_EQ(field.cols(), 4);
    EXPECT_EQ(field(2, 1), 9);
    EXPECT_EQ(field.data(), values.data());
    static_assert(std::decay_t<decltype(field)>::IsRowMajor);

    // The map writes to the same memory.
    auto writable = sdk::as_eigen<double>(sdk::ArrayView(values.data(), {3, 4}));
    writable.row(1) *= 10;
    EXPECT_EQ(values[4], 40);
    EXPECT_EQ(values[8], 8);

    // Rows with gaps between them, such as those of a slice of three axes.
    const sdk::ArrayView volume(values.data(), {3, 2, 2});
    const auto front = sdk::as_eigen<double>(sdk::slice(volume, 1, 1));
    ASSERT_EQ(front.rows(), 3);
    ASSERT_EQ(front.cols(), 2);
    EXPECT_EQ(front(2, 0), 10);
    EXPECT_EQ(front(2, 1), 11);
}

TEST(SdkEigen, MapsConstantElements) {
    const std::vector<float> values = counted<float>(6);
    const auto field = sdk::as_eigen<const float>(sdk::ArrayView(values.data(), {2, 3}));
    EXPECT_EQ(field(1, 2), 5);
    static_assert(!std::is_assignable_v<decltype(field(0, 0)), float>);
    static_assert(
        std::is_const_v<std::remove_pointer_t<std::remove_cv_t<decltype(field.data())>>>);
    // A map that could change them is refused.
    const sdk::ArrayView view(values.data(), {2, 3});
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen<float>(view)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen_strided<float>(view)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] {
                  static_cast<void>(sdk::as_eigen_vector<float>(sdk::slice(view, 0, 1)));
              }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
}

TEST(SdkEigen, TakesElementsAtAnyAddressOfTheirType) {
    // More elements than a vector register holds, from one at an address that is a multiple of the
    // element's size only: a map that promised Eigen more would crash.
    std::vector<double> values = counted<double>(129);
    double* const odd = values.data() + (reinterpret_cast<std::uintptr_t>(values.data()) % 16 == 0);
    auto line = sdk::as_eigen_vector<double>(sdk::ArrayView(odd, {128}));
    const double sum = line.sum();
    EXPECT_EQ(sum, odd == values.data() ? 127 * 64 : 129 * 64);
    line *= 2;
    EXPECT_EQ(line.sum(), 2 * sum);
    auto field = sdk::as_eigen<double>(sdk::ArrayView(odd, {2, 64}));
    EXPECT_EQ(field.sum(), 2 * sum);
    field += 1;
    EXPECT_EQ(field.sum(), 2 * sum + 128);
}

TEST(SdkEigen, MapsAnyOtherMatrixWithTwoStrides) {
    std::vector<double> values = counted<double>(24);
    const sdk::ArrayView volume(values.data(), {2, 3, 4});
    // Along the last axis: neither the rows nor the columns are contiguous.
    const sdk::ArrayView last = sdk::slice(volume, 2, 1);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen<double>(last)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    auto field = sdk::as_eigen_strided<double>(last);
    ASSERT_EQ(field.rows(), 2);
    ASSERT_EQ(field.cols(), 3);
    EXPECT_EQ(field(1, 2), 21);
    field(1, 2) = -1;
    EXPECT_EQ(values[21], -1);
    // A transposed matrix, and one backwards.
    const sdk::ArrayView transposed(values.data(), {4, 6}, {8, 32});
    EXPECT_EQ(sdk::as_eigen_strided<double>(transposed)(3, 2), 11);
    const sdk::ArrayView backwards(values.data() + 23, {4, 6}, {-48, -8});
    EXPECT_EQ(sdk::as_eigen_strided<double>(backwards)(0, 0), 23);
    EXPECT_EQ(sdk::as_eigen_strided<double>(backwards)(3, 4), 1);
}

TEST(SdkEigen, MapsAVector) {
    std::vector<std::int32_t> values = counted<std::int32_t>(12);
    const sdk::ArrayView matrix(values.data(), {3, 4});
    auto column = sdk::as_eigen_vector<std::int32_t>(sdk::slice(matrix, 1, 2));
    ASSERT_EQ(column.size(), 3);
    EXPECT_EQ(column(2), 10);
    column.setZero();
    EXPECT_EQ(values[6], 0);
    EXPECT_EQ(values[7], 7);
    EXPECT_EQ(sdk::as_eigen_vector<std::int32_t>(sdk::slice(matrix, 0, 1)).sum(), 4 + 5 + 0 + 7);
}

TEST(SdkEigen, MapsArraysWithoutElementsAndOfOneRow) {
    double none = 0;
    const auto empty = sdk::as_eigen<double>(sdk::ArrayView(&none, {0, 5}));
    EXPECT_EQ(empty.rows(), 0);
    EXPECT_EQ(empty.cols(), 5);
    EXPECT_EQ(sdk::as_eigen_vector<double>(sdk::ArrayView(&none, {0})).size(), 0);
    // The stride of an axis with one element at most says nothing.
    std::vector<double> values = counted<double>(4);
    EXPECT_EQ(sdk::as_eigen<double>(sdk::ArrayView(values.data(), {1, 4}, {3, 8})).sum(), 6);
    EXPECT_EQ(sdk::as_eigen<double>(sdk::ArrayView(values.data(), {4, 1}, {8, 3})).sum(), 6);
    EXPECT_EQ(sdk::as_eigen_strided<double>(sdk::ArrayView(values.data(), {4, 1}, {8, 3})).sum(),
              6);
    EXPECT_EQ(sdk::as_eigen<double>(sdk::ArrayView(values.data(), {4, 0}, {3, 5})).size(), 0);
}

TEST(SdkEigen, RefusesAnArrayThatDoesNotFit) {
    std::vector<double> values(24);
    const sdk::ArrayView matrix(values.data(), {4, 6});
    const sdk::ArrayView volume(values.data(), {2, 3, 4});
    const sdk::ArrayView line(values.data(), {24});
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen<float>(matrix)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen<double>(volume)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen<double>(line)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen_strided<double>(line)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen_vector<double>(matrix)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    // A stride that is no whole number of elements, as that of a member of a struct may be.
    const sdk::ArrayView packed(values.data(), {2}, {12});
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen_vector<double>(packed)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    // Elements that are not where their type may be, as those of a buffer of bytes.
    const std::array<std::uint64_t, 2> shape{2, 2};
    const sdk::ArrayView misplaced(praenora_array_view{
        sizeof(praenora_array_view), PRAENORA_DTYPE_FLOAT64, 2, 0,
        reinterpret_cast<char*>(values.data()) + 4, shape.data(), nullptr});
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen<double>(misplaced)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] { static_cast<void>(sdk::as_eigen_strided<double>(misplaced)); }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(refused([&] {
                  static_cast<void>(sdk::as_eigen_vector<double>(sdk::slice(misplaced, 0, 0)));
              }),
              PRAENORA_STATUS_INVALID_ARGUMENT);
}

// Whether view_of() takes an expression, whose elements must be in memory.
template <class Expression>
constexpr bool in_memory = sdk::detail::is_in_memory<const Expression&>;

TEST(SdkEigen, TellsElementsInMemoryFromComputedOnes) {
    Eigen::ArrayXXd a(2, 2), b(2, 2);
    static_assert(in_memory<Eigen::ArrayXXd>);
    static_assert(in_memory<decltype(a.transpose())>);
    static_assert(in_memory<decltype(a.block(0, 0, 1, 1))>);
    static_assert(!in_memory<decltype(a + b)>);
    static_assert(!in_memory<decltype((a + b).transpose())>);
    static_assert(!in_memory<decltype(a.colwise().sum())>);
}

TEST(SdkEigen, ViewsEigenObjectsInEitherOrder) {
    const Eigen::MatrixXd columns = Eigen::MatrixXd::Random(3, 4);
    const sdk::ArrayView by_column = sdk::view_of(columns);
    EXPECT_EQ(by_column.dtype(), PRAENORA_DTYPE_FLOAT64);
    EXPECT_EQ(by_column.shape(), (Extents{3, 4}));
    EXPECT_EQ(by_column.strides(), (Strides{8, 24}));
    EXPECT_EQ(by_column.data(), columns.data());

    const Eigen::Array<float, 3, 4, Eigen::RowMajor> rows = decltype(rows)::Random();
    EXPECT_EQ(sdk::view_of(rows).shape(), (Extents{3, 4}));
    EXPECT_EQ(sdk::view_of(rows).strides(), (Strides{16, 4}));

    // A vector, in either orientation, is an array with one axis.
    const Eigen::ArrayXcd column = Eigen::ArrayXcd::Random(5);
    EXPECT_EQ(sdk::view_of(column).dtype(), PRAENORA_DTYPE_COMPLEX128);
    EXPECT_EQ(sdk::view_of(column).shape(), (Extents{5}));
    EXPECT_EQ(sdk::view_of(column).strides(), (Strides{16}));
    const Eigen::Array<std::int64_t, 1, Eigen::Dynamic> row = decltype(row)::Zero(7);
    EXPECT_EQ(sdk::view_of(row).shape(), (Extents{7}));

    // Parts of a matrix, and maps.
    EXPECT_EQ(sdk::view_of(columns.row(1)).shape(), (Extents{4}));
    EXPECT_EQ(sdk::view_of(columns.row(1)).strides(), (Strides{24}));
    EXPECT_EQ(sdk::view_of(columns.row(1)).data(), columns.data() + 1);
    EXPECT_EQ(sdk::view_of(columns.block(1, 1, 2, 2)).strides(), (Strides{8, 24}));
    EXPECT_EQ(sdk::view_of(columns.transpose()).shape(), (Extents{4, 3}));
    EXPECT_EQ(sdk::view_of(columns.transpose()).strides(), (Strides{24, 8}));
    EXPECT_EQ(sdk::view_of(columns.array()).data(), columns.data());
    std::vector<double> values(24);
    const sdk::ArrayView volume(values.data(), {2, 3, 4});
    const sdk::ArrayView last = sdk::slice(volume, 2, 1);
    const sdk::ArrayView back = sdk::view_of(sdk::as_eigen_strided<double>(last));
    EXPECT_EQ(back.shape(), last.shape());
    EXPECT_EQ(back.strides(), last.strides());
    EXPECT_EQ(back.data(), last.data());
}

TEST(SdkEigen, HasEigensHalfPrecision) {
    static_assert(sdk::ArrayType<Eigen::half>::dtype == PRAENORA_DTYPE_FLOAT16);
    static_assert(sdk::ArrayType<const Eigen::half>::dtype == PRAENORA_DTYPE_FLOAT16);
    Eigen::Array<Eigen::half, Eigen::Dynamic, 1> values(3);
    values.setConstant(Eigen::half(1.5f));
    const sdk::ArrayView view = sdk::view_of(values);
    EXPECT_EQ(view.dtype(), PRAENORA_DTYPE_FLOAT16);
    EXPECT_EQ(static_cast<float>(sdk::as_eigen_vector<const Eigen::half>(view)(2)), 1.5f);
}
