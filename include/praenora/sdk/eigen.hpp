// Praenora module SDK: optional adapters between the array views of praenora/sdk/array_store.hpp
// and Eigen, without copies in either direction.
//
//   const auto field = sdk::as_eigen<double>(buffer.view()); // what a store holds, as an Eigen map
//   result.write("mean", sdk::view_of(mean), {"cell"});      // an Eigen object, as an array
//
// The module brings Eigen, 3.4 or later, with its own build; the SDK neither ships nor finds it,
// and no Eigen type crosses the module's boundary. Only a module that includes this header needs
// it.
//
// Arrays that a store hands out are row-major: work along their rows. Eigen's column-wise
// reductions on such an array (field.colwise().mean()) stride over a whole row for each element;
// adding the rows up one by one is many times faster.
#ifndef PRAENORA_SDK_EIGEN_HPP
#define PRAENORA_SDK_EIGEN_HPP

#include <praenora/sdk/array_store.hpp>

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#if !EIGEN_VERSION_AT_LEAST(3, 4, 0)
#error "praenora/sdk/eigen.hpp needs Eigen 3.4 or later"
#endif

namespace praenora::sdk {

// Eigen's 16-bit floating-point number.
template <> struct ArrayType<Eigen::half> {
    static constexpr std::uint32_t dtype = PRAENORA_DTYPE_FLOAT16;
};

namespace detail {

static_assert(sizeof(Eigen::Index) >= 8,
              "praenora/sdk/eigen.hpp needs an Eigen::Index of 64 bits: do not set "
              "EIGEN_DEFAULT_DENSE_INDEX_TYPE to a smaller type");

template <class T, int Rows, int Columns, int Options>
using EigenElements = std::conditional_t<
    std::is_const_v<T>, const Eigen::Array<std::remove_const_t<T>, Rows, Columns, Options>,
    Eigen::Array<T, Rows, Columns, Options>>;

// The elements of an array of the rank that `function` takes.
template <class T>
T* eigen_data(const ArrayView& view, std::uint32_t rank, const char* function) {
    T* const data = view.data<T>();
    if (view.rank() != rank) {
        throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                    std::string(function) + " needs an array of rank " + std::to_string(rank) +
                        ", not " + std::to_string(view.rank()));
    }
    if (reinterpret_cast<std::uintptr_t>(data) % alignof(T) != 0) {
        throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                    std::string(function) + ": the elements are not aligned as their type is");
    }
    return data;
}

// The stride of `axis` in elements of `size` bytes. That of an axis with one element, or of an
// array without any, leads nowhere: `unused` stands for it.
inline Eigen::Index eigen_stride(const ArrayView& view, std::size_t axis, std::size_t size,
                                 Eigen::Index unused, const char* function) {
    if (view.shape()[axis] == 1 || view.size() == 0) {
        return unused;
    }
    const std::int64_t stride = view.strides()[axis];
    const auto element = static_cast<std::int64_t>(size);
    if (stride % element != 0) {
        throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                    std::string(function) + ": the stride of axis " + std::to_string(axis) +
                        " is no whole number of elements");
    }
    return static_cast<Eigen::Index>(stride / element);
}

inline Eigen::Index eigen_extent(const ArrayView& view, std::size_t axis) {
    return static_cast<Eigen::Index>(view.shape()[axis]);
}

// Whether an Eigen object has its elements in memory, rather than computes them.
template <class Object, class = void> constexpr bool is_in_memory = false;
template <class Object>
constexpr bool is_in_memory<Object, std::void_t<decltype(std::declval<Object>().data()),
                                                decltype(std::declval<Object>().rowStride()),
                                                decltype(std::declval<Object>().colStride())>> =
    true;

} // namespace detail

// A row-major matrix whose rows are contiguous, with or without gaps between them.
template <class T>
using EigenMap =
    Eigen::Map<detail::EigenElements<T, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>,
               Eigen::Unaligned, Eigen::OuterStride<>>;

