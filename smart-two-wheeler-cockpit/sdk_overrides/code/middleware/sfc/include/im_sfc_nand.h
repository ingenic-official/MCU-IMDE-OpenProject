/**
 * @file im_sfc_nand.h
 * @brief Object-oriented SPI NAND Flash middleware built on Common SFC.
 */
#ifndef IM_SFC_NAND_H
#define IM_SFC_NAND_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"
#include "im_sfc.h"
#include "os/mutex.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Default high-speed SFC bus clock requested after chip matching. */
#define IM_SFC_NAND_DEFAULT_CLOCK_HZ     (100U * 1000000U)

/** @brief Burner parameter-block magic accepted by this layer, matching
 *  the legacy SPINAND_MAGIC_NUM layout. */
#define IM_SFC_NAND_MAGIC                (0x646e616eU)

/** @brief Maximum partitions inside one NAND Burner parameter block. */
#define IM_SFC_NAND_PARTITION_MAX        (10U)

/** @brief Feature register address of the common status byte (OIP/WEL/ECC). */
#define IM_SFC_NAND_STATUS_REGISTER      (0xC0U)

/** @brief Feature register address of the block-protection byte (BP2-BP0). */
#define IM_SFC_NAND_PROTECT_REGISTER     (0xA0U)

/** @brief Block-protection field mask (BP2-BP0); several parts power up
 *  with BP2-BP0=111, which locks the whole array. */
#define IM_SFC_NAND_PROTECT_BP_MASK      (0x07U << 2U)

/** @brief Common status byte (C0h) bit masks. */
#define IM_SFC_NAND_STATUS_OIP_MASK       (0x01U)
#define IM_SFC_NAND_STATUS_P_FAIL_MASK    (0x08U)
#define IM_SFC_NAND_STATUS_E_FAIL_MASK    (0x04U)

/** @brief Pages per block shift (64 pages in all supported chips). */
#define IM_SFC_NAND_PAGE_SHIFT            (6U)

/** @brief Plane-select column bit: page bit 6 maps to column bit 12. */
#define IM_SFC_NAND_PLANE_COLUMN_MASK     (0x1000U)

/** NAND middleware lifecycle state. */
typedef enum {
    IM_SFC_NAND_STATE_UNINITIALIZED = 0U, /**< The NAND object has not been initialized. */
    IM_SFC_NAND_STATE_READY = 1U,         /**< The NAND object is initialized and accepts operations. */
    IM_SFC_NAND_STATE_BUSY = 2U,          /**< A NAND operation is currently active. */
    IM_SFC_NAND_STATE_ERROR = 3U,         /**< The NAND object is in an invalid runtime state. */
} im_sfc_nand_state_t;

/** SPI NAND command codes used by the built-in CDT command table. */
enum {
    IM_SFC_NAND_CMD_WRITE_ENABLE = 0x06U,      /**< Write Enable (no address/data). */
    IM_SFC_NAND_CMD_GET_FEATURE = 0x0FU,       /**< Get Feature (1 address + 1 data byte). */
    IM_SFC_NAND_CMD_PROGRAM_EXECUTE = 0x10U,   /**< Program Execute (3 row-address bytes). */
    IM_SFC_NAND_CMD_PAGE_READ = 0x13U,         /**< Page Read to cache (3 row-address bytes). */
    IM_SFC_NAND_CMD_SET_FEATURE = 0x1FU,       /**< Set Feature (1 address + 1 data byte). */
    IM_SFC_NAND_CMD_PROGRAM_LOAD = 0x02U,      /**< Program Load (2 column-address bytes). */
    IM_SFC_NAND_CMD_READ_CACHE = 0x03U,        /**< Read From Cache (2 column-address bytes). */
    IM_SFC_NAND_CMD_PROGRAM_LOAD_QUAD = 0x32U, /**< Quad Program Load (2 column-address bytes). */
    IM_SFC_NAND_CMD_READ_CACHE_QUAD = 0x6BU,   /**< Quad Read From Cache (2 column-address bytes). */
    IM_SFC_NAND_CMD_READ_ID = 0x9FU,           /**< Read ID (3 data bytes). */
    IM_SFC_NAND_CMD_BLOCK_ERASE = 0xD8U,       /**< Block Erase (3 row-address bytes). */
    IM_SFC_NAND_CMD_RESET = 0xFFU,             /**< Software Reset. */
};

