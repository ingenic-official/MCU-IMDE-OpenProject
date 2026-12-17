/**
 * @file im_cache.h
 * @brief Public cache maintenance API for DMA, device-visible buffers, and executable memory.
 */
#ifndef IM_CACHE_H
#define IM_CACHE_H

#include "im_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief One strided, two-dimensional data-cache maintenance rectangle.
 *
 * @c address points to the first byte of the first row. Each following row
 * starts @c stride_bytes later and contains @c row_bytes valid bytes.
 */
typedef struct {
    const void *address;
    size_t stride_bytes;
    size_t row_bytes;
    size_t row_count;
} im_cache_rect_t;

/**
 * @brief Conservative compile-time cache-line alignment for static buffers.
 *
 * Runtime line-size getters may return a smaller active value on a given SoC
 * configuration. Use this maximum value when a compile-time alignment constant
 * is required.
 */
#define IM_CACHE_MAX_LINE_SIZE_BYTES  64U

/**
 * @brief Get the effective data-cache maintenance line size in bytes.
 * @return Data-cache line size in bytes.
 */
size_t sys_cache_data_line_size_get(void);

/**
 * @brief Get the effective instruction-cache maintenance line size in bytes.
 * @return Instruction-cache line size in bytes.
 */
size_t sys_cache_inst_line_size_get(void);

/**
 * @brief Initialize cached hardware cache geometry.
 *
 * Most callers do not need to call this explicitly because maintenance APIs
 * initialize lazily.
 */
void sys_cache_init(void);

/**
 * @brief Clean all data-cache levels and the L2 cache.
 */
void sys_cache_clean_all(void);

/**
 * @brief Clean all data-cache levels and the L2 cache, then invalidate all instruction-cache levels.
 */
void sys_cache_invalidate_all(void);

/**
 * @brief Clean and invalidate all cache levels.
 * @note This API follows the legacy whole-cache behavior: it first performs the
 * data-cache/L2-cache whole-cache maintenance path and then invalidates the
 * instruction cache.
 */
void sys_cache_clean_invalidate_all(void);

/**
 * @brief Clean all data-cache levels.
 */
void sys_cache_data_clean_all(void);

/**
 * @brief Invalidate all data-cache levels.
 */
void sys_cache_data_invalidate_all(void);

/**
 * @brief Clean and invalidate all data-cache levels.
 */
void sys_cache_data_clean_invalidate_all(void);

/**
 * @brief Invalidate all instruction-cache levels.
 */
void sys_cache_inst_invalidate_all(void);

/**
 * @brief Clean data-cache lines covering one half-open address range.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input range.
 * @param start Inclusive start address.
 * @param end Exclusive end address.
 */
void sys_cache_data_clean_by_range(uintptr_t start, uintptr_t end);

/**
 * @brief Clean data-cache lines covering one address span.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input span.
 * @param address Start address.
 * @param size_bytes Span size in bytes.
 */
void sys_cache_data_clean_by_addr(const void *address, size_t size_bytes);

/**
 * @brief Invalidate data-cache lines covering one half-open address range.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input range.
 * @param start Inclusive start address.
 * @param end Exclusive end address.
 */
void sys_cache_data_invalidate_by_range(uintptr_t start, uintptr_t end);

/**
 * @brief Invalidate data-cache lines covering one address span.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input span.
 * @param address Start address.
 * @param size_bytes Span size in bytes.
 */
void sys_cache_data_invalidate_by_addr(const void *address, size_t size_bytes);

/**
 * @brief Clean and invalidate data-cache lines covering one half-open address range.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input range.
 * @param start Inclusive start address.
 * @param end Exclusive end address.
 */
void sys_cache_data_clean_invalidate_by_range(uintptr_t start, uintptr_t end);

/**
 * @brief Clean and invalidate data-cache lines covering one address span.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input span.
 * @param address Start address.
 * @param size_bytes Span size in bytes.
 */
void sys_cache_data_clean_invalidate_by_addr(const void *address,
                                            size_t size_bytes);

/**
 * @brief Clean data-cache lines covering one or more strided rectangles.
 * @note Rows are maintained independently, so bytes between @c row_bytes and
 * @c stride_bytes are not touched. Cache-line expansion can overlap only the
 * two cache lines immediately surrounding each row.
 * @note G32S10 exposes address CIVA (clean and invalidate) as its range-class
 * primitive, so this operation also has clean+invalidate semantics.
 * @param rects Array of rectangle descriptors.
 * @param count Number of descriptors in @p rects.
 */
void sys_cache_data_clean_rects_by_addr(const im_cache_rect_t *rects,
                                       size_t count);

/**
 * @brief Invalidate instruction-cache lines covering one half-open address range.
 * @note The covered region is internally expanded to instruction-cache-line
 * boundaries. Callers do not need to pre-align the input range.
 * @param start Inclusive start address.
 * @param end Exclusive end address.
 */
void sys_cache_inst_invalidate_by_range(uintptr_t start, uintptr_t end);

/**
 * @brief Invalidate instruction-cache lines covering one address span.
 * @note The covered region is internally expanded to instruction-cache-line
 * boundaries. Callers do not need to pre-align the input span.
 * @param address Start address.
 * @param size_bytes Span size in bytes.
 */
void sys_cache_inst_invalidate_by_addr(const void *address, size_t size_bytes);

/**
 * @brief Prefetch data-cache lines covering one half-open address range.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input range.
 * @param start Inclusive start address.
 * @param end Exclusive end address.
 */
void sys_cache_data_prefetch_by_range(uintptr_t start, uintptr_t end);

/**
 * @brief Prefetch data-cache lines covering one address span.
 * @note The covered region is internally expanded to data-cache-line
 * boundaries. Callers do not need to pre-align the input span.
 * @param address Start address.
 * @param size_bytes Span size in bytes.
 * @note This is a performance hint and not a correctness primitive.
 */
void sys_cache_data_prefetch_by_addr(const void *address, size_t size_bytes);

/**
 * @brief Allocate one buffer with legacy cache-line alignment semantics.
 * @param size_bytes Requested allocation size in bytes.
 * @return Cache-line-aligned pointer on success, otherwise NULL.
 * @note Both the returned pointer and allocation span are aligned to the
 * legacy cache-line size.
 */
void *sys_cache_legacy_aligned_malloc(size_t size_bytes);

/**
 * @brief Allocate one buffer aligned to the effective data-cache line size.
 * @param size_bytes Allocation size in bytes.
 * @return Cache-line-aligned pointer on success, otherwise NULL.
 * @note This is a convenience wrapper around the platform allocation backend.
 */
void *sys_cache_aligned_malloc(size_t size_bytes);

/**
 * @brief Free one buffer allocated by sys_cache_aligned_malloc().
 * @param ptr Buffer pointer returned by sys_cache_aligned_malloc().
 */
void sys_cache_free(void *ptr);

#ifdef __cplusplus
}
#endif

#endif /* IM_CACHE_H */
