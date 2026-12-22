/**
 * @file im_mtd_raw.c
 * @brief NAND raw surface of the MTD layer.
 *
 * Partition-scoped page/block operations for flash-native file systems.
 * im_mtd_raw_attach() builds the partition table from the NAND Burner
 * parameter block with block granularity: offsets and sizes keep byte
 * units, sector_size stores the erase block size and sector_count the
 * number of erase blocks.
 */
#include "im_mtd_raw.h"

#include "im_check.h"
#include "im_sfc_nand.h"

static uint32_t im_mtd_raw_block_size(const im_sfc_nand_t *nand)
{
    return nand->flash_info.page_size * nand->flash_info.pages_per_block;
}

error_code_t im_mtd_raw_attach(im_mtd_t *mtd, im_sfc_nand_t *nand)
{
    uint32_t chip_bytes;
    uint32_t block_size;
    uint32_t index;
    uint32_t src_count;
    error_code_t ret;

    IM_PARAM_CHECK(mtd != NULL);
    IM_PARAM_CHECK(nand != NULL);

    if (mtd->state != IM_MTD_STATE_UNINITIALIZED) {
        return IM_ERR_ALREADY_EXISTS;
    }
    switch (nand->state) {
    case IM_SFC_NAND_STATE_READY:
        break;
    case IM_SFC_NAND_STATE_UNINITIALIZED:
        return IM_ERR_NOT_READY;
    case IM_SFC_NAND_STATE_ERROR:
        return IM_ERR_INVALID_STATE;
    default:
        return IM_ERR_BUSY;
    }

    if ((nand->flash_info.page_size == 0U) ||
        (nand->flash_info.pages_per_block == 0U)) {
        return IM_ERR_INVALID_PARAM;
    }
    block_size = im_mtd_raw_block_size(nand);
    if (((uint64_t)nand->flash_info.block_count * block_size) > UINT32_MAX) {
        return IM_ERR_INVALID_PARAM;
    }
    chip_bytes = nand->flash_info.block_count * block_size;

    os_mutex_init(&mtd->lock);
    os_mutex_lock(&mtd->lock);

    mtd->type = IM_MTD_TYPE_NAND;
    mtd->device.nand = nand;
    mtd->partition_count = 0U;

    src_count = nand->partitions.num_partition_info;
    if (src_count > IM_SFC_NAND_PARTITION_MAX) {
        src_count = IM_SFC_NAND_PARTITION_MAX;
    }
    for (index = 0U; index < src_count; index++) {
        ret = im_mtd_partition_add(mtd, chip_bytes, block_size,
                                   nand->partitions.partition[index].name,
                                   nand->partitions.partition[index].offset,
                                   nand->partitions.partition[index].size);
        if (ret != IM_OK) {
            os_mutex_unlock(&mtd->lock);
            os_mutex_uninit(&mtd->lock);
            return ret;
        }
    }

    mtd->state = IM_MTD_STATE_READY;
    os_mutex_unlock(&mtd->lock);

    return IM_OK;
}

error_code_t im_mtd_raw_get_geometry(const im_mtd_t *mtd,
                                     im_mtd_raw_geometry_t *geometry_out)
{
    const im_sfc_nand_t *nand;

    IM_PARAM_CHECK(mtd != NULL);
    IM_PARAM_CHECK(geometry_out != NULL);

    if (mtd->state != IM_MTD_STATE_READY) {
        return IM_ERR_NOT_READY;
    }
    if (mtd->type != IM_MTD_TYPE_NAND) {
        return IM_ERR_INVALID_STATE;
    }

    nand = mtd->device.nand;
    geometry_out->page_size = nand->flash_info.page_size;
    geometry_out->spare_size = nand->flash_info.spare_size;
    geometry_out->pages_per_block = nand->flash_info.pages_per_block;
    geometry_out->block_count = nand->flash_info.block_count;

    return IM_OK;
}

static error_code_t im_mtd_raw_range_check(const im_mtd_partition_t *part,
                                           uint32_t block,
                                           uint32_t page,
                                           uint32_t column,
                                           uint32_t length,
                                           uint32_t *chip_block_out)
{
    const im_sfc_nand_t *nand;
    uint32_t chip_block;
    uint32_t page_bytes;

    IM_PARAM_CHECK(part != NULL);
    IM_PARAM_CHECK(part->mtd != NULL);

    if (part->mtd->state != IM_MTD_STATE_READY) {
        return IM_ERR_NOT_READY;
    }
    if (part->mtd->type != IM_MTD_TYPE_NAND) {
        return IM_ERR_INVALID_STATE;
    }
    if ((length == 0U) || (block >= part->sector_count)) {
        return IM_ERR_INVALID_PARAM;
    }

    nand = part->mtd->device.nand;
    if (page >= nand->flash_info.pages_per_block) {
        return IM_ERR_INVALID_PARAM;
    }
    page_bytes = nand->flash_info.page_size + nand->flash_info.spare_size;
    if ((column > page_bytes) || (length > (page_bytes - column))) {
        return IM_ERR_INVALID_PARAM;
    }
    chip_block = (part->offset / part->sector_size) + block;
    if (chip_block >= nand->flash_info.block_count) {
        return IM_ERR_INVALID_PARAM;
    }
    *chip_block_out = chip_block;

    return IM_OK;
}