/**
 * @brief NAND CDT entry indices; the order matches the legacy driver table.
 * @note The OIP entries are hardware polling rows that repeat GET FEATURE
 *       (C0h) until OIP reads zero.
 */
enum {
    IM_SFC_NAND_CDT_RESET = 0U,
    IM_SFC_NAND_CDT_READ_ID,
    IM_SFC_NAND_CDT_READ_ID_DMY, /**< Read ID with a 00h dummy address for chips that require it. */
    IM_SFC_NAND_CDT_SET_FEATURE,
    IM_SFC_NAND_CDT_GET_FEATURE,
    IM_SFC_NAND_CDT_READ_PAGE,
    IM_SFC_NAND_CDT_READ_OIP,
    IM_SFC_NAND_CDT_READ_CACHE,
    IM_SFC_NAND_CDT_READ_PAGE_QUAD,
    IM_SFC_NAND_CDT_READ_OIP_QUAD,
    IM_SFC_NAND_CDT_READ_CACHE_QUAD,
    IM_SFC_NAND_CDT_WRITE_ENABLE,
    IM_SFC_NAND_CDT_PROGRAM_LOAD,
    IM_SFC_NAND_CDT_PROGRAM_EXECUTE,
    IM_SFC_NAND_CDT_PROGRAM_OIP,
    IM_SFC_NAND_CDT_WRITE_ENABLE_QUAD,
    IM_SFC_NAND_CDT_PROGRAM_LOAD_QUAD,
    IM_SFC_NAND_CDT_PROGRAM_EXECUTE_QUAD,
    IM_SFC_NAND_CDT_PROGRAM_OIP_QUAD,
    IM_SFC_NAND_CDT_ERASE_ENABLE,
    IM_SFC_NAND_CDT_BLOCK_ERASE,
    IM_SFC_NAND_CDT_ERASE_OIP,
    IM_SFC_NAND_CDT_WRITE_ENABLE_SINGLE, /**< Standalone Write Enable, used before feature writes. */
    IM_SFC_NAND_CDT_INDEX_MAX,
};

/** One feature-register field descriptor (QE, ECC_EN, ...). */
typedef struct {
    uint8_t address; /**< Feature register address, e.g. 0xB0. */
    uint8_t mask;    /**< Bit mask of the field inside the register; 0 means "do not write". */
    uint8_t value;   /**< Pre-shifted field value; applied as (read & ~mask) | value. */
} im_sfc_nand_feature_t;

/** One ECC status field descriptor. */
typedef struct {
    uint8_t address; /**< Feature register address, e.g. 0xC0. */
    uint8_t mask;    /**< Bit mask of the field; 0 means the field is absent. */
    uint8_t shift;   /**< Right shift applied to the masked field. */
} im_sfc_nand_ecc_field_t;

/** ECC status report layout of one chip. */
typedef struct {
    im_sfc_nand_ecc_field_t status; /**< Corrected/uncorrectable field; mask 0 = no ECC status. */
    im_sfc_nand_ecc_field_t count;  /**< Optional corrected-bit count; mask 0 = absent. */
} im_sfc_nand_ecc_layout_t;

/** Raw ECC status snapshot latched by the last read. */
typedef struct {
    uint8_t status; /**< Raw masked status field value; semantics are chip-specific. */
    uint8_t count;  /**< Raw masked count field value; 0 when the count field is absent. */
} im_sfc_nand_ecc_status_t;

