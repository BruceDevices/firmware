/**
 * @brief RISC-V：原 Xtensa SIMD（diff.S / lut.S）的等价 C 实现（收紧热路径）
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <esp_attr.h>

__attribute__((optimize("O3"))) static uint32_t epd_interlace_scalar(
    const uint8_t* to, const uint8_t* from, uint8_t* interlaced, uint8_t* col_dirtyness, int fb_width) {
    uint32_t dirty = 0;
    // 两像素一字节：成对处理，少一次 x/2、x%2
    const int pairs = fb_width >> 1;
    for (int p = 0; p < pairs; p++) {
        const uint8_t tb = to[p];
        const uint8_t fb = from[p];
        const uint8_t t0 = (uint8_t)(tb & 0x0f);
        const uint8_t t1 = (uint8_t)(tb >> 4);
        const uint8_t f0 = (uint8_t)(fb & 0x0f);
        const uint8_t f1 = (uint8_t)(fb >> 4);
        const uint8_t d0 = (uint8_t)(t0 ^ f0);
        const uint8_t d1 = (uint8_t)(t1 ^ f1);
        col_dirtyness[p] |= (uint8_t)(d0 | (d1 << 4));
        dirty |= (uint32_t)(d0 | d1);
        interlaced[p * 2] = (uint8_t)((t0 << 4) | f0);
        interlaced[p * 2 + 1] = (uint8_t)((t1 << 4) | f1);
    }
    if (fb_width & 1) {
        const int x = fb_width - 1;
        uint8_t t = to[x / 2];
        uint8_t f = from[x / 2];
        t = (uint8_t)((x % 2) ? (t >> 4) : (t & 0x0f));
        f = (uint8_t)((x % 2) ? (f >> 4) : (f & 0x0f));
        col_dirtyness[x / 2] |= (uint8_t)((t ^ f) << (4 * (x % 2)));
        dirty |= (uint32_t)(t ^ f);
        interlaced[x] = (uint8_t)((t << 4) | f);
    }
    return dirty;
}

static inline uint32_t epd_expand_nibbles(uint32_t value) {
    value = (value | (value << 8)) & 0x00ff00ffu;
    return (value | (value << 4)) & 0x0f0f0f0fu;
}

/**
 * @brief 将 to/from 两行 4bpp 交织为差分行，并更新列脏标记
 * @param to 目标帧一行（2 像素/字节）
 * @param from 当前帧一行（2 像素/字节）
 * @param interlaced 输出差分（1 像素/字节）
 * @param col_dirtyness 列脏字节（与 to 同行宽）
 * @param fb_width 像素宽度
 * @return 非 0 表示本行有差异
 */
__attribute__((optimize("O3"))) uint32_t epd_interlace_4bpp_line_VE(
    const uint8_t* to, const uint8_t* from, uint8_t* interlaced, uint8_t* col_dirtyness, int fb_width) {
    if (!to || !from || !interlaced || !col_dirtyness || fb_width <= 0) {
        return 0;
    }
    if (((uintptr_t)to | (uintptr_t)from | (uintptr_t)interlaced | (uintptr_t)col_dirtyness) & 3) {
        return epd_interlace_scalar(to, from, interlaced, col_dirtyness, fb_width);
    }
    typedef uint32_t EpdAliasWord __attribute__((may_alias));
    const EpdAliasWord* target = (const EpdAliasWord*)to;
    const EpdAliasWord* previous = (const EpdAliasWord*)from;
    EpdAliasWord* output = (EpdAliasWord*)interlaced;
    EpdAliasWord* columns = (EpdAliasWord*)col_dirtyness;
    uint32_t dirty = 0;
    // 对齐行每次处理八个像素，减少 PSRAM 字节读写；尾部复用标量路径。
    const int words = fb_width / 8;
    for (int word = 0; word < words; ++word) {
        const uint32_t t = target[word];
        const uint32_t f = previous[word];
        const uint32_t delta = t ^ f;
        columns[word] |= delta;
        dirty |= delta;
        output[word * 2] = (epd_expand_nibbles(t & 0xffffu) << 4) | epd_expand_nibbles(f & 0xffffu);
        output[word * 2 + 1] = (epd_expand_nibbles(t >> 16) << 4) | epd_expand_nibbles(f >> 16);
    }
    dirty |= dirty >> 16;
    dirty |= dirty >> 8;
    dirty |= dirty >> 4;
    const uint32_t tail_dirty = epd_interlace_scalar(
        to + words * 4, from + words * 4, interlaced + words * 8, col_dirtyness + words * 4, fb_width - words * 8);
    return (dirty & 15u) | tail_dirty;
}

