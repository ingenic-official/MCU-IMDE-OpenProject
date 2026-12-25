/**
 * @file ogc_fast_mem.h
 * @brief Small word-width memory helpers for the AI Camera Hub hot paths.
 *
 * The bundled newlib is built in size mode, so its memcpy/memset fall back to
 * byte loops. These helpers use the 32-bit RISC-V word width for aligned
 * regions and keep a byte fallback for the rare unaligned case.
 */
#ifndef OGC_FAST_MEM_H
#define OGC_FAST_MEM_H

#include <stddef.h>
#include <stdint.h>

typedef uint32_t ogc_u32_alias_t __attribute__((may_alias));

static inline void ogc_fast_fill(void *dst, uint8_t value, size_t bytes)
{
    uint8_t *out = (uint8_t *)dst;
    size_t head;
    size_t i;
    uint32_t word;
    ogc_u32_alias_t *words;

    if ((out == NULL) || (bytes == 0U)) {
        return;
    }

    head = (4U - ((uintptr_t)out & 3U)) & 3U;
    if (head > bytes) {
        head = bytes;
    }
    for (i = 0U; i < head; i++) {
        out[i] = value;
    }
    out += head;
    bytes -= head;

    word = (uint32_t)value * 0x01010101U;
    words = (ogc_u32_alias_t *)out;
    while (bytes >= 16U) {
        words[0] = word;
        words[1] = word;
        words[2] = word;
        words[3] = word;
        words += 4;
        bytes -= 16U;
    }
    while (bytes >= 4U) {
        *words++ = word;
        bytes -= 4U;
    }

    out = (uint8_t *)words;
    while (bytes-- != 0U) {
        *out++ = value;
    }
}

static inline void ogc_fast_copy(void *dst, const void *src, size_t bytes)
{
    uint8_t *out = (uint8_t *)dst;
    const uint8_t *in = (const uint8_t *)src;
    ogc_u32_alias_t *out_words;
    const ogc_u32_alias_t *in_words;

    if ((out == NULL) || (in == NULL) || (bytes == 0U) || (out == in)) {
        return;
    }

    if ((((uintptr_t)out | (uintptr_t)in) & 3U) != 0U) {
        while (bytes-- != 0U) {
            *out++ = *in++;
        }
        return;
    }

    out_words = (ogc_u32_alias_t *)out;
    in_words = (const ogc_u32_alias_t *)in;
    while (bytes >= 16U) {
        out_words[0] = in_words[0];
        out_words[1] = in_words[1];
        out_words[2] = in_words[2];
        out_words[3] = in_words[3];
        out_words += 4;
        in_words += 4;
        bytes -= 16U;
    }
    while (bytes >= 4U) {
        *out_words++ = *in_words++;
        bytes -= 4U;
    }

    out = (uint8_t *)out_words;
    in = (const uint8_t *)in_words;
    while (bytes-- != 0U) {
        *out++ = *in++;
    }
}

#endif /* OGC_FAST_MEM_H */
