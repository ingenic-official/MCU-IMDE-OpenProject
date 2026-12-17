#include "im_cache.h"

#include "base.h"
#include "csr.h"
#include "im_config.h"
#include "v1_cpu.h"

#include <malloc.h>

#define IM_CACHE_MIMPID_FALLBACK           0x002C4400UL
#define IM_CACHE_MIMPID_ICACHE_SIZE_BIT    10U
#define IM_CACHE_MIMPID_ICACHE_LINE_BIT    12U
#define IM_CACHE_MIMPID_ICACHE_WAYS_BIT    13U
#define IM_CACHE_MIMPID_DCACHE_SIZE_BIT    14U
#define IM_CACHE_MIMPID_DCACHE_LINE_BIT    16U
#define IM_CACHE_MIMPID_DCACHE_WAYS_BIT    17U
#define IM_CACHE_MIMPID_L2_SIZE_BIT        18U
#define IM_CACHE_MIMPID_L2_LINE_BIT        21U
#define IM_CACHE_MIMPID_L2_WAYS_BIT        22U
#define IM_CACHE_KIB                       1024U

typedef struct {
    uint32_t size_bytes;
    uint32_t line_size;
    uint32_t ways;
    uint32_t sets;
    uint32_t way_size;
} im_cache_desc_t;

static im_cache_desc_t s_im_cache_icache;
static im_cache_desc_t s_im_cache_dcache;
static im_cache_desc_t s_im_cache_l2cache;
static bool s_im_cache_initialized;

static bool im_cache_is_power_of_two(uint32_t value)
{
    return (value != 0U) && ((value & (value - 1U)) == 0U);
}

static uint32_t im_cache_get_bits(uintptr_t value,
                                  uint32_t offset,
                                  uint32_t width)
{
    return (uint32_t)((value >> offset) & ((1UL << width) - 1UL));
}

static uint32_t im_cache_decode_line_size(uint32_t raw_value)
{
    return (raw_value == 0U) ? 32U : 64U;
}

static uint32_t im_cache_decode_ways(uint32_t raw_value)
{
    return (raw_value == 0U) ? 8U : 16U;
}

static uint32_t im_cache_decode_l1_size_kib(uint32_t raw_value)
{
    switch (raw_value) {
    case 0U:
        return 8U;
    case 1U:
        return 16U;
    case 2U:
        return 32U;
    default:
        return 0U;
    }
}

static uint32_t im_cache_decode_l2_size_kib(uint32_t raw_value)
{
    switch (raw_value) {
    case 1U:
        return 32U;
    case 2U:
        return 64U;
    case 3U:
        return 128U;
    case 4U:
        return 256U;
    case 5U:
        return 512U;
    case 6U:
        return 1024U;
    default:
        return 0U;
    }
}

static void im_cache_desc_init(im_cache_desc_t *desc,
                               uint32_t size_kib,
                               uint32_t line_size,
                               uint32_t ways)
{
    desc->size_bytes = size_kib * IM_CACHE_KIB;
    desc->line_size = line_size;
    desc->ways = ways;
    desc->sets = 0U;
    desc->way_size = 0U;

    if ((desc->size_bytes == 0U) || (line_size == 0U) || (ways == 0U)) {
        return;
    }

    desc->sets = desc->size_bytes / (line_size * ways);
    desc->way_size = desc->sets * line_size;
}

static void im_cache_desc_disable(im_cache_desc_t *desc)
{
    desc->size_bytes = 0U;
    desc->line_size = 0U;
    desc->ways = 0U;
    desc->sets = 0U;
    desc->way_size = 0U;
}

static bool im_cache_desc_is_valid(const im_cache_desc_t *desc)
{
    if (desc->size_bytes == 0U) {
        return true;
    }

    if (!im_cache_is_power_of_two(desc->line_size) ||
        (desc->ways == 0U) ||
        (desc->sets == 0U) ||
        (desc->way_size == 0U)) {
        return false;
    }

    return (desc->sets * desc->line_size * desc->ways) == desc->size_bytes;
}

static void im_cache_validate_geometry(void)
{
    if (!im_cache_desc_is_valid(&s_im_cache_icache)) {
        im_cache_desc_disable(&s_im_cache_icache);
    }

    if (!im_cache_desc_is_valid(&s_im_cache_dcache)) {
        im_cache_desc_disable(&s_im_cache_dcache);
    }

    if (!im_cache_desc_is_valid(&s_im_cache_l2cache)) {
        im_cache_desc_disable(&s_im_cache_l2cache);
    }
}