/** Complete NAND chip description; one const table entry per chip. */
typedef struct {
    char name[32];                          /**< Chip part name. */
    uint16_t id;                            /**< (Manufacturer ID << 8) | first Device ID byte. */
    uint8_t id_extra;                       /**< Optional third ID byte; 0xFF matches any value. */
    uint32_t page_size;                     /**< Data bytes per page, e.g. 2048. */
    uint32_t spare_size;                    /**< Spare bytes per page, e.g. 64 or 128. */
    uint32_t pages_per_block;               /**< Pages inside one block, e.g. 64. */
    uint32_t block_count;                   /**< Total blocks in the array. */
    uint16_t t_hold;                        /**< CE hold time in ns, legacy tHOLD. */
    uint16_t t_setup;                       /**< CE setup time in ns, legacy tSETUP. */
    uint16_t t_shsl_read;                   /**< CE deselect interval after reads in ns, legacy tSHSL_R. */
    uint16_t t_shsl_write;                  /**< CE deselect interval after writes in ns, legacy tSHSL_W. */
    bool need_quad;                         /**< Use quad cache-read/program-load commands. */
    bool plane_select;                      /**< Apply plane column conversion (row bit 6 -> column bit 12). */
    uint8_t die_select;                     /**< Reserved for multi-die parts; must be 0 in this version. */
    im_sfc_nand_feature_t quad_enable;      /**< QE field; mask 0 = quad usable without a register write. */
    im_sfc_nand_feature_t ecc_enable;       /**< ECC_EN field; mask 0 = no register write. */
    im_sfc_nand_ecc_layout_t ecc_layout;    /**< ECC status fields; status.mask 0 = status unsupported. */
} im_sfc_nand_flash_info_t;

/** One NAND partition descriptor, matching the legacy burner layout. */
typedef struct {
    char name[32];            /**< Partition name. */
    uint32_t size;            /**< Partition size in bytes. */
    uint32_t offset;          /**< Partition offset in bytes. */
    uint32_t mask_flags;      /**< Partition access-mode flags. */
    uint32_t manager_mode;    /**< Partition management mode. */
} im_sfc_nand_partition_t;

/** Partition table stored inside the NAND Burner parameter block. */
typedef struct {
    im_sfc_nand_partition_t partition[IM_SFC_NAND_PARTITION_MAX];   /**< Partition descriptors. */
    uint32_t num_partition_info;                                    /**< Number of valid descriptors. */
} im_sfc_nand_partitions_t;

/** Complete NAND Burner parameter block read from the configured offset.
 *  Layout matches the legacy SPINAND burner block: magic, partition count,
 *  then the partition descriptors back to back. */
typedef struct {
    uint32_t magic;         /**< Must equal IM_SFC_NAND_MAGIC. */
    int32_t partition_num;  /**< Number of partition descriptors. */
    im_sfc_nand_partition_t partition[IM_SFC_NAND_PARTITION_MAX];  /**< Partition descriptors. */
} im_sfc_nand_burner_params_t;

/** NAND middleware initialization configuration. */
typedef struct {
    im_sfc_config_t sfc_config; /**< Common SFC configuration. Sampling delay and pin idle
                                 *   levels come from the board values; CE timings are
                                 *   re-derived from the chip table after the match. */
    uint32_t clock_rate_hz;     /**< Bus clock after chip matching; 0 keeps the im_sfc_init
                                 *   clock and its timings. */
    uint32_t param_offset;      /**< Flash offset of the Burner parameter block; defaults to CONFIG_MIDDLEWARE_SFC_NAND_PARAM_OFFSET. */
    uint8_t sample_delay_work;  /**< Sampling delay applied with clock_rate_hz; 0 selects the SDK default. */
} im_sfc_nand_config_t;

/**
 * @brief NAND middleware object; one zero-initialized instance per device.
 * @warning Allocate one object per active NAND device and do not modify its
 *          fields directly; use the public accessors for runtime state.
 * @note The embedded Common SFC object (sfc) is owned by this NAND object and
 *       remains public for advanced direct use.
 */
typedef struct im_sfc_nand {
    /* User-visible snapshots. Read-only after im_sfc_nand_init(). */
    im_sfc_nand_flash_info_t flash_info;      /**< Matched chip table snapshot. */
    im_sfc_nand_partitions_t partitions;      /**< Partition table snapshot from the parameter block. */
    uint32_t chip_id;                         /**< (Manufacturer ID << 16) | (Device ID 0 << 8) | Device ID 1. */
    bool quad_enabled;                        /**< Whether the QE field was applied successfully. */
    im_sfc_nand_ecc_status_t ecc_status;      /**< Raw ECC snapshot latched by the last read. */

    /* Embedded Common SFC object owned by this device; public for advanced
     * direct use (top-level passthrough). */
    im_sfc_t sfc;

    /* Internal serialization. */
    struct mutex lock;                        /**< Serializes complete Flash operations on this device. */

    /* Internal state exposed through im_sfc_nand_get_state(). */
    volatile im_sfc_nand_state_t state;       /**< Current NAND middleware lifecycle state. */
} im_sfc_nand_t;