__attribute__((optimize("O3"))) void IRAM_ATTR epd_apply_line_mask_VE(uint8_t* line, const uint8_t* mask,
                                                                      int mask_len) {
    if (line == NULL || mask == NULL || mask_len <= 0) {
        return;
    }
    // 与 epd_apply_line_mask 同：按字与；队列/mask 均 16B 对齐
    uint32_t* l32 = (uint32_t*)line;
    const uint32_t* m32 = (const uint32_t*)mask;
    const int words = mask_len >> 2;
    int i = 0;
    for (; i + 4 <= words; i += 4) {
        l32[i] &= m32[i];
        l32[i + 1] &= m32[i + 1];
        l32[i + 2] &= m32[i + 2];
        l32[i + 3] &= m32[i + 3];
    }
    for (; i < words; i++) {
        l32[i] &= m32[i];
    }
    for (i = words << 2; i < mask_len; i++) {
        line[i] &= mask[i];
    }
}

/**
 * @brief 通过 1 KB 查找表转换对齐的差分行
 * @note S31 与 S3 字节内 4px 高低位对调：板级/LCD 沿 X 先吃高位 2bit，非 CPU 端序差异。
 *       S31 使用四段预移位查找表；其他目标保留每项四字节的 VE 格式。
 */
__attribute__((optimize("O3"))) void IRAM_ATTR calc_epd_input_1ppB_1k_S3_VE_aligned(const uint32_t* ld,
                                                                                    uint8_t* epd_input,
                                                                                    const uint8_t* conversion_lut,
                                                                                    uint32_t epd_width) {
    if (ld == NULL || epd_input == NULL || conversion_lut == NULL || epd_width < 4) {
        return;
    }

    const uint8_t* lut = conversion_lut;
    const uint32_t n = epd_width >> 2;  // 输出字节数 = 像素/4
    uint32_t j = 0;

    #if defined(CONFIG_IDF_TARGET_ESP32S31)
    #define LUT4(in)                                                              \
    ((uint8_t)(lut[0x300 + ((in) & 0xFFu)] | lut[0x200 + (((in) >> 8) & 0xFFu)] | \
               lut[0x100 + (((in) >> 16) & 0xFFu)] | lut[(in) >> 24]))
    #define LUT4_FAST(in)                                                         \
    ((((in) ^ ((in) >> 8)) & 0x00FF00FFu) == 0                                    \
         ? (uint8_t)((lut[(in) & 0xFFu] * 0x50u) | (lut[((in) >> 16) & 0xFFu] * 0x05u)) \
         : LUT4(in))

    typedef uint32_t EpdOutWord __attribute__((may_alias));
    const bool aligned_out = (((uintptr_t)epd_input) & 3u) == 0;
    uint32_t prev_in = ~ld[0];
    uint8_t prev_out = 0;

    for (; j + 4 <= n; j += 4) {
        const uint32_t in0 = ld[j];
        const uint32_t in1 = ld[j + 1];
        const uint32_t in2 = ld[j + 2];
        const uint32_t in3 = ld[j + 3];
        if (in0 == in1 && in1 == in2 && in2 == in3) {
            uint8_t b;
            if (in0 == prev_in) {
                b = prev_out;
            } else {
                b = LUT4_FAST(in0);
                prev_in = in0;
                prev_out = b;
            }
            const uint32_t packed = (uint32_t)b * 0x01010101u;
            if (aligned_out) {
                *(EpdOutWord*)(epd_input + j) = packed;
            } else {
                epd_input[j] = b;
                epd_input[j + 1] = b;
                epd_input[j + 2] = b;
                epd_input[j + 3] = b;
            }
        } else {
            const uint8_t o0 = (in0 == prev_in) ? prev_out : LUT4_FAST(in0);
            const uint8_t o1 = (in1 == in0) ? o0 : LUT4_FAST(in1);
            const uint8_t o2 = (in2 == in1) ? o1 : LUT4_FAST(in2);
            const uint8_t o3 = (in3 == in2) ? o2 : LUT4_FAST(in3);
            prev_in = in3;
            prev_out = o3;
            if (aligned_out) {
                *(EpdOutWord*)(epd_input + j) = (uint32_t)o0 | ((uint32_t)o1 << 8)
                                                | ((uint32_t)o2 << 16) | ((uint32_t)o3 << 24);
            } else {
                epd_input[j] = o0;
                epd_input[j + 1] = o1;
                epd_input[j + 2] = o2;
                epd_input[j + 3] = o3;
            }
        }
    }
    for (; j < n; j++) {
        epd_input[j] = LUT4_FAST(ld[j]);
    }
    #undef LUT4_FAST
    #undef LUT4
    #else
    #define LUT4(in)                                                                 \
    ((uint8_t)(lut[((in) >> 24) << 2] << 6 | lut[(((in) >> 16) & 0xFFu) << 2] << 4 | \
               lut[(((in) >> 8) & 0xFFu) << 2] << 2 | lut[((in) & 0xFFu) << 2]))

    for (; j + 4 <= n; j += 4) {
        const uint32_t in0 = ld[j];
        const uint32_t in1 = ld[j + 1];
        const uint32_t in2 = ld[j + 2];
        const uint32_t in3 = ld[j + 3];
        epd_input[j] = LUT4(in0);
        epd_input[j + 1] = LUT4(in1);
        epd_input[j + 2] = LUT4(in2);
        epd_input[j + 3] = LUT4(in3);
    }
    for (; j < n; j++) {
        epd_input[j] = LUT4(ld[j]);
    }
    #undef LUT4
    #endif
}

