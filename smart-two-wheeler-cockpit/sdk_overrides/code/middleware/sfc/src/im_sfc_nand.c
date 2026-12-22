#include "im_sfc_nand.h"

#include <stdint.h>
#include <string.h>

#include "im_check.h"
#include "im_log.h"
#include "im_time.h"
#include "im_utils.h"

#include "nand_devices/im_sfc_nand_table.h"

/** Internal completion timeout for feature writes and busy polling. */
#define IM_SFC_NAND_FEATURE_TIMEOUT_MS     (500U)

static const im_sfc_nand_vendor_table_t im_sfc_nand_vendor_tables[] = {
    { "ato", im_sfc_nand_table_ato_match },
    { "dosilicon", im_sfc_nand_table_dosilicon_match },
    { "foresee", im_sfc_nand_table_foresee_match },
    { "gd", im_sfc_nand_table_gd_match },
    { "winbond", im_sfc_nand_table_winbond_match },
    { "xtx", im_sfc_nand_table_xtx_match },
};

static void im_sfc_nand_phase_from_command(hal_sfc_phase_config_t *phase,
                                           uint16_t command,
                                           uint8_t address_width,
                                           uint8_t dummy_cycles,
                                           bool data_enabled,
                                           hal_sfc_transfer_mode_t transfer_mode)
{
    *phase = (hal_sfc_phase_config_t){0};
    phase->command_enabled = true;
    phase->address_width = address_width;
    phase->dummy_cycles = dummy_cycles;
    phase->data_enabled = data_enabled;
    phase->command = command;
    phase->transfer_mode = transfer_mode;
}

/** One CDT build recipe row: every field of one NAND CDT slot. */
typedef struct {
    uint8_t entry_index;                     /**< CDT slot to program. */
    uint16_t command;                        /**< SPI NAND command code. */
    uint8_t address_width;                   /**< Address width in bytes. */
    uint8_t dummy_cycles;                    /**< Dummy cycles after the address. */
    bool data_enabled;                       /**< Enable the data component. */
    hal_sfc_transfer_mode_t transfer_mode;   /**< SPI line mode of this entry. */
    hal_sfc_cdt_address_kind_t address_kind; /**< Address operand selector. */
    bool link_next;                          /**< Continue with the next CDT entry. */
    bool poll_enabled;                       /**< Enable hardware status polling. */
    uint32_t status_expect;                  /**< Expected status for a polling entry. */
    uint32_t status_mask;                    /**< Status mask for a polling entry. */
} im_sfc_nand_cdt_recipe_t;

static error_code_t im_sfc_nand_cdt_recipes_apply(im_sfc_t *sfc,
                                                  const im_sfc_nand_cdt_recipe_t *recipes,
                                                  uint32_t recipe_count)
{
    hal_sfc_cdt_entry_config_t entry;
    hal_sfc_phase_config_t phase;
    uint32_t index;
    error_code_t ret;

    for (index = 0U; index < recipe_count; index++) {
        im_sfc_nand_phase_from_command(&phase,
                                       recipes[index].command,
                                       recipes[index].address_width,
                                       recipes[index].dummy_cycles,
                                       recipes[index].data_enabled,
                                       recipes[index].transfer_mode);
        phase.poll_enabled = recipes[index].poll_enabled;

        entry = (hal_sfc_cdt_entry_config_t){0};
        entry.link_next = recipes[index].link_next;
        entry.address_kind = recipes[index].address_kind;
        entry.phase = phase;
        entry.status_expect = recipes[index].status_expect;
        entry.status_mask = recipes[index].status_mask;

        ret = im_sfc_cdt_entry_config(sfc, recipes[index].entry_index, &entry);
        if (ret != IM_OK) {
            return ret;
        }
    }

    return IM_OK;
}

/* Builds the whole NAND CDT table: two read chains and two write chains
 * (standard and quad) plus one erase chain. Each busy wait is a hardware
 * poll entry that repeats GET FEATURE (status_address0 = 0xC0) until OIP=0;
 * the transfer timeout covers the whole chain. */