// A matrix with any strides.
template <class T>
using EigenStridedMap =
    Eigen::Map<detail::EigenElements<T, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>,
               Eigen::Unaligned, Eigen::Stride<Eigen::Dynamic, Eigen::Dynamic>>;

// A vector with any stride.
template <class T>
using EigenVectorMap =
    Eigen::Map<detail::EigenElements<T, Eigen::Dynamic, 1, Eigen::ColMajor>, Eigen::Unaligned,
               Eigen::InnerStride<>>;

// The elements of an array of rank 2 as an Eigen array, in place: rows are axis 0, columns axis 1.
// T is the array's type, or that type with const, which constant elements need; .matrix()
// gives the same elements for linear algebra. The rows must be contiguous, as those of every array
// that StoreReader::read() returns are; as_eigen_strided() takes any other, more slowly. The map
// must not outlive the elements.
template <class T> EigenMap<T> as_eigen(const ArrayView& view) {
    T* const data = detail::eigen_data<T>(view, 2, "as_eigen");
    const Eigen::Index columns = detail::eigen_extent(view, 1);
    if (detail::eigen_stride(view, 1, sizeof(T), 1, "as_eigen") != 1) {
        throw Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                    "as_eigen: the rows are not contiguous; as_eigen_strided takes such an array");
    }
    return EigenMap<T>(data, detail::eigen_extent(view, 0), columns,
                       Eigen::OuterStride<>(
                           detail::eigen_stride(view, 0, sizeof(T), columns, "as_eigen")));
}

// The same for an array of rank 2 with any strides, such as a slice along the last axis.
template <class T> EigenStridedMap<T> as_eigen_strided(const ArrayView& view) {
    T* const data = detail::eigen_data<T>(view, 2, "as_eigen_strided");
    const Eigen::Index columns = detail::eigen_extent(view, 1);
    return EigenStridedMap<T>(
        data, detail::eigen_extent(view, 0), columns,
        Eigen::Stride<Eigen::Dynamic, Eigen::Dynamic>(
            detail::eigen_stride(view, 0, sizeof(T), columns, "as_eigen_strided"),
            detail::eigen_stride(view, 1, sizeof(T), 1, "as_eigen_strided")));
}

// The elements of an array of rank 1 as an Eigen column vector, in place, with any stride.
template <class T> EigenVectorMap<T> as_eigen_vector(const ArrayView& view) {
    T* const data = detail::eigen_data<T>(view, 1, "as_eigen_vector");
    return EigenVectorMap<T>(
        data, detail::eigen_extent(view, 0),
        Eigen::InnerStride<>(detail::eigen_stride(view, 0, sizeof(T), 1, "as_eigen_vector")));
}

// The elements of an Eigen matrix, array, vector, map or block, in place, in either storage order:
// what StoreWriter::write() takes. An object that is a vector at compile time has rank 1, any
// other rank 2, rows first. An expression that Eigen computes is evaluated first, into an object
// that lives until the call that takes the view has returned: view_of((a + b).eval()).
template <class Derived> ArrayView view_of(const Eigen::DenseBase<Derived>& object) {
    using T = typename Derived::Scalar;
    static_assert(detail::is_in_memory<const Derived&>,
                  "the expression has no elements in memory: evaluate it first, with .eval()");
    const Derived& dense = object.derived();
    constexpr auto size = static_cast<std::int64_t>(sizeof(T));
    const auto extent = [](Eigen::Index count) { return static_cast<std::uint64_t>(count); };
    if constexpr (Derived::IsVectorAtCompileTime) {
        return ArrayView(dense.data(), {extent(dense.size())}, {dense.innerStride() * size});
    } else {
        return ArrayView(dense.data(), {extent(dense.rows()), extent(dense.cols())},
                         {dense.rowStride() * size, dense.colStride() * size});
    }
}

} // namespace praenora::sdk

#endif // PRAENORA_SDK_EIGEN_HPP