static uintptr_t im_cache_align_down(uintptr_t value, uint32_t alignment)
{
    return value & ~((uintptr_t)alignment - 1UL);
}

static uintptr_t im_cache_align_up(uintptr_t value, uint32_t alignment)
{
    return im_cache_align_down(value + (uintptr_t)alignment - 1UL, alignment);
}

static uintptr_t im_cache_range_end(uintptr_t start, size_t size_bytes)
{
    uintptr_t end;

    end = start + (uintptr_t)size_bytes;
    if (end < start) {
        return ~(uintptr_t)0;
    }

    return end;
}

static void im_cache_l1_civa_dcache(uintptr_t address)
{
    __asm__ volatile("csrrw x0, 0x800, %0" : : "r"(address) : "memory");
}

static void im_cache_l1_civa_icache(uintptr_t address)
{
    __asm__ volatile("csrrw x0, 0x801, %0" : : "r"(address) : "memory");
}

static void im_cache_l2_civa(uintptr_t address)
{
    __asm__ volatile("csrrw x0, 0x5c2, %0" : : "r"(address) : "memory");
}

static void im_cache_cisw_dcache(uintptr_t set_way)
{
    __asm__ volatile("csrrw x0, 0x5c4, %0" : : "r"(set_way) : "memory");
}

static void im_cache_cisw_icache(uintptr_t set_way)
{
    __asm__ volatile("csrrw x0, 0x5c5, %0" : : "r"(set_way) : "memory");
}

static void im_cache_cisw_l2cache(uintptr_t set_way)
{
    __asm__ volatile("csrrw x0, 0x5c6, %0" : : "r"(set_way) : "memory");
}

static void im_cache_sync_io(void)
{
    __asm__ volatile("csrrw x0, 0x802, x0" : : : "memory");
}

static void im_cache_sync_ic(void)
{
    __asm__ volatile("csrrw x0, 0x803, x0" : : : "memory");
}

static void im_cache_dcache_prefetch_line(uintptr_t address)
{
    __asm__ volatile("csrrw x0, 0x808, %0" : : "r"(address) : "memory");
}

static size_t im_cache_line_size_get(const im_cache_desc_t *primary,
                                     const im_cache_desc_t *secondary)
{
    uint32_t line_size;

    sys_cache_init();

    line_size = (primary->size_bytes != 0U) ? primary->line_size : 0U;
    if ((secondary != NULL) && (secondary->size_bytes != 0U) &&
        (secondary->line_size > line_size)) {
        line_size = secondary->line_size;
    }

    return (line_size != 0U) ? (size_t)line_size : 32U;
}

static void im_cache_range_op(const im_cache_desc_t *desc,
                              uintptr_t start,
                              uintptr_t end,
                              void (*line_op)(uintptr_t))
{
    uintptr_t address;
    uintptr_t aligned_end;

    if ((desc->size_bytes == 0U) || (desc->line_size == 0U) ||
        (line_op == NULL) || (end <= start)) {
        return;
    }

    address = im_cache_align_down(start, desc->line_size);
    aligned_end = end;
    if (aligned_end != ~(uintptr_t)0) {
        aligned_end = im_cache_align_up(aligned_end, desc->line_size);
    }

    while (address < aligned_end) {
        line_op(address);
        if (address > (~(uintptr_t)0 - desc->line_size)) {
            break;
        }
        address += desc->line_size;
    }
}

static void im_cache_all_op(const im_cache_desc_t *desc,
                            void (*line_op)(uintptr_t))
{
    uintptr_t address;
    uintptr_t end;

    if ((desc->size_bytes == 0U) || (desc->line_size == 0U) ||
        (line_op == NULL)) {
        return;
    }

    address = SRAM_BASE;
    end = SRAM_BASE + (uintptr_t)desc->size_bytes;
    while (address < end) {
        line_op(address);
        address += desc->line_size;
    }
}