static error_code_t im_sfc_nand_cdt_build(im_sfc_t *sfc)
{
    /* 槽位 | 命令 | 地址宽 | dummy | 数据 | 模式 | 地址方式 | 连下条 | poll | expect | mask */
    const im_sfc_nand_cdt_recipe_t recipes[] = {
        /* 基础条目 */
        { IM_SFC_NAND_CDT_RESET,                IM_SFC_NAND_CMD_RESET,             0U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  false, false, 0U, 0U },
        { IM_SFC_NAND_CDT_READ_ID,              IM_SFC_NAND_CMD_READ_ID,           0U, 0U, true,  HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  false, false, 0U, 0U },
        /* 部分芯片读 ID 要先发一个 00h 假地址：用 1 字节行地址(0x00) 代替 dummy，裸发匹配失败时回退。 */
        { IM_SFC_NAND_CDT_READ_ID_DMY,          IM_SFC_NAND_CMD_READ_ID,           1U, 0U, true,  HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_ROW,     false, false, 0U, 0U },
        { IM_SFC_NAND_CDT_SET_FEATURE,          IM_SFC_NAND_CMD_SET_FEATURE,       1U, 0U, true,  HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, false, false, 0U, 0U },
        { IM_SFC_NAND_CDT_GET_FEATURE,          IM_SFC_NAND_CMD_GET_FEATURE,       1U, 0U, true,  HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, false, false, 0U, 0U },
        /* 独立 WREN：feature 写前单独发，不连后续链 */
        { IM_SFC_NAND_CDT_WRITE_ENABLE_SINGLE,  IM_SFC_NAND_CMD_WRITE_ENABLE,      0U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  false, false, 0U, 0U },
        /* 标准读链：页读 -> 轮询 OIP -> 读 cache */
        { IM_SFC_NAND_CDT_READ_PAGE,            IM_SFC_NAND_CMD_PAGE_READ,         3U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_ROW,     true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_READ_OIP,             IM_SFC_NAND_CMD_GET_FEATURE,       1U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, true,  true,  0U, IM_SFC_NAND_STATUS_OIP_MASK },
        { IM_SFC_NAND_CDT_READ_CACHE,           IM_SFC_NAND_CMD_READ_CACHE,        2U, 8U, true,  HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  false, false, 0U, 0U },
        /* Quad 读链：同结构，读 cache 用 6Bh + quad 模式 */
        { IM_SFC_NAND_CDT_READ_PAGE_QUAD,       IM_SFC_NAND_CMD_PAGE_READ,         3U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_ROW,     true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_READ_OIP_QUAD,        IM_SFC_NAND_CMD_GET_FEATURE,       1U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, true,  true,  0U, IM_SFC_NAND_STATUS_OIP_MASK },
        { IM_SFC_NAND_CDT_READ_CACHE_QUAD,      IM_SFC_NAND_CMD_READ_CACHE_QUAD,   2U, 8U, true,  HAL_SFC_TRANSFER_QUAD_INPUT_OUTPUT_SPI, HAL_SFC_CDT_ADDRESS_COLUMN,  false, false, 0U, 0U },
        /* 标准写链：WREN -> 载数据 -> 执行 -> 轮询 OIP */
        { IM_SFC_NAND_CDT_WRITE_ENABLE,         IM_SFC_NAND_CMD_WRITE_ENABLE,      0U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_PROGRAM_LOAD,         IM_SFC_NAND_CMD_PROGRAM_LOAD,      2U, 0U, true,  HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_PROGRAM_EXECUTE,      IM_SFC_NAND_CMD_PROGRAM_EXECUTE,   3U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_ROW,     true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_PROGRAM_OIP,          IM_SFC_NAND_CMD_GET_FEATURE,       1U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, false, true,  0U, IM_SFC_NAND_STATUS_OIP_MASK },
        /* Quad 写链：同结构，载数据用 32h + quad 模式 */
        { IM_SFC_NAND_CDT_WRITE_ENABLE_QUAD,    IM_SFC_NAND_CMD_WRITE_ENABLE,      0U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_PROGRAM_LOAD_QUAD,    IM_SFC_NAND_CMD_PROGRAM_LOAD_QUAD, 2U, 0U, true,  HAL_SFC_TRANSFER_QUAD_INPUT_OUTPUT_SPI, HAL_SFC_CDT_ADDRESS_COLUMN,  true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_PROGRAM_EXECUTE_QUAD, IM_SFC_NAND_CMD_PROGRAM_EXECUTE,   3U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_ROW,     true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_PROGRAM_OIP_QUAD,     IM_SFC_NAND_CMD_GET_FEATURE,       1U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, false, true,  0U, IM_SFC_NAND_STATUS_OIP_MASK },
        /* 擦除链：WREN -> 块擦除 -> 轮询 OIP */
        { IM_SFC_NAND_CDT_ERASE_ENABLE,         IM_SFC_NAND_CMD_WRITE_ENABLE,      0U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_COLUMN,  true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_BLOCK_ERASE,          IM_SFC_NAND_CMD_BLOCK_ERASE,       3U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_ROW,     true,  false, 0U, 0U },
        { IM_SFC_NAND_CDT_ERASE_OIP,            IM_SFC_NAND_CMD_GET_FEATURE,       1U, 0U, false, HAL_SFC_TRANSFER_STANDARD_SPI,          HAL_SFC_CDT_ADDRESS_STATUS0, false, true,  0U, IM_SFC_NAND_STATUS_OIP_MASK },
    };

    return im_sfc_nand_cdt_recipes_apply(sfc,
                                         recipes,
                                         IM_ARRAY_SIZE(recipes));
}

static error_code_t im_sfc_nand_cdt_command(im_sfc_t *sfc,
                                            uint8_t command_index,
                                            bool data_enabled,
                                            hal_sfc_direction_t direction,
                                            uint32_t row_address,
                                            uint32_t column_address,
                                            uint32_t status_address,
                                            uint32_t transfer_length,
                                            uint8_t *buffer,
                                            hal_sfc_operation_mode_t operation_mode,
                                            uint32_t timeout_ms)
{
    im_sfc_cdt_transfer_t transfer;

    transfer = (im_sfc_cdt_transfer_t){0};
    transfer.execution.command_index = command_index;
    transfer.execution.data_enabled = data_enabled;
    transfer.execution.direction = direction;
    transfer.execution.row_address = row_address;
    transfer.execution.column_address = column_address;
    transfer.execution.status_address0 = status_address;
    transfer.execution.data_transfer.operation_mode = operation_mode;
    transfer.execution.data_transfer.transfer_length = transfer_length;
    if (data_enabled) {
        if (direction == HAL_SFC_DIRECTION_READ) {
            transfer.buffers.rx_buffer = buffer;
        } else {
            transfer.buffers.tx_buffer = buffer;
        }
    }

    return im_sfc_cdt_transfer(sfc, &transfer, timeout_ms);
}

static error_code_t im_sfc_nand_feature_get(im_sfc_t *sfc,
                                            uint8_t address,
                                            uint8_t *value_out)
{
    return im_sfc_nand_cdt_command(sfc,
                                   IM_SFC_NAND_CDT_GET_FEATURE,
                                   true,
                                   HAL_SFC_DIRECTION_READ,
                                   0U,
                                   0U,
                                   address,
                                   1U,
                                   value_out,
                                   HAL_SFC_OPERATION_CPU,
                                   0U);
}

static error_code_t im_sfc_nand_feature_set(im_sfc_t *sfc,
                                            uint8_t address,
                                            uint8_t value)
{
    uint8_t buffer = value;
    error_code_t ret;

    /* 部分芯片写 feature 要求 WEL=1；不需要的芯片该命令无副作用。 */
    ret = im_sfc_nand_cdt_command(sfc,
                                  IM_SFC_NAND_CDT_WRITE_ENABLE_SINGLE,
                                  false,
                                  HAL_SFC_DIRECTION_READ,
                                  0U,
                                  0U,
                                  0U,
                                  0U,
                                  NULL,
                                  HAL_SFC_OPERATION_CPU,
                                  0U);
    if (ret != IM_OK) {
        return ret;
    }

    return im_sfc_nand_cdt_command(sfc,
                                   IM_SFC_NAND_CDT_SET_FEATURE,
                                   true,
                                   HAL_SFC_DIRECTION_WRITE,
                                   0U,
                                   0U,
                                   address,
                                   1U,
                                   &buffer,
                                   HAL_SFC_OPERATION_CPU,
                                   IM_SFC_NAND_FEATURE_TIMEOUT_MS);
}

static error_code_t im_sfc_nand_feature_write(im_sfc_t *sfc,
                                              uint8_t address,
                                              uint8_t mask,
                                              uint8_t value)
{
    uint8_t current;
    error_code_t ret;

    ret = im_sfc_nand_feature_get(sfc, address, &current);
    if (ret != IM_OK) {
        return ret;
    }
    current = (uint8_t)((current & (uint8_t)~mask) | value);

    return im_sfc_nand_feature_set(sfc, address, current);
}

