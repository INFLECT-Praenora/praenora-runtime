/* The array view: how an n-dimensional array in memory crosses a runtime service's table, as a
 * pointer, a data type, a shape and strides (docs/specs/array-store-service.md, which is
 * normative).
 *
 * A view describes memory and never owns it. The service that hands one out says who releases the
 * memory and until when it lives; a module that passes one keeps the memory until the call
 * returns. The layout is that of a numpy.ndarray and of a strided Eigen map, so either can use the
 * memory as it is.
 *
 * The element with index [i0, i1, ...] is at data + i0 * strides[0] + i1 * strides[1] + ...,
 * strides counting bytes. A stride may be negative or zero, and an extent may be zero.
 *
 * Elements are in the machine's byte order. A bool is one byte, 0 or 1. A complex number is two
 * floating-point numbers, the real part first. A float16 is an IEEE 754 binary16 number.
 *
 * C99 and C++; depends only on <stddef.h> and <stdint.h>. */
#ifndef PRAENORA_SDK_ARRAY_H
#define PRAENORA_SDK_ARRAY_H

#include <stddef.h>
#include <stdint.h>

/* The most axes a view may have. */
#define PRAENORA_ARRAY_MAX_RANK 32u

/* Data types. 0 is none of them, so a view that nobody filled is refused. */
#define PRAENORA_DTYPE_BOOL 1u
#define PRAENORA_DTYPE_INT8 2u
#define PRAENORA_DTYPE_INT16 3u
#define PRAENORA_DTYPE_INT32 4u
#define PRAENORA_DTYPE_INT64 5u
#define PRAENORA_DTYPE_UINT8 6u
#define PRAENORA_DTYPE_UINT16 7u
#define PRAENORA_DTYPE_UINT32 8u
#define PRAENORA_DTYPE_UINT64 9u
#define PRAENORA_DTYPE_FLOAT16 10u
#define PRAENORA_DTYPE_FLOAT32 11u
#define PRAENORA_DTYPE_FLOAT64 12u
#define PRAENORA_DTYPE_COMPLEX64 13u
#define PRAENORA_DTYPE_COMPLEX128 14u

#ifdef __cplusplus
extern "C" {
#endif

typedef struct praenora_array_view {
    /* The size of this struct as the caller compiled it, which the caller sets, also in a view
     * that a function fills: the function then writes only the members this size covers, and sets
     * struct_size to the size of those it filled. A function that is passed a view with members it
     * does not know, of a later minor, refuses it unless they are 0. */
    uint32_t struct_size;
    uint32_t dtype;    /* PRAENORA_DTYPE_* */
    uint32_t rank;     /* the number of axes, 0 to PRAENORA_ARRAY_MAX_RANK */
    uint32_t reserved; /* 0 */
    void* data;        /* the element [0, 0, ...]; may be NULL only when an extent is 0 */
    /* rank extents; may be NULL only when rank is 0. */
    const uint64_t* shape;
    /* rank strides, in bytes. In a view passed to a function, NULL means C-contiguous: the last
     * axis varies fastest and there are no gaps. A view a function filled always has them, unless
     * rank is 0. */
    const int64_t* strides;
} praenora_array_view;

/* Size of the v0.0 view, up to the end of strides: the smallest struct_size a view may have. Frozen
 * at the v0.0 layout. */
#define PRAENORA_ARRAY_VIEW_V0_SIZE                                                                \
    (offsetof(praenora_array_view, strides) + sizeof(((praenora_array_view*)0)->strides))

/* The size of one element in bytes, or 0 for a value that is no data type. */
static inline size_t praenora_dtype_size(uint32_t dtype) {
    switch (dtype) {
    case PRAENORA_DTYPE_BOOL:
    case PRAENORA_DTYPE_INT8:
    case PRAENORA_DTYPE_UINT8:
        return 1;
    case PRAENORA_DTYPE_INT16:
    case PRAENORA_DTYPE_UINT16:
    case PRAENORA_DTYPE_FLOAT16:
        return 2;
    case PRAENORA_DTYPE_INT32:
    case PRAENORA_DTYPE_UINT32:
    case PRAENORA_DTYPE_FLOAT32:
        return 4;
    case PRAENORA_DTYPE_INT64:
    case PRAENORA_DTYPE_UINT64:
    case PRAENORA_DTYPE_FLOAT64:
    case PRAENORA_DTYPE_COMPLEX64:
        return 8;
    case PRAENORA_DTYPE_COMPLEX128:
        return 16;
    default:
        return 0;
    }
}

/* The name of a data type in the documents of the array store service and in Zarr v3, for example
 * "float64"; NULL for a value that is no data type. The returned string is static. */
static inline const char* praenora_dtype_name(uint32_t dtype) {
    switch (dtype) {
    case PRAENORA_DTYPE_BOOL:
        return "bool";
    case PRAENORA_DTYPE_INT8:
        return "int8";
    case PRAENORA_DTYPE_INT16:
        return "int16";
    case PRAENORA_DTYPE_INT32:
        return "int32";
    case PRAENORA_DTYPE_INT64:
        return "int64";
    case PRAENORA_DTYPE_UINT8:
        return "uint8";
    case PRAENORA_DTYPE_UINT16:
        return "uint16";
    case PRAENORA_DTYPE_UINT32:
        return "uint32";
    case PRAENORA_DTYPE_UINT64:
        return "uint64";
    case PRAENORA_DTYPE_FLOAT16:
        return "float16";
    case PRAENORA_DTYPE_FLOAT32:
        return "float32";
    case PRAENORA_DTYPE_FLOAT64:
        return "float64";
    case PRAENORA_DTYPE_COMPLEX64:
        return "complex64";
    case PRAENORA_DTYPE_COMPLEX128:
        return "complex128";
    default:
        return NULL;
    }
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PRAENORA_SDK_ARRAY_H */