error_code_t im_mtd_raw_read(const im_mtd_partition_t *part,
                             uint32_t block,
                             uint32_t page,
                             uint32_t column,
                             uint8_t *buffer,
                             uint32_t length)
{
    uint32_t chip_block;
    error_code_t ret;

    IM_PARAM_CHECK(buffer != NULL);
    ret = im_mtd_raw_range_check(part, block, page, column, length, &chip_block);
    if (ret != IM_OK) {
        return ret;
    }

    return im_sfc_nand_read(part->mtd->device.nand,
                            chip_block,
                            page,
                            column,
                            buffer,
                            length,
                            0U);
}

error_code_t im_mtd_raw_read_with_ecc_status(
    const im_mtd_partition_t *part,
    uint32_t block,
    uint32_t page,
    uint32_t column,
    uint8_t *buffer,
    uint32_t length,
    uint8_t *status_code_out)
{
    im_sfc_nand_ecc_status_t ecc_status;
    uint32_t chip_block;
    error_code_t ret;

    IM_PARAM_CHECK(buffer != NULL);
    IM_PARAM_CHECK(status_code_out != NULL);
    *status_code_out = 0U;
    ret = im_mtd_raw_range_check(part, block, page, column, length, &chip_block);
    if (ret != IM_OK) {
        return ret;
    }

    ret = im_sfc_nand_read_with_ecc_status(part->mtd->device.nand,
                                           chip_block,
                                           page,
                                           column,
                                           buffer,
                                           length,
                                           0U,
                                           &ecc_status);
    if (ret == IM_OK) {
        *status_code_out = ecc_status.status;
    }

    return ret;
}

error_code_t im_mtd_raw_write(const im_mtd_partition_t *part,
                              uint32_t block,
                              uint32_t page,
                              uint32_t column,
                              const uint8_t *buffer,
                              uint32_t length)
{
    uint32_t chip_block;
    error_code_t ret;

    IM_PARAM_CHECK(buffer != NULL);
    ret = im_mtd_raw_range_check(part, block, page, column, length, &chip_block);
    if (ret != IM_OK) {
        return ret;
    }

    return im_sfc_nand_write(part->mtd->device.nand,
                             chip_block,
                             page,
                             column,
                             buffer,
                             length,
                             0U);
}

error_code_t im_mtd_raw_erase(const im_mtd_partition_t *part,
                              uint32_t block)
{
    uint32_t chip_block;
    error_code_t ret;

    ret = im_mtd_raw_range_check(part, block, 0U, 0U, 1U, &chip_block);
    if (ret != IM_OK) {
        return ret;
    }

    return im_sfc_nand_erase(part->mtd->device.nand, chip_block, 0U);
}

error_code_t im_mtd_raw_is_bad_block(const im_mtd_partition_t *part,
                                     uint32_t block,
                                     bool *bad_out)
{
    uint32_t chip_block;
    error_code_t ret;

    ret = im_mtd_raw_range_check(part, block, 0U, 0U, 1U, &chip_block);
    if (ret != IM_OK) {
        return ret;
    }
    IM_PARAM_CHECK(bad_out != NULL);

    return im_sfc_nand_is_bad_block(part->mtd->device.nand,
                                    chip_block,
                                    bad_out);
}

error_code_t im_mtd_raw_get_ecc_status(
    const im_mtd_partition_t *part,
    uint8_t *status_code_out)
{
    im_sfc_nand_ecc_status_t ecc_status;
    error_code_t ret;

    IM_PARAM_CHECK(part != NULL);
    IM_PARAM_CHECK(part->mtd != NULL);
    IM_PARAM_CHECK(status_code_out != NULL);
    if (part->mtd->state != IM_MTD_STATE_READY) {
        return IM_ERR_NOT_READY;
    }
    if (part->mtd->type != IM_MTD_TYPE_NAND) {
        return IM_ERR_INVALID_STATE;
    }

    ret = im_sfc_nand_get_ecc_status(part->mtd->device.nand, &ecc_status);
    if (ret == IM_OK) {
        *status_code_out = ecc_status.status;
    }

    return ret;
}