static uint32_t im_sfc_nand_row_address(uint32_t block, uint32_t page)
{
    return (block << IM_SFC_NAND_PAGE_SHIFT) | page;
}

static uint32_t im_sfc_nand_column_address(uint32_t row, uint32_t column, bool plane_select)
{
    if (plane_select && ((row & (1U << IM_SFC_NAND_PAGE_SHIFT)) != 0U)) {
        column |= IM_SFC_NAND_PLANE_COLUMN_MASK;
    }

    return column;
}

/* The column arrives plane-encoded; a chunk only adds its offset. */
static error_code_t im_sfc_nand_cdt_bounce(im_sfc_t *sfc,
                                           uint8_t command_index,
                                           hal_sfc_direction_t direction,
                                           uint32_t row_address,
                                           uint32_t column_address,
                                           uint32_t status_address,
                                           uint32_t transfer_length,
                                           uint8_t *buffer,
                                           uint32_t timeout_ms)
{
    uint32_t offset = 0U;
    uint32_t chunk;
    error_code_t ret;

    if ((sfc->dma_bounce == NULL) || (sfc->dma_bounce_size == 0U)) {
        return IM_ERR_INVALID_STATE;
    }
    /* One write must reach the Flash as a single program: a second pass would run
     * the CDT program entry again on the same page. */
    if ((direction == HAL_SFC_DIRECTION_WRITE) &&
        (transfer_length > sfc->dma_bounce_size)) {
        return IM_ERR_INVALID_PARAM;
    }

    while (offset < transfer_length) {
        chunk = transfer_length - offset;
        if (chunk > sfc->dma_bounce_size) {
            chunk = sfc->dma_bounce_size;
        }
        if (direction == HAL_SFC_DIRECTION_WRITE) {
            memcpy(sfc->dma_bounce, &buffer[offset], chunk);
        }
        ret = im_sfc_nand_cdt_command(sfc,
                                      command_index,
                                      true,
                                      direction,
                                      row_address,
                                      column_address + offset,
                                      status_address,
                                      chunk,
                                      sfc->dma_bounce,
                                      HAL_SFC_OPERATION_DMA,
                                      timeout_ms);
        if (ret != IM_OK) {
            return ret;
        }
        if (direction == HAL_SFC_DIRECTION_READ) {
            memcpy(&buffer[offset], sfc->dma_bounce, chunk);
        }
        offset += chunk;
    }

    return IM_OK;
}

/* Data-phase entry: picks the data path and bounces unaligned DMA buffers. */
static error_code_t im_sfc_nand_cdt_data_command(im_sfc_t *sfc,
                                                 uint8_t command_index,
                                                 hal_sfc_direction_t direction,
                                                 uint32_t row_address,
                                                 uint32_t column_address,
                                                 uint32_t status_address,
                                                 uint32_t transfer_length,
                                                 uint8_t *buffer,
                                                 uint32_t timeout_ms)
{
    hal_sfc_operation_mode_t operation_mode =
        im_sfc_data_path_select(transfer_length);

    if ((operation_mode == HAL_SFC_OPERATION_DMA) &&
        !im_sfc_dma_buffer_alignment_is_valid(buffer, transfer_length)) {
        return im_sfc_nand_cdt_bounce(sfc,
                                      command_index,
                                      direction,
                                      row_address,
                                      column_address,
                                      status_address,
                                      transfer_length,
                                      buffer,
                                      timeout_ms);
    }

    return im_sfc_nand_cdt_command(sfc,
                                   command_index,
                                   true,
                                   direction,
                                   row_address,
                                   column_address,
                                   status_address,
                                   transfer_length,
                                   buffer,
                                   operation_mode,
                                   timeout_ms);
}

static const im_sfc_nand_flash_info_t *im_sfc_nand_table_match(uint8_t mid,
                                                               uint8_t did,
                                                               uint8_t did_extra)
{
    const im_sfc_nand_flash_info_t *match;
    uint32_t index;

    for (index = 0U; index < (sizeof(im_sfc_nand_vendor_tables) /
                              sizeof(im_sfc_nand_vendor_tables[0])); index++) {
        match = im_sfc_nand_vendor_tables[index].match(mid, did, did_extra);
        if (match != NULL) {
            return match;
        }
    }

    return NULL;
}

static error_code_t im_sfc_nand_read_chip_id_index(im_sfc_t *sfc,
                                                   uint8_t command_index,
                                                   uint32_t *chip_id_out)
{
    uint8_t chip_id[3] = {0U};
    error_code_t ret;

    ret = im_sfc_nand_cdt_command(sfc,
                                  command_index,
                                  true,
                                  HAL_SFC_DIRECTION_READ,
                                  0U,
                                  0U,
                                  0U,
                                  (uint32_t)sizeof(chip_id),
                                  chip_id,
                                  HAL_SFC_OPERATION_CPU,
                                  0U);
    if (ret != IM_OK) {
        return ret;
    }

    *chip_id_out = ((uint32_t)chip_id[0] << 16) |
                   ((uint32_t)chip_id[1] << 8) |
                   (uint32_t)chip_id[2];

    return IM_OK;
}

static error_code_t im_sfc_nand_read_chip_id(im_sfc_t *sfc, uint32_t *chip_id_out)
{
    return im_sfc_nand_read_chip_id_index(sfc,
                                          IM_SFC_NAND_CDT_READ_ID,
                                          chip_id_out);
}