void sys_cache_init(void)
{
    uintptr_t mimpid;

    if (s_im_cache_initialized) {
        return;
    }

    mimpid = v1_cpu_read_mimpid();
    if (mimpid == 0UL) {
        mimpid = IM_CACHE_MIMPID_FALLBACK;
    }

    im_cache_desc_init(&s_im_cache_icache,
                       im_cache_decode_l1_size_kib(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_ICACHE_SIZE_BIT,
                                             2U)),
                       im_cache_decode_line_size(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_ICACHE_LINE_BIT,
                                             1U)),
                       im_cache_decode_ways(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_ICACHE_WAYS_BIT,
                                             1U)));
    im_cache_desc_init(&s_im_cache_dcache,
                       im_cache_decode_l1_size_kib(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_DCACHE_SIZE_BIT,
                                             2U)),
                       im_cache_decode_line_size(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_DCACHE_LINE_BIT,
                                             1U)),
                       im_cache_decode_ways(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_DCACHE_WAYS_BIT,
                                             1U)));
    im_cache_desc_init(&s_im_cache_l2cache,
                       im_cache_decode_l2_size_kib(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_L2_SIZE_BIT,
                                             3U)),
                       im_cache_decode_line_size(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_L2_LINE_BIT,
                                             1U)),
                       im_cache_decode_ways(
                           im_cache_get_bits(mimpid,
                                             IM_CACHE_MIMPID_L2_WAYS_BIT,
                                             1U)));
    im_cache_validate_geometry();

    s_im_cache_initialized = true;
}

size_t sys_cache_data_line_size_get(void)
{
    return im_cache_line_size_get(&s_im_cache_dcache, &s_im_cache_l2cache);
}

size_t sys_cache_inst_line_size_get(void)
{
    return im_cache_line_size_get(&s_im_cache_icache, NULL);
}

void sys_cache_clean_all(void)
{
    /*
     * Due to the current SoC/CPU cache CSR capability limits on G32S10,
     * whole-cache data-cache maintenance is exposed in hardware only as one
     * clean+invalidate class primitive. The clean/invalidate/all variants below
     * therefore share that same whole-cache maintenance path for data cache and
     * L2 cache.
     */
    sys_cache_init();
    im_cache_all_op(&s_im_cache_dcache, im_cache_cisw_dcache);
    im_cache_all_op(&s_im_cache_l2cache, im_cache_cisw_l2cache);
    im_cache_sync_io();
    v1_cpu_fence_rw_rw();
}

void sys_cache_invalidate_all(void)
{
    sys_cache_init();
    sys_cache_clean_all();
    im_cache_all_op(&s_im_cache_icache, im_cache_cisw_icache);
    im_cache_sync_ic();
    v1_cpu_fence_i();
}

void sys_cache_clean_invalidate_all(void)
{
    sys_cache_invalidate_all();
}

void sys_cache_data_clean_all(void)
{
    sys_cache_clean_all();
}

void sys_cache_data_invalidate_all(void)
{
    sys_cache_data_clean_all();
}

void sys_cache_data_clean_invalidate_all(void)
{
    sys_cache_data_invalidate_all();
}

void sys_cache_inst_invalidate_all(void)
{
    sys_cache_init();
    im_cache_all_op(&s_im_cache_icache, im_cache_cisw_icache);
    im_cache_sync_ic();
    v1_cpu_fence_i();
}

void sys_cache_data_clean_by_range(uintptr_t start, uintptr_t end)
{
    if (end <= start) {
        return;
    }

    /*
     * Due to the current SoC/CPU cache CSR capability limits on G32S10,
     * address/range-based data-cache maintenance is exposed in hardware only
     * as one clean+invalidate class primitive. The clean/invalidate/
     * clean_invalidate variants below therefore share the same line-based
     * maintenance path for data cache and L2 cache.
     */
    sys_cache_init();
    im_cache_range_op(&s_im_cache_dcache, start, end, im_cache_l1_civa_dcache);
    im_cache_range_op(&s_im_cache_l2cache, start, end, im_cache_l2_civa);
    im_cache_sync_io();
    v1_cpu_fence_rw_rw();
}

void sys_cache_data_clean_by_addr(const void *address, size_t size_bytes)
{
    uintptr_t start;
    uintptr_t end;

    if ((address == NULL) || (size_bytes == 0U)) {
        return;
    }

    start = (uintptr_t)address;
    end = im_cache_range_end(start, size_bytes);
    sys_cache_data_clean_by_range(start, end);
}

void sys_cache_data_invalidate_by_range(uintptr_t start, uintptr_t end)
{
    sys_cache_data_clean_by_range(start, end);
}

void sys_cache_data_invalidate_by_addr(const void *address, size_t size_bytes)
{
    uintptr_t start;
    uintptr_t end;

    if ((address == NULL) || (size_bytes == 0U)) {
        return;
    }

    start = (uintptr_t)address;
    end = im_cache_range_end(start, size_bytes);
    sys_cache_data_invalidate_by_range(start, end);
}

void sys_cache_data_clean_invalidate_by_range(uintptr_t start, uintptr_t end)
{
    sys_cache_data_clean_by_range(start, end);
}

