/**
 * @file yaffs_flashif.c
 * @brief YAFFS NAND driver bridge built on the MTD raw surface.
 *
 * Translates yaffs_dev chunk/block operations into im_mtd_raw_* calls.
 * YAFFS numbers blocks from the partition start; the MTD partition in the
 * context owns the partition-relative view and the chip block offset.
 *
 * @note The current YAFFS configuration uses inband tags, so only the data
 *       page is transferred in practice. Each read obtains the data and its
 *       ECC status under one NAND lock; UNKNOWN aborts the operation while
 *       UNFIXED is returned with YAFFS_OK so YAFFS can ignore the corrupt
 *       chunk according to its own policy.
 */
#include <yaffs_guts.h>

#include <im_mtd_raw.h>
#include <im_log.h>

typedef struct {
    const im_mtd_partition_t *part;
    uint32_t first_block;
    uint32_t pages_per_block;
    uint32_t page_size;
} yaffs_nand_context_t;

static int yaffs_nand_map_block(const yaffs_nand_context_t *context,
                                int block_no,
                                uint32_t *block_out)
{
    if (block_no < (int)context->first_block) {
        return YAFFS_FAIL;
    }

    *block_out = (uint32_t)block_no - context->first_block;
    if (*block_out >= context->part->sector_count) {
        return YAFFS_FAIL;
    }

    return YAFFS_OK;
}

static int yaffs_nand_chunk_decode(struct yaffs_dev *dev,
                                   int nand_chunk,
                                   uint32_t *block_out,
                                   uint32_t *page_out)
{
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;
    uint32_t chunk = (uint32_t)nand_chunk;
    int block_no;

    if (nand_chunk < 0) {
        return YAFFS_FAIL;
    }
    block_no = (int)(chunk / context->pages_per_block);
    if (yaffs_nand_map_block(context, block_no, block_out) != YAFFS_OK) {
        return YAFFS_FAIL;
    }

    *page_out = chunk % context->pages_per_block;

    return YAFFS_OK;
}

static int yaffs_nand_write_chunk(struct yaffs_dev *dev,
                                  int nand_chunk,
                                  const u8 *data,
                                  int data_len,
                                  const u8 *oob,
                                  int oob_len)
{
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;
    uint32_t block;
    uint32_t page;
    error_code_t ret;

    if (dev->read_only) {
        return YAFFS_FAIL;
    }

    if (yaffs_nand_chunk_decode(dev, nand_chunk, &block, &page) != YAFFS_OK) {
        return YAFFS_FAIL;
    }

    if ((data != NULL) && (data_len > 0)) {
        ret = im_mtd_raw_write(context->part,
                               block,
                               page,
                               0U,
                               (uint8_t *)data,
                               (uint32_t)data_len);
        if (ret != IM_OK) {
            return YAFFS_FAIL;
        }
    }

    if ((oob != NULL) && (oob_len > 0)) {
        ret = im_mtd_raw_write(context->part,
                               block,
                               page,
                               context->page_size,
                               (uint8_t *)oob,
                               (uint32_t)oob_len);
        if (ret != IM_OK) {
            return YAFFS_FAIL;
        }
    }

    return YAFFS_OK;
}

static enum yaffs_ecc_result yaffs_nand_ecc_result(uint8_t status_code)
{
    switch (status_code) {
    case 0U:
        return YAFFS_ECC_RESULT_NO_ERROR;
    case 1U:
        return YAFFS_ECC_RESULT_FIXED;
    case 2U:
    case 3U:
        return YAFFS_ECC_RESULT_UNFIXED;
    default:
        return YAFFS_ECC_RESULT_UNKNOWN;
    }
}

static int yaffs_nand_read_chunk(struct yaffs_dev *dev,
                                 int nand_chunk,
                                 u8 *data,
                                 int data_len,
                                 u8 *oob,
                                 int oob_len,
                                 enum yaffs_ecc_result *ecc_result)
{
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;
    uint32_t block;
    uint32_t page;
    uint8_t status_code = 0U;
    error_code_t ret;

    if (ecc_result == NULL) {
        return YAFFS_FAIL;
    }

    *ecc_result = YAFFS_ECC_RESULT_UNKNOWN;
    if (yaffs_nand_chunk_decode(dev, nand_chunk, &block, &page) != YAFFS_OK) {
        return YAFFS_FAIL;
    }

    if ((data == NULL) && (oob == NULL)) {
        return YAFFS_FAIL;
    }

    if ((data != NULL) && (data_len > 0)) {
        ret = im_mtd_raw_read_with_ecc_status(context->part,
                                               block,
                                               page,
                                               0U,
                                               data,
                                               (uint32_t)data_len,
                                               &status_code);
    } else {
        ret = im_mtd_raw_read_with_ecc_status(context->part,
                                               block,
                                               page,
                                               context->page_size,
                                               oob,
                                               (uint32_t)oob_len,
                                               &status_code);
    }
    if (ret != IM_OK) {
        IM_LOGE("yaffs NAND read failed chunk=%d block=%lu page=%u ret=%d",
                nand_chunk,
                (unsigned long)block,
                (unsigned)page,
                (int)ret);
        return YAFFS_FAIL;
    }