static error_code_t im_sfc_nand_features_enable(im_sfc_nand_t *nand)
{
    const im_sfc_nand_flash_info_t *info = &nand->flash_info;
    uint8_t config = 0U;
    error_code_t ret;

    /* Release block protection: parts like the GD5F1GQ5x power up with
     * BP2-BP0=111 (all blocks locked), which makes every erase/program
     * fail with E_FAIL. Keep the remaining A0h fields untouched. */
    ret = im_sfc_nand_feature_write(&nand->sfc, IM_SFC_NAND_PROTECT_REGISTER,
                                    IM_SFC_NAND_PROTECT_BP_MASK, 0U);
    if (ret != IM_OK) {
        return ret;
    }

    if ((info->quad_enable.mask != 0U) &&
        (info->ecc_enable.mask != 0U) &&
        (info->quad_enable.address == info->ecc_enable.address)) {
        ret = im_sfc_nand_feature_write(&nand->sfc,
                                        info->quad_enable.address,
                                        (uint8_t)(info->quad_enable.mask |
                                                  info->ecc_enable.mask),
                                        (uint8_t)(info->quad_enable.value |
                                                  info->ecc_enable.value));
        if (ret != IM_OK) {
            return ret;
        }
    } else {
        if (info->quad_enable.mask != 0U) {
            ret = im_sfc_nand_feature_write(&nand->sfc,
                                            info->quad_enable.address,
                                            info->quad_enable.mask,
                                            info->quad_enable.value);
            if (ret != IM_OK) {
                return ret;
            }
        }
        if (info->ecc_enable.mask != 0U) {
            ret = im_sfc_nand_feature_write(&nand->sfc,
                                            info->ecc_enable.address,
                                            info->ecc_enable.mask,
                                            info->ecc_enable.value);
            if (ret != IM_OK) {
                return ret;
            }
        }
    }

    if ((info->quad_enable.mask != 0U) ||
        (info->ecc_enable.mask != 0U)) {
        ret = im_sfc_nand_feature_get(&nand->sfc,
                                      (info->ecc_enable.mask != 0U) ?
                                          info->ecc_enable.address :
                                          info->quad_enable.address,
                                      &config);
        if (ret != IM_OK) {
            return ret;
        }
        if (((config & info->quad_enable.mask) != info->quad_enable.value) ||
            ((config & info->ecc_enable.mask) != info->ecc_enable.value)) {
            IM_LOGE("sfc nand: feature readback 0x%02x expected "
                    "quad mask/value=0x%02x/0x%02x "
                    "ecc mask/value=0x%02x/0x%02x",
                    (unsigned int)config,
                    (unsigned int)info->quad_enable.mask,
                    (unsigned int)info->quad_enable.value,
                    (unsigned int)info->ecc_enable.mask,
                    (unsigned int)info->ecc_enable.value);
            return IM_ERR_IO;
        }
        IM_LOGI("sfc nand: feature=0x%02x (quad=%s ecc=%s)",
                (unsigned int)config,
                ((config & info->quad_enable.mask) != 0U) ? "on" : "off",
                ((config & info->ecc_enable.mask) != 0U) ? "on" : "off");
    }

    return IM_OK;
}

/*
 * Program a page using the sequence validated by the SDK NAND performance and
 * stability tests: WREN and PROGRAM LOAD share one direct transaction, then
 * PROGRAM EXECUTE and its OIP poll run as a separate CDT chain. Keeping the
 * data phase out of the CDT write entry avoids relying on a four-entry CDT
 * chain for a two-command NAND operation and matches the hardware path proven
 * on the same FS35SQA001G EVB.
 */
static error_code_t im_sfc_nand_program_write(
    im_sfc_nand_t *nand, uint32_t row, uint32_t column,
    const uint8_t *buffer, uint32_t length, uint32_t timeout_ms)
{
    im_sfc_direct_transfer_t transfer;
    hal_sfc_operation_mode_t operation_mode;
    error_code_t ret;

    if (im_sfc_data_path_select(length) == HAL_SFC_OPERATION_DMA &&
        !im_sfc_dma_buffer_alignment_is_valid(buffer, length)) {
        operation_mode = HAL_SFC_OPERATION_CPU;
    } else {
        operation_mode = im_sfc_data_path_select(length);
    }

    transfer = (im_sfc_direct_transfer_t){0};
    transfer.execution.direction = HAL_SFC_DIRECTION_WRITE;
    transfer.execution.phase_count = 2U;
    transfer.execution.phases[0].phase.command_enabled = true;
    transfer.execution.phases[0].phase.command = IM_SFC_NAND_CMD_WRITE_ENABLE;
    transfer.execution.phases[0].phase.transfer_mode =
        HAL_SFC_TRANSFER_STANDARD_SPI;
    transfer.execution.phases[1].phase.command_enabled = true;
    transfer.execution.phases[1].phase.command =
        (nand->quad_enabled && nand->flash_info.need_quad) ?
            IM_SFC_NAND_CMD_PROGRAM_LOAD_QUAD :
            IM_SFC_NAND_CMD_PROGRAM_LOAD;
    transfer.execution.phases[1].phase.address_width = 2U;
    transfer.execution.phases[1].phase.data_enabled = true;
    transfer.execution.phases[1].phase.data_endian = HAL_SFC_ENDIAN_LSB_FIRST;
    transfer.execution.phases[1].phase.word_unit = HAL_SFC_WORD_UNIT_1BYTE;
    transfer.execution.phases[1].phase.transfer_mode =
        (nand->quad_enabled && nand->flash_info.need_quad) ?
            HAL_SFC_TRANSFER_QUAD_INPUT_OUTPUT_SPI :
            HAL_SFC_TRANSFER_STANDARD_SPI;
    transfer.execution.phases[1].device_address = column;
    transfer.execution.data_transfer.operation_mode = operation_mode;
    transfer.execution.data_transfer.transfer_length = length;
    transfer.buffers.tx_buffer = buffer;

    ret = im_sfc_direct_transfer(&nand->sfc, &transfer, timeout_ms);
    if (ret != IM_OK) {
        return ret;
    }

    return im_sfc_nand_cdt_command(&nand->sfc,
                                   IM_SFC_NAND_CDT_PROGRAM_EXECUTE,
                                   false,
                                   HAL_SFC_DIRECTION_READ,
                                   row,
                                   0U,
                                   IM_SFC_NAND_STATUS_REGISTER,
                                   0U,
                                   NULL,
                                   HAL_SFC_OPERATION_CPU,
                                   timeout_ms);
}

static void im_sfc_nand_state_sync(im_sfc_nand_t *nand)
{
    if (nand->sfc.state == IM_SFC_STATE_ERROR) {
        nand->state = IM_SFC_NAND_STATE_ERROR;
    } else {
        nand->state = IM_SFC_NAND_STATE_READY;
    }
}

static error_code_t im_sfc_nand_state_check(im_sfc_nand_t *nand)
{
    if (nand->state == IM_SFC_NAND_STATE_UNINITIALIZED) {
        return IM_ERR_NOT_READY;
    }
    if (nand->state == IM_SFC_NAND_STATE_ERROR) {
        return IM_ERR_INVALID_STATE;
    }
    if (nand->state != IM_SFC_NAND_STATE_READY) {
        return IM_ERR_BUSY;
    }

    return IM_OK;
}