void sys_cache_data_clean_invalidate_by_addr(const void *address,
                                            size_t size_bytes)
{
    uintptr_t start;
    uintptr_t end;

    if ((address == NULL) || (size_bytes == 0U)) {
        return;
    }

    start = (uintptr_t)address;
    end = im_cache_range_end(start, size_bytes);
    sys_cache_data_clean_invalidate_by_range(start, end);
}

void sys_cache_data_clean_rects_by_addr(const im_cache_rect_t *rects,
                                       size_t count)
{
    bool maintained = false;

    if ((rects == NULL) || (count == 0U)) {
        return;
    }

    sys_cache_init();
    for (size_t index = 0U; index < count; index++) {
        const im_cache_rect_t *rect = &rects[index];
        uintptr_t row_start;
        uintptr_t last_start;

        if ((rect->address == NULL) || (rect->stride_bytes == 0U) ||
            (rect->row_bytes == 0U) || (rect->row_count == 0U) ||
            (rect->row_bytes > rect->stride_bytes)) {
            continue;
        }

        row_start = (uintptr_t)rect->address;
        if (rect->row_count > 1U) {
            const size_t last_row = rect->row_count - 1U;

            if (rect->stride_bytes >
                ((~(uintptr_t)0) - row_start) / last_row) {
                continue;
            }
            last_start = row_start + last_row * rect->stride_bytes;
        } else {
            last_start = row_start;
        }
        if (last_start > (~(uintptr_t)0) - rect->row_bytes) {
            continue;
        }

        for (size_t row = 0U; row < rect->row_count; row++) {
            const uintptr_t row_end =
                im_cache_range_end(row_start, rect->row_bytes);

            /*
             * im_cache_range_op() only issues per-line CIVA operations. All
             * rows and rectangles are completed before the single SYNC_IO and
             * CPU fence below.
             */
            im_cache_range_op(&s_im_cache_dcache, row_start, row_end,
                              im_cache_l1_civa_dcache);
            im_cache_range_op(&s_im_cache_l2cache, row_start, row_end,
                              im_cache_l2_civa);
            if ((row + 1U) < rect->row_count) {
                row_start += rect->stride_bytes;
            }
        }
        maintained = true;
    }

    if (maintained) {
        im_cache_sync_io();
        v1_cpu_fence_rw_rw();
    }
}

void sys_cache_inst_invalidate_by_range(uintptr_t start, uintptr_t end)
{
    if (end <= start) {
        return;
    }

    sys_cache_init();
    im_cache_range_op(&s_im_cache_icache, start, end, im_cache_l1_civa_icache);
    im_cache_sync_ic();
    v1_cpu_fence_i();
}

void sys_cache_inst_invalidate_by_addr(const void *address, size_t size_bytes)
{
    uintptr_t start;
    uintptr_t end;

    if ((address == NULL) || (size_bytes == 0U)) {
        return;
    }

    start = (uintptr_t)address;
    end = im_cache_range_end(start, size_bytes);
    sys_cache_inst_invalidate_by_range(start, end);
}

void sys_cache_data_prefetch_by_range(uintptr_t start, uintptr_t end)
{
    uintptr_t iter;
    uint32_t line_size;

    if (end <= start) {
        return;
    }

    sys_cache_init();
    if (s_im_cache_dcache.size_bytes == 0U) {
        return;
    }

    line_size = s_im_cache_dcache.line_size;
    iter = im_cache_align_down(start, line_size);
    if (end != ~(uintptr_t)0) {
        end = im_cache_align_up(end, line_size);
    }

    while (iter < end) {
        im_cache_dcache_prefetch_line(iter);
        if (iter > (~(uintptr_t)0 - line_size)) {
            break;
        }
        iter += line_size;
    }
}

void sys_cache_data_prefetch_by_addr(const void *address, size_t size_bytes)
{
    uintptr_t start;
    uintptr_t end;

    if ((address == NULL) || (size_bytes == 0U)) {
        return;
    }

    start = (uintptr_t)address;
    end = im_cache_range_end(start, size_bytes);
    sys_cache_data_prefetch_by_range(start, end);
}

void *sys_cache_aligned_malloc(size_t size_bytes)
{
    if (size_bytes == 0U) {
        return NULL;
    }

    return memalign(sys_cache_data_line_size_get(), size_bytes);
}

void *sys_cache_legacy_aligned_malloc(size_t size_bytes)
{
    size_t line_size;
    size_t alloc_size;

    if (size_bytes == 0U) {
        return NULL;
    }

    line_size = sys_cache_data_line_size_get();
    alloc_size = im_cache_align_up(size_bytes, (uint32_t)line_size);
    return memalign(line_size, alloc_size);
}

void sys_cache_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }

    free(ptr);
}