#if defined(CONFIG_IDF_TARGET_ESP32S31)
#include "output_common/lut.h"
#include "output_common/white_border.h"
#include "waveforms/my_waveform.h"
void epd_populate_line_mask(uint8_t*, const uint8_t*, int);

// Exercise the actual difference, LUT, mask and mask-application routines.
// All 16 four-pixel subsets, in both black/white directions, must preserve
// exactly the selected output pixels. This catches a LUT/mask order mismatch.
bool epd_pixel_order_selftest(void) {
    uint8_t border_line[8];
    for (int whitening = 0; whitening < 2; ++whitening) {
        for (int action = 0; action < 4; ++action) {
            for (int y = 0; y < 32; ++y) {
                memset(border_line, action * 0x55, sizeof(border_line));
                epd_filter_white_border(border_line, y, 8, 32, 8, whitening);
                for (int x = 0; x < 32; ++x) {
                    const bool edge = x < 8 || x >= 24 || y < 8 || y >= 24;
                    const int expected = edge ? (whitening ? action & 2 : 0) : action;
                    if (((border_line[x / 4] >> (6 - 2 * (x & 3))) & 3) != expected) {
                        return false;
                    }
                }
            }
        }
    }
    uint8_t lut[1024] __attribute__((aligned(16))) = {0};
    uint8_t to[8] __attribute__((aligned(16)));
    uint8_t from[8] __attribute__((aligned(16)));
    uint8_t difference[16] __attribute__((aligned(16)));
    uint8_t dirty[8] __attribute__((aligned(16)));
    uint8_t output[4] __attribute__((aligned(16)));
    uint8_t mask[4] __attribute__((aligned(16)));
    for (int bank = 0; bank < 4; ++bank) {
        lut[bank * 256 + 0x0f] = 1 << (2 * bank);
        lut[bank * 256 + 0xf0] = 2 << (2 * bank);
    }
    for (int direction = 0; direction < 2; ++direction) {
        for (int subset = 0; subset < 16; ++subset) {
            memset(from, direction ? 0 : 255, sizeof(from));
            memcpy(to, from, sizeof(to));
            memset(dirty, 0, sizeof(dirty));
            for (int p = 0; p < 16; ++p) {
                if (!(subset & (1 << (p & 3)))) {
                    continue;
                }
                const int color = direction ? 15 : 0;
                to[p / 2] = (p & 1) ? (to[p / 2] & 15) | (color << 4) : (to[p / 2] & 240) | color;
            }
            epd_interlace_4bpp_line_VE(to, from, difference, dirty, 16);
            calc_epd_input_1ppB_1k_S3_VE_aligned((uint32_t*)difference, output, lut, 16);
            epd_populate_line_mask(mask, dirty, 4);
            epd_apply_line_mask_VE(output, mask, 4);
            for (int p = 0; p < 16; ++p) {
                const int expected = (subset & (1 << (p & 3))) ? direction + 1 : 0;
                if (((output[p / 4] >> (6 - 2 * (p & 3))) & 3) != expected) {
                    return false;
                }
                const int expected_mask = (subset & (1 << (p & 3))) ? 3 : 0;
                if (((mask[p / 4] >> (6 - 2 * (p & 3))) & 3) != expected_mask) {
                    return false;
                }
            }
        }
    }
    // Check the real assembled GC16/GL16 tables through the same difference
    // and LUT path used for display. Every old/target gray pair in all phases
    // must emit the exact two-bit waveform action, independently of optics.
    const LutFunctionPair pair = find_lut_functions(MODE_PACKING_1PPB_DIFFERENCE, 1024);
    if (!pair.build_func || !pair.lookup_func) {
        return false;
    }
    for (int m = 0; m < MY_WAVEFORM.num_modes; ++m) {
        const EpdWaveformMode* mode = MY_WAVEFORM.mode_data[m];
        if (mode->type != MODE_GC16 && mode->type != MODE_GL16) {
            continue;
        }
        const EpdWaveformPhases* phases = mode->range_data[0];
        for (int f = 0; f < phases->phases; ++f) {
            pair.build_func(lut, phases, f);
            for (int old = 0; old < 16; ++old) {
                memset(from, old | (old << 4), sizeof(from));
                memset(dirty, 0, sizeof(dirty));
                for (int p = 0; p < 8; ++p) {
                    to[p] = (2 * p) | ((2 * p + 1) << 4);
                }
                epd_interlace_4bpp_line_VE(to, from, difference, dirty, 16);
                pair.lookup_func((uint32_t*)difference, output, lut, 16);
                for (int target = 0; target < 16; ++target) {
                    const uint8_t cell = phases->luts[(f * 16 + target) * 4 + old / 4];
                    const int expected = (cell >> (6 - 2 * (old & 3))) & 3;
                    if (((output[target / 4] >> (6 - 2 * (target & 3))) & 3) != expected) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}
#endif