error_code_t im_sfc_nand_config_default(im_sfc_nand_config_t *config_out)
{
    error_code_t ret;

    IM_PARAM_CHECK(config_out != NULL);

    ret = im_sfc_config_default(&config_out->sfc_config);
    if (ret != IM_OK) {
        return ret;
    }

    config_out->clock_rate_hz = IM_SFC_NAND_DEFAULT_CLOCK_HZ;
    config_out->param_offset = (uint32_t)CONFIG_MIDDLEWARE_SFC_NAND_PARAM_OFFSET;
    config_out->sample_delay_work = IM_SFC_DEFAULT_SAMPLE_DELAY;

    return IM_OK;
}

static error_code_t im_sfc_nand_read_internal(im_sfc_nand_t *nand,
                                              uint32_t block,
                                              uint32_t page,
                                              uint32_t column,
                                              uint8_t *buffer,
                                              uint32_t length,
                                              uint32_t timeout_ms)
{
    uint32_t row;
    uint8_t command_index;
    error_code_t ret;

    /* A failed ECC-status query must not expose the preceding page's state. */
    nand->ecc_status = (im_sfc_nand_ecc_status_t){0};

    row = im_sfc_nand_row_address(block, page);
    column = im_sfc_nand_column_address(row,
                                        column,
                                        nand->flash_info.plane_select);
    command_index = (nand->quad_enabled && nand->flash_info.need_quad) ?
                    IM_SFC_NAND_CDT_READ_PAGE_QUAD :
                    IM_SFC_NAND_CDT_READ_PAGE;

    ret = im_sfc_nand_cdt_data_command(&nand->sfc,
                                       command_index,
                                       HAL_SFC_DIRECTION_READ,
                                       row,
                                       column,
                                       IM_SFC_NAND_STATUS_REGISTER,
                                       length,
                                       buffer,
                                       timeout_ms);
    if (ret != IM_OK) {
        return ret;
    }

    if (nand->flash_info.ecc_layout.status.mask != 0U) {
        uint8_t status_byte = 0U;

        ret = im_sfc_nand_feature_get(&nand->sfc,
                                      nand->flash_info.ecc_layout.status.address,
                                       &status_byte);
        if (ret == IM_OK) {
            nand->ecc_status.status =
                (uint8_t)((status_byte & nand->flash_info.ecc_layout.status.mask) >>
                          nand->flash_info.ecc_layout.status.shift);
        }
        if ((ret == IM_OK) && (nand->flash_info.ecc_layout.count.mask != 0U)) {
            uint8_t count_byte = 0U;

            ret = im_sfc_nand_feature_get(&nand->sfc,
                                          nand->flash_info.ecc_layout.count.address,
                                           &count_byte);
            if (ret == IM_OK) {
                nand->ecc_status.count =
                    (uint8_t)((count_byte & nand->flash_info.ecc_layout.count.mask) >>
                              nand->flash_info.ecc_layout.count.shift);
            }
        }
    }

    return ret;
}

/* Some NAND burn images carry a single "all" partition instead of the
 * product uboot/fs/data layout. Normalize that snapshot at runtime so the
 * boot payload stays protected in the first 8 MiB and DFS can auto-mount both
 * /fs and /data from the remaining device. */
#define IM_SFC_NAND_ALL_PARTITION_NAME   "all"
#define IM_SFC_NAND_UBOOT_PARTITION_NAME "uboot"
#define IM_SFC_NAND_FS_PARTITION_NAME    "fs"
#define IM_SFC_NAND_DATA_PARTITION_NAME  "data"
#define IM_SFC_NAND_BOOT_PARTITION_BYTES (8U * 1024U * 1024U)
#define IM_SFC_NAND_FS_PARTITION_BYTES   (40U * 1024U * 1024U)

static uint32_t im_sfc_nand_chip_bytes(const im_sfc_nand_t *nand)
{
    uint64_t chip_bytes;

    chip_bytes = (uint64_t)nand->flash_info.block_count *
                 (uint64_t)nand->flash_info.page_size *
                 (uint64_t)nand->flash_info.pages_per_block;
    return (chip_bytes <= UINT32_MAX) ? (uint32_t)chip_bytes : 0U;
}

static void im_sfc_nand_normalize_all_partition(im_sfc_nand_t *nand)
{
    im_sfc_nand_partition_t original;
    uint32_t chip_bytes;

    if ((nand->partitions.num_partition_info != 1U) ||
        (memchr(nand->partitions.partition[0].name, '\0',
                sizeof(nand->partitions.partition[0].name)) == NULL) ||
        (strcmp(nand->partitions.partition[0].name,
                IM_SFC_NAND_ALL_PARTITION_NAME) != 0)) {
        return;
    }

    original = nand->partitions.partition[0];
    chip_bytes = im_sfc_nand_chip_bytes(nand);
    if ((chip_bytes <=
         (IM_SFC_NAND_BOOT_PARTITION_BYTES + IM_SFC_NAND_FS_PARTITION_BYTES)) ||
        (original.offset != 0U) ||
        ((original.size != 0U) && (original.size != chip_bytes) &&
         (original.size != UINT32_MAX))) {
        IM_LOGW("sfc nand: leave all partition unmodified "
                "(offset 0x%lx size 0x%lx chip 0x%lx)",
                (unsigned long)original.offset,
                (unsigned long)original.size,
                (unsigned long)chip_bytes);
        return;
    }

    memset(&nand->partitions.partition[0], 0,
           sizeof(nand->partitions.partition[0]));
    strncpy(nand->partitions.partition[0].name,
            IM_SFC_NAND_UBOOT_PARTITION_NAME,
            sizeof(nand->partitions.partition[0].name) - 1U);
    nand->partitions.partition[0].offset = 0U;
    nand->partitions.partition[0].size =
        IM_SFC_NAND_BOOT_PARTITION_BYTES;
    nand->partitions.partition[0].mask_flags = original.mask_flags;
    nand->partitions.partition[0].manager_mode = original.manager_mode;

    memset(&nand->partitions.partition[1], 0,
           sizeof(nand->partitions.partition[1]));
    strncpy(nand->partitions.partition[1].name,
            IM_SFC_NAND_FS_PARTITION_NAME,
            sizeof(nand->partitions.partition[1].name) - 1U);
    nand->partitions.partition[1].offset =
        IM_SFC_NAND_BOOT_PARTITION_BYTES;
    nand->partitions.partition[1].size =
        IM_SFC_NAND_FS_PARTITION_BYTES;
    nand->partitions.partition[1].mask_flags = original.mask_flags;
    nand->partitions.partition[1].manager_mode = original.manager_mode;

    memset(&nand->partitions.partition[2], 0,
           sizeof(nand->partitions.partition[2]));
    strncpy(nand->partitions.partition[2].name,
            IM_SFC_NAND_DATA_PARTITION_NAME,
            sizeof(nand->partitions.partition[2].name) - 1U);
    nand->partitions.partition[2].offset =
        IM_SFC_NAND_BOOT_PARTITION_BYTES + IM_SFC_NAND_FS_PARTITION_BYTES;
    nand->partitions.partition[2].size =
        chip_bytes - nand->partitions.partition[2].offset;
    nand->partitions.partition[2].mask_flags = original.mask_flags;
    nand->partitions.partition[2].manager_mode = original.manager_mode;
    nand->partitions.num_partition_info = 3U;

    /* A subsequent shell/sfc rebuild replaces this table by re-running
     * im_sfc_nand_init(), so it receives the normalized layout too. */
    IM_LOGI("sfc nand: normalized all partition -> uboot 0x%lx..0x%lx, "
            "fs 0x%lx..0x%lx, data 0x%lx..0x%lx",
            (unsigned long)nand->partitions.partition[0].offset,
            (unsigned long)(nand->partitions.partition[0].offset +
                            nand->partitions.partition[0].size),
            (unsigned long)nand->partitions.partition[1].offset,
            (unsigned long)(nand->partitions.partition[1].offset +
                            nand->partitions.partition[1].size),
            (unsigned long)nand->partitions.partition[2].offset,
            (unsigned long)(nand->partitions.partition[2].offset +
                            nand->partitions.partition[2].size));
}