/*
 * Public API conventions:
 * - Flash operations hold the NAND device lock for their whole duration.
 * - read/write stay inside one page: block < block_count,
 *   page < pages_per_block, column + length <= page_size + spare_size;
 *   plane conversion, when enabled, is applied to the column internally.
 * - A DMA buffer that is not cache-line aligned is bounced internally.
 * - On failure the object stays READY for retry unless the embedded Common
 *   SFC object enters ERROR, which also forces ERROR; recover with
 *   im_sfc_nand_deinit().
 * - Error mapping: IM_ERR_INVALID_PARAM for bad arguments,
 *   IM_ERR_NOT_READY / IM_ERR_INVALID_STATE / IM_ERR_BUSY for state
 *   violations, IM_ERR_TIMEOUT on wait expiry, IM_ERR_IO or an SFC HAL
 *   error on hardware failures, IM_ERR_UNSUPPORTED for features the
 *   matched chip lacks.
 */

/**
 * @brief Fill a NAND initialization configuration with default values.
 * @param config_out Configuration to fill.
 * @return IM_OK, or IM_ERR_INVALID_PARAM when config_out is NULL.
 */
error_code_t im_sfc_nand_config_default(im_sfc_nand_config_t *config_out);

/**
 * @brief Initialize one NAND device and its embedded Common SFC object.
 * @param nand Zero-initialized NAND object.
 * @param config Initialization configuration, copied for this device.
 * @return IM_OK on success; IM_ERR_ALREADY_EXISTS when already initialized,
 *         IM_ERR_NO_DEVICE when the chip ID matches no built-in table, or a
 *         Common SFC/CPM error.
 * @note Resets the chip, reads and matches the JEDEC ID, applies the bus
 *       clock and writes the QE/ECC_EN feature fields. Success leaves the
 *       object READY.
 */
error_code_t im_sfc_nand_init(im_sfc_nand_t *nand,
                              const im_sfc_nand_config_t *config);

/**
 * @brief Deinitialize one NAND device and release its resources.
 * @param nand Initialized NAND object.
 * @note The chip is left in its current mode.
 */
error_code_t im_sfc_nand_deinit(im_sfc_nand_t *nand);

/**
 * @brief Switch the NAND bus clock and re-derive the dependent encodings.
 * @param nand Initialized NAND object.
 * @param clock_rate_hz Bus clock in Hz, clamped to what the matched Flash
 *        supports (104MHz in quad mode, 50MHz otherwise); 0 keeps the rate.
 * @param sample_delay Sampling delay for the new clock.
 * @param actual_hz_out Receives the clock the CPM programmed after clamping and
 *        divider rounding; may be NULL.
 * @return IM_OK on success, IM_ERR_NOT_READY, IM_ERR_BUSY, IM_ERR_INVALID_STATE
 *         in the ERROR state, or a CPM/HAL error.
 * @note Call from task context. Returns IM_ERR_BUSY immediately if the device
 *       lock cannot be acquired. Checks the device state while holding the lock.
 * @note CE hold/setup/deselect are re-derived from flash_info against the
 *       programmed clock; device_config.ce_* needs no caller update.
 */
error_code_t im_sfc_nand_clock_config(im_sfc_nand_t *nand,
                                      uint32_t clock_rate_hz,
                                      uint8_t sample_delay,
                                      uint32_t *actual_hz_out);

/**
 * @brief Read the current NAND middleware runtime state.
 * @param nand NAND middleware object.
 * @return Current runtime state; a NULL object returns
 *         IM_SFC_NAND_STATE_UNINITIALIZED.
 */
im_sfc_nand_state_t im_sfc_nand_get_state(const im_sfc_nand_t *nand);

/**
 * @brief Read data from one page through the cache register.
 * @param nand NAND object in the READY state.
 * @param block Block index.
 * @param page Page index inside the block.
 * @param column Column inside the page.
 * @param length Number of bytes to read, nonzero.
 * @param buffer Destination buffer.
 * @param timeout_ms Completion timeout (0 = Common SFC default).
 * @note The ECC status of this read is latched for
 *       im_sfc_nand_get_ecc_status(); data is not corrected.
 * @note The data path follows the transfer size; the caller makes no data-path
 *       or alignment decision.
 * @note Blocks until the operation completes and must not be called from
 *       interrupt context.
 */
