#include "im_sfc_nand_table.h"
#include "im_utils.h"

/*
 * FORESEE SPI NAND table. Geometry comes from the legacy driver tables.
 * FS35SQA001G uses on-die ECC: B0[4] enables it, and C0[5:4] reports the
 * per-ECC-segment result (0=clean, 1=one bit corrected, 2/3=uncorrectable).
 */
static const im_sfc_nand_flash_info_t s_foresee_table[] = {
    { .name = "FS35ND01G-V1", .id = 0xCDA1, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 1024U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
    { .name = "FS35ND01G-V2", .id = 0xCDB1, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 1024U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
    { .name = "FS35ND02G", .id = 0xCDEB, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 2048U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
    { .name = "FS35ND01G-S1", .id = 0xCDEA, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 1024U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
    { .name = "FS35SQA001G", .id = 0xCD71, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 1024U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0xB0U, 0x01U, 0x01U },
      .ecc_enable = { 0xB0U, 0x10U, 0x10U },
      .ecc_layout = { .status = { 0xC0U, 0x30U, 4U },
                      .count = { 0U, 0U, 0U } } },
    { .name = "FS35SQA512M", .id = 0xCD70, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 512U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
    { .name = "FS35SQA002G", .id = 0xCD72, .id_extra = 0xFF,
      .page_size = 2048U, .spare_size = 64U, .pages_per_block = 64U,
      .block_count = 2048U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
    { .name = "FS35SQA004G", .id = 0xCD53, .id_extra = 0xFF,
      .page_size = 4096U, .spare_size = 128U, .pages_per_block = 64U,
      .block_count = 2048U, .need_quad = true, .plane_select = false,
      .t_hold = 5U, .t_setup = 5U, .t_shsl_read = 20U, .t_shsl_write = 20U,
      .die_select = 0U,
      .quad_enable = { 0U, 0U, 0U },
      .ecc_enable = { 0U, 0U, 0U },
      .ecc_layout = { .status = { 0U, 0U, 0U }, .count = { 0U, 0U, 0U } } },
};

/**
 * @brief Match a FORESEE SPI NAND chip by JEDEC ID.
 * @param mid Manufacturer ID byte.
 * @param did Device ID byte.
 * @param did_extra Third ID byte; an entry with id_extra 0xFF matches any.
 * @return Pointer to the matching chip descriptor, or NULL.
 */
const im_sfc_nand_flash_info_t *im_sfc_nand_table_foresee_match(uint8_t mid,
                                                                uint8_t did,
                                                                uint8_t did_extra) {
    uint32_t index;

    if (mid != 0xCDU) {
        return NULL;
    }
    for (index = 0U; index < IM_ARRAY_SIZE(s_foresee_table); index++) {
        if ((s_foresee_table[index].id == (((uint16_t)mid << 8) | (uint16_t)did)) &&
            ((s_foresee_table[index].id_extra == 0xFFU) ||
             (s_foresee_table[index].id_extra == did_extra))) {
            return &s_foresee_table[index];
        }
    }

    return NULL;
}