static void im_sfc_nand_partitions_read(im_sfc_nand_t *nand,
                                         uint32_t param_offset)
{
    im_sfc_nand_burner_params_t params;
    uint8_t *buffer = (uint8_t *)&params;
    uint32_t block_size;
    uint32_t done = 0U;
    error_code_t ret;

    nand->partitions = (im_sfc_nand_partitions_t){0};

    block_size = nand->flash_info.page_size * nand->flash_info.pages_per_block;
    if (block_size == 0U) {
        return;
    }

    memset(&params, 0, sizeof(params));
    while (done < sizeof(params)) {
        uint32_t offset = param_offset + done;
        uint32_t column = offset % nand->flash_info.page_size;
        uint32_t page = (offset / nand->flash_info.page_size) %
                        nand->flash_info.pages_per_block;
        uint32_t block = offset / block_size;
        uint32_t chunk = sizeof(params) - done;
        uint32_t page_remaining = nand->flash_info.page_size - column;

        if (chunk > page_remaining) {
            chunk = page_remaining;
        }

        ret = im_sfc_nand_read_internal(nand,
                                        block,
                                        page,
                                        column,
                                        buffer + done,
                                        chunk,
                                        0U);
        if (ret != IM_OK) {
            IM_LOGE("sfc nand: param block read failed at 0x%lx ret=%d",
                    (unsigned long)param_offset, (int)ret);
            return;
        }
        done += chunk;
    }

    if ((params.magic != IM_SFC_NAND_MAGIC) ||
        (params.partition_num < 0) ||
        ((uint32_t)params.partition_num > IM_SFC_NAND_PARTITION_MAX)) {
        IM_LOGW("sfc nand: param block invalid at 0x%lx (magic 0x%lx num %ld), no partition registered",
                (unsigned long)param_offset,
                (unsigned long)params.magic,
                (long)params.partition_num);
        return;
    }

    nand->partitions.num_partition_info = (uint32_t)params.partition_num;
    memcpy(nand->partitions.partition, params.partition,
           (uint32_t)params.partition_num *
           sizeof(params.partition[0]));
    im_sfc_nand_normalize_all_partition(nand);
}

static error_code_t im_sfc_nand_clock_switch(im_sfc_nand_t *nand,
                                             uint32_t clock_rate_hz,
                                             uint8_t sample_delay,
                                             uint32_t *actual_hz_out)
{
    im_sfc_clock_timing_t timing;
    uint32_t max_hz;
    uint32_t rate_hz;

    max_hz = nand->flash_info.need_quad ? IM_SFC_CLOCK_MAX_QUAD_HZ: IM_SFC_CLOCK_MAX_STANDARD_HZ;
    rate_hz = (clock_rate_hz > max_hz) ? max_hz : clock_rate_hz;

    timing.hold_ns = nand->flash_info.t_hold;
    timing.setup_ns = nand->flash_info.t_setup;
    timing.deselect_ns = (nand->flash_info.t_shsl_read > nand->flash_info.t_shsl_write) ?
                         nand->flash_info.t_shsl_read : nand->flash_info.t_shsl_write;
    timing.sample_delay = sample_delay;

    return im_sfc_clock_config(&nand->sfc, rate_hz, &timing, actual_hz_out);
}

error_code_t im_sfc_nand_clock_config(im_sfc_nand_t *nand,
                                      uint32_t clock_rate_hz,
                                      uint8_t sample_delay,
                                      uint32_t *actual_hz_out)
{
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);

    if (nand->state == IM_SFC_NAND_STATE_UNINITIALIZED) {
        return IM_ERR_NOT_READY;
    }

    if (os_mutex_try_lock(&nand->lock) == 0) {
        return IM_ERR_BUSY;
    }
    ret = im_sfc_nand_state_check(nand);
    if (ret == IM_OK) {
        nand->state = IM_SFC_NAND_STATE_BUSY;
        ret = im_sfc_nand_clock_switch(nand, clock_rate_hz, sample_delay, actual_hz_out);
        im_sfc_nand_state_sync(nand);
    }
    os_mutex_unlock(&nand->lock);

    return ret;
}