error_code_t im_sfc_nand_read(im_sfc_nand_t *nand,
                              uint32_t block,
                              uint32_t page,
                              uint32_t column,
                              uint8_t *buffer,
                              uint32_t length,
                              uint32_t timeout_ms);

/**
 * @brief Read one page and return the ECC status latched by that same read.
 * @param nand NAND object in the READY state.
 * @param block Block index.
 * @param page Page index inside the block.
 * @param column Column inside the page.
 * @param length Number of bytes to read, nonzero.
 * @param buffer Destination buffer.
 * @param timeout_ms Completion timeout (0 = Common SFC default).
 * @param status_out Raw masked ECC status latched while holding the device
 *        lock for this operation.
 * @return IM_OK, IM_ERR_UNSUPPORTED when the matched chip has no ECC result,
 *         or an operation error. On failure status_out is zeroed.
 * @note This is the race-free path for callers whose result belongs to one
 *       page. The standalone ECC accessor remains a diagnostic snapshot.
 */
error_code_t im_sfc_nand_read_with_ecc_status(
    im_sfc_nand_t *nand,
    uint32_t block,
    uint32_t page,
    uint32_t column,
    uint8_t *buffer,
    uint32_t length,
    uint32_t timeout_ms,
    im_sfc_nand_ecc_status_t *status_out);

/**
 * @brief Program data into one page through the cache register.
 * @param nand NAND object in the READY state.
 * @param block Block index.
 * @param page Page index inside the block.
 * @param column Column inside the page.
 * @param length Number of bytes to write, nonzero.
 * @param buffer Source buffer.
 * @param timeout_ms Completion timeout (0 = Common SFC default).
 * @note No read-modify-write is performed: callers writing a partial page
 *       must preserve the remaining data themselves.
 * @note The data path follows the transfer size; the caller makes no data-path
 *       or alignment decision.
 * @note Blocks until the operation completes and must not be called from
 *       interrupt context.
 */
error_code_t im_sfc_nand_write(im_sfc_nand_t *nand,
                               uint32_t block,
                               uint32_t page,
                               uint32_t column,
                               const uint8_t *buffer,
                               uint32_t length,
                               uint32_t timeout_ms);

/**
 * @brief Erase one block.
 * @param nand NAND object in the READY state.
 * @param block Block index.
 * @param timeout_ms Completion timeout (0 = Common SFC default).
 * @note Erase destroys the factory bad-block mark; the caller must preserve
 *       bad-block information before erasing.
 * @note Blocks until the operation completes and must not be called from
 *       interrupt context.
 */
error_code_t im_sfc_nand_erase(im_sfc_nand_t *nand,
                               uint32_t block,
                               uint32_t timeout_ms);

/**
 * @brief Check whether a block carries the factory bad-block mark.
 * @param nand NAND object in the READY state.
 * @param block Block index.
 * @param bad_out Set to true when the block is marked bad.
 * @note Checks the first spare byte of page 0 (falling back to page 1); any
 *       byte other than 0xFF marks the block bad. With
 *       CONFIG_MIDDLEWARE_SFC_NAND_SKIP_BADBLOCK it always reports a good
 *       block without touching hardware.
 * @note Blocks until the operation completes and must not be called from
 *       interrupt context.
 */
error_code_t im_sfc_nand_is_bad_block(im_sfc_nand_t *nand,
                                      uint32_t block,
                                      bool *bad_out);

/**
 * @brief Report the raw ECC status latched by the last read.
 * @param nand NAND object in the READY state.
 * @param status_out Raw masked status and count field values.
 * @return IM_OK, IM_ERR_UNSUPPORTED when the matched chip offers no ECC
 *         status register, or an error per the conventions above.
 * @note Returns the snapshot latched by the last read; values are raw,
 *       chip-specific and interpreted by the caller.
 * @note Blocks until the operation completes and must not be called from
 *       interrupt context.
 */
error_code_t im_sfc_nand_get_ecc_status(im_sfc_nand_t *nand,
                                        im_sfc_nand_ecc_status_t *status_out);

#ifdef __cplusplus
}
#endif

#endif /* IM_SFC_NAND_H */
