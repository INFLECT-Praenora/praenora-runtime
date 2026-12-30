#include "array_store/view.hpp"

#include "array_store/failure.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>

namespace praenora::detail::array_store {

namespace {

using Pointer = json::json_pointer;

// No minor of the service has a larger view: a struct_size beyond it is not one.
constexpr std::size_t kMaxViewSize = 4096;

std::uint32_t known_size(const praenora_array_view& view) noexcept {
    return std::min(view.struct_size, static_cast<std::uint32_t>(sizeof view));
}

void check_size_of_struct(const praenora_array_view& view) {
    if (view.struct_size < PRAENORA_ARRAY_VIEW_V0_SIZE || view.struct_size > kMaxViewSize) {
        invalid_view("struct_size", "struct_size is not the size of a view");
    }
}

// The members of a later minor, which this provider does not know, must be zero: one that says
// something is refused, not ignored.
void check_later_members(const praenora_array_view& view) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&view);
    if (std::any_of(bytes + known_size(view), bytes + view.struct_size,
                    [](unsigned char byte) { return byte != 0; })) {
        invalid_view("struct_size", "the view has members that the provider does not know, and "
                                    "they are not 0");
    }
}

// The alignment of an element: its size, or for a complex number that of its part.
std::size_t alignment(std::uint32_t dtype) noexcept {
    const std::size_t size = praenora_dtype_size(dtype);
    return dtype == PRAENORA_DTYPE_COMPLEX64 || dtype == PRAENORA_DTYPE_COMPLEX128 ? size / 2
                                                                                   : size;
}

// The strides of the axes that are longer than 1, in an array that has elements: whole multiples
// of the alignment, and no byte of an element further than 2^63 - 1 from `data`.
void check_strides(const Extents& shape, const std::int64_t* strides, std::size_t item,
                   std::size_t align) {
    constexpr std::uint64_t kMost = std::numeric_limits<std::int64_t>::max();
    std::uint64_t above = item, below = 0; // the bytes from `data` up and down
    for (std::size_t axis = 0; axis < shape.size(); ++axis) {
        if (shape[axis] <= 1) {
            continue;
        }
        const std::int64_t stride = strides[axis];
        // The magnitude of the lowest stride does not fit an std::int64_t.
        const auto bits = static_cast<std::uint64_t>(stride);
        const std::uint64_t size = stride < 0 ? std::uint64_t{0} - bits : bits;
        if (size % align != 0) {
            invalid_view("strides", "the stride of axis " + std::to_string(axis) +
                                        " is not a multiple of " + std::to_string(align));
        }
        std::uint64_t& reach = stride < 0 ? below : above;
        const std::uint64_t steps = shape[axis] - 1;
        if (size > kMost / steps || size * steps > kMost - reach) {
            invalid_view("strides", "the strides lead further than 2^63 - 1 bytes");
        }
        reach += size * steps;
    }
}

Extents origin_or_zero(const std::optional<Extents>& origin, std::size_t rank) {
    if (!origin) {
        return Extents(rank, 0);
    }
    if (origin->size() != rank) {
        invalid(Pointer("/origin"), "/origin does not have one entry for each of the array's " +
                                        std::to_string(rank) + " axes");
    }
    return *origin;
}

} // namespace

void invalid_view(const char* member, const std::string& message) {
    fail(PRAENORA_STATUS_INVALID_ARGUMENT, "the view is not valid: " + message,
         {{"reason", "view"}, {"member", member}});
}