error_code_t im_sfc_nand_init(im_sfc_nand_t *nand, const im_sfc_nand_config_t *config)
{
    const im_sfc_nand_flash_info_t *match;
    uint8_t sample_delay_work;
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    IM_PARAM_CHECK(config != NULL);
    if (nand->state == IM_SFC_NAND_STATE_BUSY) {
        return IM_ERR_BUSY;
    }
    if (nand->state == IM_SFC_NAND_STATE_READY) {
        return IM_ERR_ALREADY_EXISTS;
    }
    if (config->sample_delay_work > HAL_SFC_SAMPLE_DELAY_CODE_MAX) {
        return IM_ERR_INVALID_PARAM;
    }
    sample_delay_work = (config->sample_delay_work == 0U) ?
                        IM_SFC_DEFAULT_SAMPLE_DELAY : config->sample_delay_work;

    ret = im_sfc_init(&nand->sfc, &config->sfc_config);
    if (ret != IM_OK) {
        return ret;
    }

    nand->flash_info = (im_sfc_nand_flash_info_t){0};
    nand->chip_id = 0U;
    nand->quad_enabled = false;
    nand->ecc_status = (im_sfc_nand_ecc_status_t){0};

    os_mutex_init(&nand->lock);

    ret = im_sfc_nand_cdt_build(&nand->sfc);
    if (ret != IM_OK) {
        goto out;
    }

    ret = im_sfc_nand_cdt_command(&nand->sfc,
                                  IM_SFC_NAND_CDT_RESET,
                                  false,
                                  HAL_SFC_DIRECTION_READ,
                                  0U,
                                  0U,
                                  0U,
                                  0U,
                                  NULL,
                                  HAL_SFC_OPERATION_CPU,
                                  0U);
    if (ret != IM_OK) {
        goto out;
    }
    sys_time_delay_ms(5U);

    ret = im_sfc_nand_read_chip_id(&nand->sfc, &nand->chip_id);
    if (ret != IM_OK) {
        goto out;
    }

    match = im_sfc_nand_table_match((uint8_t)(nand->chip_id >> 16),
                                    (uint8_t)(nand->chip_id >> 8),
                                    (uint8_t)nand->chip_id);
    if (match == NULL) {
        /* 裸发读回的字节可能错位：换 00h 假地址表项重读一次再匹配。 */
        ret = im_sfc_nand_read_chip_id_index(&nand->sfc,
                                             IM_SFC_NAND_CDT_READ_ID_DMY,
                                              &nand->chip_id);
        if (ret != IM_OK) {
            goto out;
        }
        match = im_sfc_nand_table_match((uint8_t)(nand->chip_id >> 16),
                                        (uint8_t)(nand->chip_id >> 8),
                                        (uint8_t)nand->chip_id);
    }
    if (match == NULL) {
        IM_LOGA("SFC NAND chip id 0x%06lx is not in the built-in tables",
                (unsigned long)nand->chip_id);
        ret = IM_ERR_NO_DEVICE;
        goto out;
    }
    nand->flash_info = *match;

    ret = im_sfc_dma_bounce_resize(&nand->sfc,
                                   nand->flash_info.page_size +
                                   nand->flash_info.spare_size);
    if (ret != IM_OK) {
        goto out;
    }

    if (config->clock_rate_hz != 0U) {
        ret = im_sfc_nand_clock_switch(nand,
                                       config->clock_rate_hz,
                                       sample_delay_work,
                                       NULL);
        if (ret != IM_OK) {
            goto out;
        }
    }

    ret = im_sfc_nand_features_enable(nand);
    if (ret != IM_OK) {
        goto out;
    }
    nand->quad_enabled = nand->flash_info.need_quad;

    im_sfc_nand_partitions_read(nand, config->param_offset);

    nand->state = IM_SFC_NAND_STATE_READY;

    return IM_OK;

out:
    (void)im_sfc_deinit(&nand->sfc);
    os_mutex_uninit(&nand->lock);
    nand->flash_info = (im_sfc_nand_flash_info_t){0};
    nand->chip_id = 0U;
    nand->quad_enabled = false;
    nand->ecc_status = (im_sfc_nand_ecc_status_t){0};
    nand->state = IM_SFC_NAND_STATE_UNINITIALIZED;

    return ret;
}

error_code_t im_sfc_nand_deinit(im_sfc_nand_t *nand)
{
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);

    if (nand->state == IM_SFC_NAND_STATE_BUSY) {
        return IM_ERR_BUSY;
    }
    if (nand->state == IM_SFC_NAND_STATE_UNINITIALIZED) {
        return IM_ERR_NOT_READY;
    }

    ret = im_sfc_deinit(&nand->sfc);
    if (ret != IM_OK) {
        return ret;
    }

    os_mutex_uninit(&nand->lock);
    nand->flash_info = (im_sfc_nand_flash_info_t){0};
    nand->chip_id = 0U;
    nand->quad_enabled = false;
    nand->ecc_status = (im_sfc_nand_ecc_status_t){0};
    nand->state = IM_SFC_NAND_STATE_UNINITIALIZED;

    return IM_OK;
}

im_sfc_nand_state_t im_sfc_nand_get_state(const im_sfc_nand_t *nand)
{
    return (nand != NULL) ? (im_sfc_nand_state_t)nand->state : IM_SFC_NAND_STATE_UNINITIALIZED;
}

error_code_t im_sfc_nand_read(im_sfc_nand_t *nand,
                              uint32_t block,
                              uint32_t page,
                              uint32_t column,
                              uint8_t *buffer,
                              uint32_t length,
                              uint32_t timeout_ms)
{
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    IM_PARAM_CHECK(buffer != NULL);
    IM_PARAM_CHECK(length != 0U);
    if ((block >= nand->flash_info.block_count) ||
        (page >= nand->flash_info.pages_per_block) ||
        (column > (nand->flash_info.page_size + nand->flash_info.spare_size)) ||
        (length > (nand->flash_info.page_size + nand->flash_info.spare_size - column))) {
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&nand->lock);
    ret = im_sfc_nand_state_check(nand);
    if (ret != IM_OK) {
        os_mutex_unlock(&nand->lock);

        return ret;
    }

    nand->state = IM_SFC_NAND_STATE_BUSY;
    ret = im_sfc_nand_read_internal(nand,
                                    block,
                                    page,
                                    column,
                                    buffer,
                                    length,
                                    timeout_ms);
    im_sfc_nand_state_sync(nand);
    os_mutex_unlock(&nand->lock);

    return ret;
}

error_code_t im_sfc_nand_read_with_ecc_status(
    im_sfc_nand_t *nand,
    uint32_t block,
    uint32_t page,
    uint32_t column,
    uint8_t *buffer,
    uint32_t length,
    uint32_t timeout_ms,
    im_sfc_nand_ecc_status_t *status_out)
{
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    IM_PARAM_CHECK(status_out != NULL);
    IM_PARAM_CHECK(buffer != NULL);
    IM_PARAM_CHECK(length != 0U);
    *status_out = (im_sfc_nand_ecc_status_t){0};
    if ((block >= nand->flash_info.block_count) ||
        (page >= nand->flash_info.pages_per_block) ||
        (column > (nand->flash_info.page_size + nand->flash_info.spare_size)) ||
        (length > (nand->flash_info.page_size + nand->flash_info.spare_size - column))) {
        return IM_ERR_INVALID_PARAM;
    }
    if (nand->flash_info.ecc_layout.status.mask == 0U) {
        return IM_ERR_UNSUPPORTED;
    }

    os_mutex_lock(&nand->lock);
    ret = im_sfc_nand_state_check(nand);
    if (ret != IM_OK) {
        os_mutex_unlock(&nand->lock);

        return ret;
    }

    nand->state = IM_SFC_NAND_STATE_BUSY;
    ret = im_sfc_nand_read_internal(nand,
                                    block,
                                    page,
                                    column,
                                    buffer,
                                    length,
                                    timeout_ms);
    if (ret == IM_OK) {
        *status_out = nand->ecc_status;
    }
    im_sfc_nand_state_sync(nand);
    os_mutex_unlock(&nand->lock);

    return ret;
}