    *ecc_result = yaffs_nand_ecc_result(status_code);
    if (*ecc_result == YAFFS_ECC_RESULT_UNKNOWN) {
        IM_LOGE("yaffs NAND ECC state unknown chunk=%d block=%lu page=%u "
                "status=%u",
                nand_chunk,
                (unsigned long)block,
                (unsigned)page,
                (unsigned)status_code);
        return YAFFS_FAIL;
    }

    /* UNFIXED is a completed read with a damaged payload. Preserve the result
     * so YAFFS can ignore the chunk during scan; file reads still reject it. */
    return YAFFS_OK;
}

static int yaffs_nand_erase(struct yaffs_dev *dev, int block_no)
{
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;
    uint32_t block;
    error_code_t ret;

    if (dev->read_only) {
        return YAFFS_FAIL;
    }

    if (yaffs_nand_map_block(context, block_no, &block) != YAFFS_OK) {
        return YAFFS_FAIL;
    }
    ret = im_mtd_raw_erase(context->part, block);

    return (ret == IM_OK) ? YAFFS_OK : YAFFS_FAIL;
}

static int yaffs_nand_mark_bad(struct yaffs_dev *dev, int block_no)
{
    static const uint8_t bad_marker[2] = {0x00U, 0x00U};
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;
    uint32_t block;
    uint32_t page;
    error_code_t ret;

    if (dev->read_only) {
        return YAFFS_FAIL;
    }

    if (yaffs_nand_map_block(context, block_no, &block) != YAFFS_OK) {
        return YAFFS_FAIL;
    }

    /* Factory marks live in the first spare byte of page 0, falling back
     * to page 1; write both so either scan order sees the block as bad. */
    for (page = 0U; page < 2U; page++) {
        ret = im_mtd_raw_write(context->part,
                               block,
                               page,
                               context->page_size,
                               (uint8_t *)bad_marker,
                               1U);
        if (ret != IM_OK) {
            return YAFFS_FAIL;
        }
    }

    return YAFFS_OK;
}

static int yaffs_nand_check_bad(struct yaffs_dev *dev, int block_no)
{
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;
    uint32_t block;
    bool bad = false;
    error_code_t ret;

    if (yaffs_nand_map_block(context, block_no, &block) != YAFFS_OK) {
        return YAFFS_FAIL;
    }
    ret = im_mtd_raw_is_bad_block(context->part, block, &bad);
    if (ret != IM_OK) {
        return YAFFS_FAIL;
    }

    return bad ? YAFFS_FAIL : YAFFS_OK;
}

static int yaffs_nand_initialise(struct yaffs_dev *dev)
{
    (void)dev;

    return YAFFS_OK;
}

static int yaffs_nand_deinitialise(struct yaffs_dev *dev)
{
    yaffs_nand_context_t *context = (yaffs_nand_context_t *)dev->os_context;

    if (context != NULL) {
        yaffsfs_free(context);
        dev->os_context = NULL;
    }

    return YAFFS_OK;
}

error_code_t yaffs_nand_drv_install(struct yaffs_dev *dev,
                                    const im_mtd_partition_t *part)
{
    im_mtd_raw_geometry_t geometry;
    yaffs_nand_context_t *context;
    struct yaffs_driver *driver;
    error_code_t ret;

    if ((dev == NULL) || (part == NULL) || (part->sector_size == 0U)) {
        IM_LOGE("yaffs NAND install: invalid partition geometry");
        return IM_ERR_INVALID_PARAM;
    }
    ret = im_mtd_raw_get_geometry(part->mtd, &geometry);
    if (ret != IM_OK) {
        IM_LOGE("yaffs NAND install: MTD geometry read failed ret=%d", (int)ret);
        return ret;
    }
    if ((geometry.pages_per_block == 0U) || (geometry.page_size == 0U)) {
        IM_LOGE("yaffs NAND install: invalid MTD geometry");
        return IM_ERR_INVALID_PARAM;
    }

    context = (yaffs_nand_context_t *)yaffsfs_malloc(sizeof(*context));
    if (context == NULL) {
        IM_LOGE("yaffs NAND install: context allocation failed");
        return IM_ERR_NO_MEMORY;
    }

    context->part = part;
    context->first_block = part->offset / part->sector_size;
    context->pages_per_block = geometry.pages_per_block;
    context->page_size = geometry.page_size;
    dev->os_context = context;
    driver = &dev->drv;

    driver->drv_write_chunk_fn = yaffs_nand_write_chunk;
    driver->drv_read_chunk_fn = yaffs_nand_read_chunk;
    driver->drv_erase_fn = yaffs_nand_erase;
    driver->drv_mark_bad_fn = yaffs_nand_mark_bad;
    driver->drv_check_bad_fn = yaffs_nand_check_bad;
    driver->drv_initialise_fn = yaffs_nand_initialise;
    driver->drv_deinitialise_fn = yaffs_nand_deinitialise;

    return IM_OK;
}
