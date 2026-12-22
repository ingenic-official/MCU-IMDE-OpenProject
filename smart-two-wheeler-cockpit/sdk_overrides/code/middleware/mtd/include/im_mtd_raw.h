/**
 * @file im_mtd_raw.h
 * @brief MTD NAND raw surface: partition-scoped page and block operations.
 *
 * Exposes the NAND-native programming model to flash-native file systems
 * such as YAFFS: page-granular reads and programs covering the spare area,
 * block erases and factory bad-block checks. All addressing is partition
 * relative; callers never deal with chip row addresses.
 *
 * Conventions:
 * - No read-modify-write: partial page programs must preserve the
 *   remaining page data themselves.
 * - Bad-block marking stays with the caller: write the first spare byte
 *   of page 0 (and page 1) through im_mtd_raw_write().
 * - ECC is not mixed into reads: raw reads latch the status in the NAND
 *   middleware, and data is never corrected here. An ECC status accessor
 *   joins this surface when a consumer needs it.
 */
#ifndef IM_MTD_RAW_H
#define IM_MTD_RAW_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"
#include "im_mtd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Chip-wide NAND geometry shared by all raw partitions. */
typedef struct {
    uint32_t page_size;       /**< Data bytes per page. */
    uint32_t spare_size;      /**< Spare bytes per page. */
    uint32_t pages_per_block; /**< Pages inside one erase block. */
    uint32_t block_count;     /**< Total blocks in the array. */
} im_mtd_raw_geometry_t;

/**
 * @brief Attach an initialized NAND device and build the partition table.
 * @param mtd Zero-initialized MTD object.
 * @param nand Initialized NAND device whose partition snapshot (read from
 *        the Burner parameter block) becomes the MTD partition table.
 * @return IM_OK on success; IM_ERR_ALREADY_EXISTS when already READY.
 * @note Empty, out-of-chip, block-misaligned or mutually overlapping
 *       entries are skipped; size == 0xFFFFFFFF is treated as extending
 *       to the chip end (legacy burner format). Accepted entries store
 *       the erase block size in sector_size and block counts in
 *       sector_count. On success the object is READY and the partition
 *       table is immutable.
 */
error_code_t im_mtd_raw_attach(im_mtd_t *mtd, im_sfc_nand_t *nand);

/**
 * @brief Return the chip-wide geometry of the attached NAND device.
 * @param mtd Initialized MTD object with an attached NAND device.
 * @param geometry_out Geometry snapshot of the attached device.
 * @return IM_OK on success, or an error per the conventions above.
 */
error_code_t im_mtd_raw_get_geometry(const im_mtd_t *mtd,
                                     im_mtd_raw_geometry_t *geometry_out);

/**
 * @brief Read bytes from one page through the cache register.
 * @param part NAND partition from the MTD partition table.
 * @param block Partition-relative block index.
 * @param page Page index inside the block.
 * @param column Byte column inside the page; page_size addresses the spare.
 * @param buffer Destination buffer.
 * @param length Number of bytes to read, nonzero.
 * @return IM_OK or an error per the conventions above; NAND middleware
 *         errors are forwarded unchanged.
 */
error_code_t im_mtd_raw_read(const im_mtd_partition_t *part,
                             uint32_t block,
                             uint32_t page,
                             uint32_t column,
                             uint8_t *buffer,
                             uint32_t length);

/**
 * @brief Read bytes from one page and return the ECC result atomically.
 * @param part NAND partition from the MTD partition table.
 * @param block Partition-relative block index.
 * @param page Page index inside the block.
 * @param column Byte column inside the page; page_size addresses the spare.
 * @param buffer Destination buffer.
 * @param length Number of bytes to read, nonzero.
 * @param status_code_out Raw chip-specific masked ECC result from this read.
 * @return IM_OK or an error per the conventions above. On error the output
 *         status is set to zero.
 * @note Use this instead of im_mtd_raw_read() followed by
 *       im_mtd_raw_get_ecc_status() when the ECC result belongs to a specific
 *       caller. The standalone accessor is a diagnostic snapshot and may be
 *       overwritten by another concurrent read.
 */
error_code_t im_mtd_raw_read_with_ecc_status(
    const im_mtd_partition_t *part,
    uint32_t block,
    uint32_t page,
    uint32_t column,
    uint8_t *buffer,
    uint32_t length,
    uint8_t *status_code_out);

/**
 * @brief Program bytes into one page through the cache register.
 * @param part NAND partition from the MTD partition table.
 * @param block Partition-relative block index.
 * @param page Page index inside the block.
 * @param column Byte column inside the page; page_size addresses the spare.
 * @param buffer Source buffer.
 * @param length Number of bytes to program, nonzero.
 * @return IM_OK or an error per the conventions above; NAND middleware
 *         errors are forwarded unchanged.
 */
error_code_t im_mtd_raw_write(const im_mtd_partition_t *part,
                              uint32_t block,
                              uint32_t page,
                              uint32_t column,
                              const uint8_t *buffer,
                              uint32_t length);

/**
 * @brief Erase one partition block.
 * @param part NAND partition from the MTD partition table.
 * @param block Partition-relative block index.
 * @return IM_OK or an error per the conventions above.
 * @note Erase destroys the factory bad-block mark; the caller must
 *       preserve bad-block information before erasing.
 */
error_code_t im_mtd_raw_erase(const im_mtd_partition_t *part,
                              uint32_t block);

/**
 * @brief Check the factory bad-block mark of one partition block.
 * @param part NAND partition from the MTD partition table.
 * @param block Partition-relative block index.
 * @param bad_out Set to true when the block is marked bad.
 * @return IM_OK or an error per the conventions above.
 */
error_code_t im_mtd_raw_is_bad_block(const im_mtd_partition_t *part,
                                     uint32_t block,
                                     bool *bad_out);

/**
 * @brief Return the raw NAND ECC status latched by the most recent read.
 * @param part NAND partition from the MTD partition table.
 * @param status_code_out Raw chip-specific masked ECC status field.
 * @return IM_OK on success, IM_ERR_UNSUPPORTED when the chip has no ECC
 *         status layout, or another error per the conventions above.
 * @note The value is chip-specific. FS35SQA001G reports 0=clean,
 *       1=one-bit corrected, and 2/3=uncorrectable in C0[5:4].
 */
error_code_t im_mtd_raw_get_ecc_status(
    const im_mtd_partition_t *part,
    uint8_t *status_code_out);

#ifdef __cplusplus
}
#endif

#endif /* IM_MTD_RAW_H */