error_code_t im_sfc_nand_write(im_sfc_nand_t *nand,
                               uint32_t block,
                               uint32_t page,
                               uint32_t column,
                               const uint8_t *buffer,
                               uint32_t length,
                               uint32_t timeout_ms)
{
    uint32_t row;
    uint8_t status_byte;
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    IM_PARAM_CHECK(buffer != NULL);
    IM_PARAM_CHECK(length != 0U);
    if ((block >= nand->flash_info.block_count) ||
        (page >= nand->flash_info.pages_per_block) ||
        (column > (nand->flash_info.page_size + nand->flash_info.spare_size)) ||
        (length > (nand->flash_info.page_size + nand->flash_info.spare_size - column))) {
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&nand->lock);
    ret = im_sfc_nand_state_check(nand);
    if (ret != IM_OK) {
        os_mutex_unlock(&nand->lock);

        return ret;
    }

    nand->state = IM_SFC_NAND_STATE_BUSY;
    row = im_sfc_nand_row_address(block, page);
    column = im_sfc_nand_column_address(row,
                                        column,
                                        nand->flash_info.plane_select);
    ret = im_sfc_nand_program_write(nand,
                                           row,
                                           column,
                                           buffer,
                                           length,
                                           timeout_ms);
    if (ret != IM_OK) {
        goto exit;
    }

    ret = im_sfc_nand_feature_get(&nand->sfc, IM_SFC_NAND_STATUS_REGISTER, &status_byte);
    if (ret != IM_OK) {
        goto exit;
    }
    if ((status_byte & IM_SFC_NAND_STATUS_P_FAIL_MASK) != 0U) {
        IM_LOGE("sfc nand: program failed block=%lu page=%u column=%lu "
                "length=%lu status=0x%02x",
                (unsigned long)block,
                (unsigned)page,
                (unsigned long)column,
                (unsigned long)length,
                (unsigned)status_byte);
        ret = IM_ERR_IO;
    }

exit:
    im_sfc_nand_state_sync(nand);
    os_mutex_unlock(&nand->lock);

    return ret;
}

error_code_t im_sfc_nand_erase(im_sfc_nand_t *nand,
                               uint32_t block,
                               uint32_t timeout_ms)
{
    uint32_t row;
    uint8_t status_byte;
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    if (block >= nand->flash_info.block_count) {
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&nand->lock);
    ret = im_sfc_nand_state_check(nand);
    if (ret != IM_OK) {
        os_mutex_unlock(&nand->lock);

        return ret;
    }

    nand->state = IM_SFC_NAND_STATE_BUSY;
    row = im_sfc_nand_row_address(block, 0U);

    ret = im_sfc_nand_cdt_command(&nand->sfc,
                                  IM_SFC_NAND_CDT_ERASE_ENABLE,
                                  false,
                                  HAL_SFC_DIRECTION_READ,
                                  row,
                                  0U,
                                  IM_SFC_NAND_STATUS_REGISTER,
                                  0U,
                                  NULL,
                                  HAL_SFC_OPERATION_CPU,
                                  timeout_ms);
    if (ret != IM_OK) {
        goto exit;
    }

    ret = im_sfc_nand_feature_get(&nand->sfc, IM_SFC_NAND_STATUS_REGISTER, &status_byte);
    if (ret != IM_OK) {
        goto exit;
    }
    if ((status_byte & IM_SFC_NAND_STATUS_E_FAIL_MASK) != 0U) {
        IM_LOGE("sfc nand: erase failed block=%lu status=0x%02x",
                (unsigned long)block,
                (unsigned)status_byte);
        ret = IM_ERR_IO;
    }

exit:
    im_sfc_nand_state_sync(nand);
    os_mutex_unlock(&nand->lock);

    return ret;
}

error_code_t im_sfc_nand_is_bad_block(im_sfc_nand_t *nand,
                                      uint32_t block,
                                      bool *bad_out)
{
    uint8_t spare_byte = 0U;
    uint32_t page;
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    IM_PARAM_CHECK(bad_out != NULL);
    if (block >= nand->flash_info.block_count) {
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&nand->lock);
    ret = im_sfc_nand_state_check(nand);
    if (ret != IM_OK) {
        os_mutex_unlock(&nand->lock);

        return ret;
    }

#ifdef CONFIG_MIDDLEWARE_SFC_NAND_SKIP_BADBLOCK
    *bad_out = false;
    os_mutex_unlock(&nand->lock);

    return IM_OK;
#else
    nand->state = IM_SFC_NAND_STATE_BUSY;
    for (page = 0U; page < 2U; page++) {
        ret = im_sfc_nand_read_internal(nand,
                                        block,
                                        page,
                                        nand->flash_info.page_size,
                                        &spare_byte,
                                        1U,
                                        0U);
        if (ret == IM_OK) {
            break;
        }
    }
    if (ret == IM_OK) {
        *bad_out = (spare_byte != 0xFFU);
    }
    im_sfc_nand_state_sync(nand);
    os_mutex_unlock(&nand->lock);

    return ret;
#endif
}

error_code_t im_sfc_nand_get_ecc_status(im_sfc_nand_t *nand,
                                        im_sfc_nand_ecc_status_t *status_out)
{
    error_code_t ret;

    IM_PARAM_CHECK(nand != NULL);
    IM_PARAM_CHECK(status_out != NULL);

    os_mutex_lock(&nand->lock);
    ret = im_sfc_nand_state_check(nand);
    if (ret != IM_OK) {
        os_mutex_unlock(&nand->lock);

        return ret;
    }
    if (nand->flash_info.ecc_layout.status.mask == 0U) {
        os_mutex_unlock(&nand->lock);

        return IM_ERR_UNSUPPORTED;
    }

    *status_out = nand->ecc_status;
    os_mutex_unlock(&nand->lock);

    return IM_OK;
}