SourceView check_view(const praenora_array_view* view) {
    if (view == nullptr) {
        fail(PRAENORA_STATUS_INVALID_ARGUMENT, "the view is NULL", {{"reason", "view"}});
    }
    check_size_of_struct(*view);
    check_later_members(*view);
    if (view->reserved != 0) {
        invalid_view("reserved", "reserved is not 0");
    }
    const std::size_t item = praenora_dtype_size(view->dtype);
    if (item == 0) {
        invalid_view("dtype", "dtype is no data type");
    }
    if (view->rank > PRAENORA_ARRAY_MAX_RANK) {
        invalid_view("rank", "rank is more than " + std::to_string(PRAENORA_ARRAY_MAX_RANK));
    }
    if (view->shape == nullptr && view->rank != 0) {
        invalid_view("shape", "shape is NULL");
    }
    SourceView result;
    result.dtype = view->dtype;
    result.data = static_cast<const char*>(view->data);
    if (view->rank != 0) {
        result.shape.assign(view->shape, view->shape + view->rank);
    }
    if (!byte_span(result.shape, item)) {
        invalid_view("shape", "the array spans more than 2^63 - 1 bytes");
    }
    const bool empty = element_count(result.shape) == std::uint64_t{0};
    const std::size_t align = alignment(view->dtype);
    result.strides = contiguous_strides(result.shape, item);
    if (!empty) {
        if (view->strides != nullptr) {
            check_strides(result.shape, view->strides, item, align);
            for (std::size_t axis = 0; axis < result.shape.size(); ++axis) {
                if (result.shape[axis] > 1) {
                    result.strides[axis] = view->strides[axis];
                }
            }
        }
        if (view->data == nullptr) {
            invalid_view("data", "data is NULL");
        }
        if (reinterpret_cast<std::uintptr_t>(view->data) % align != 0) {
            invalid_view("data", "data is not at a multiple of " + std::to_string(align));
        }
    }
    return result;
}

void check_out_view(const praenora_array_view* view) {
    if (view == nullptr) {
        fail(PRAENORA_STATUS_INVALID_ARGUMENT, "the view to fill is NULL", {{"reason", "view"}});
    }
    check_size_of_struct(*view);
}

void fill_view(praenora_array_view& view, std::uint32_t dtype, std::uint32_t rank, void* data,
               const std::uint64_t* shape, const std::int64_t* strides) noexcept {
    // Every member of this provider's view is one of the first minor, which check_out_view() found
    // room for.
    view.struct_size = static_cast<std::uint32_t>(PRAENORA_ARRAY_VIEW_V0_SIZE);
    view.dtype = dtype;
    view.rank = rank;
    view.reserved = 0;
    view.data = data;
    view.shape = shape;
    view.strides = strides;
}

Region region_to_read(const std::optional<Extents>& origin, const std::optional<Extents>& shape,
                      const Extents& array) {
    Region region{origin_or_zero(origin, array.size()), {}};
    for (std::size_t axis = 0; axis < array.size(); ++axis) {
        if (region.origin[axis] > array[axis]) {
            const Pointer pointer = Pointer("/origin") / axis;
            invalid(pointer, pointer.to_string() + " lies outside the array, whose extent is " +
                                 std::to_string(array[axis]));
        }
    }
    if (!shape) {
        for (std::size_t axis = 0; axis < array.size(); ++axis) {
            region.shape.push_back(array[axis] - region.origin[axis]);
        }
        return region;
    }
    if (shape->size() != array.size()) {
        invalid(Pointer("/shape"), "/shape does not have one entry for each of the array's " +
                                       std::to_string(array.size()) + " axes");
    }
    for (std::size_t axis = 0; axis < array.size(); ++axis) {
        if ((*shape)[axis] > array[axis] - region.origin[axis]) {
            const Pointer pointer = Pointer("/shape") / axis;
            invalid(pointer, pointer.to_string() + " leads beyond the array, whose extent is " +
                                 std::to_string(array[axis]));
        }
    }
    region.shape = *shape;
    return region;
}

Region region_to_write(const std::optional<Extents>& origin, const Extents& view,
                       const Extents& array) {
    Region region{origin_or_zero(origin, array.size()), view};
    for (std::size_t axis = 0; axis < array.size(); ++axis) {
        if (region.origin[axis] > array[axis] || view[axis] > array[axis] - region.origin[axis]) {
            invalid(Pointer("/origin"),
                    "the view's region leads beyond the array on axis " + std::to_string(axis) +
                        ", whose extent is " + std::to_string(array[axis]));
        }
    }
    return region;
}

SourceView part_of(const SourceView& view, const Extents& origin, const Region& part) {
    return {view.dtype, view.data + byte_offset(part.origin, origin, view.strides), part.shape,
            view.strides};
}

} // namespace praenora::detail::array_store
