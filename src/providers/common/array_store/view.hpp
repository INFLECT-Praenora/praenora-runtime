// The checks of an array view that a module passes, the filling of one that it gets, and the
// regions of read() and write() (docs/specs/array-store-service.md, "The array view", "read" and
// "create_store, create_array and write").
//
// Internal, C++17 with the module SDK's C headers; never installed.
#ifndef PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_VIEW_HPP
#define PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_VIEW_HPP

#include "array_store/shape.hpp"

#include <praenora/sdk/array.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace praenora::detail::array_store {

// A view that passed the checks. The memory is the module's. The stride of an axis that has no
// second element, which is not checked, is replaced by that of a C-contiguous array, as are strides
// that the view leaves out.
struct SourceView {
    std::uint32_t dtype = 0;
    const char* data = nullptr;
    Extents shape;
    std::vector<std::int64_t> strides; // in bytes
};

// The elements of `view` in `part`, a part of the region of an array that starts at `origin` and
// that the view has the elements of.
SourceView part_of(const SourceView& view, const Extents& origin, const Region& part);

// INVALID_ARGUMENT with details.reason "view" and details.member.
[[noreturn]] void invalid_view(const char* member, const std::string& message);

// Checks everything about `view` that can be told without reading the array's memory: throws a
// Failure (invalid_view()).
SourceView check_view(const praenora_array_view* view);

// Checks the view that read() is to fill, which has a struct_size and nothing else.
void check_out_view(const praenora_array_view* view);

// Fills a view that check_out_view() accepted.
void fill_view(praenora_array_view& view, std::uint32_t dtype, std::uint32_t rank, void* data,
               const std::uint64_t* shape, const std::int64_t* strides) noexcept;

// The region that a read() of an array of the shape `array` names, with its defaults filled in.
Region region_to_read(const std::optional<Extents>& origin, const std::optional<Extents>& shape,
                      const Extents& array);

// The region of the shape `view`, which has as many axes as the array, that a write() names.
Region region_to_write(const std::optional<Extents>& origin, const Extents& view,
                       const Extents& array);

} // namespace praenora::detail::array_store

#endif // PRAENORA_PROVIDERS_COMMON_ARRAY_STORE_VIEW_HPP
