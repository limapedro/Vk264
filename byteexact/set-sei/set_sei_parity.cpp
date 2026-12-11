// Byte-exact parity driver for byteexact/set-sei (unit U12).
//
// C references below are COPIED from x264-vulkan/encoder/set.c,
// x264-vulkan/common/set.c and x264-vulkan/common/bitstream.h
// (WORD_SIZE==8 path), with minimal type stubs so the copied bodies
// compile stand-alone. Adaptations (documented in README.md):
//   - CHROMA444 compile-time macro in x264_cqm_parse_file -> runtime flag
//   - x264_sei_version_write: x264_param2string() output and the
//     sprintf prefix are fixture inputs; the payload construction
//     (uuid + prefix + opts + NUL, strlen+1) is copied verbatim.
//   - x264_validate_levels / x264_sps_init scalar derivations /
//     x264_cqm_init MF loops: copied statements over flat locals/arrays.
//   - nr_offset_emergency (double pow()) and the QP-range adjustment
//     tail of x264_cqm_init are excluded (see README gaps).
#include "../harness/parity_harness.hpp"

#include <cmath>
#include <malloc.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

typedef unsigned int uint32_t_u; // not used; keep includes clean
using std::int64_t;
using std::uint8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;

#define X264_LOG_ERROR 0
#define X264_LOG_WARNING 1
#define PROFILE_BASELINE 66
#define PROFILE_MAIN 77
#define PROFILE_HIGH 100
#define PROFILE_HIGH10 110
#define PROFILE_HIGH422 122
#define X264_CQM_FLAT 0
#define X264_CQM_JVT 1
#define X264_CQM_CUSTOM 2
#define CQM_4IY 0
#define CQM_4PY 1
#define CQM_4IC 2
#define CQM_4PC 3
#define CQM_8IY 0
#define CQM_8PY 1
#define CQM_8IC 2
#define CQM_8PC 3
#define SEI_BUFFERING_PERIOD 0
#define SEI_PIC_TIMING 1
#define SEI_USER_DATA_UNREGISTERED 5
#define SEI_RECOVERY_POINT 6
#define SEI_DEC_REF_PIC_MARKING 7
#define SEI_FRAME_PACKING 45
#define SEI_MASTERING_DISPLAY 137
#define SEI_CONTENT_LIGHT_LEVEL 144
#define SEI_ALTERNATIVE_TRANSFER 147
#define X264_B_PYRAMID_STRICT 1
#define X264_REF_MAX 16
#define QP_MAX_SPEC 51
#define QP_MAX (QP_MAX_SPEC + 18)
#define BIT_DEPTH 8
#define QP_BD_OFFSET 0
#define X264_MIN(a, b) ((a) < (b) ? (a) : (b))
#define X264_MAX(a, b) ((a) > (b) ? (a) : (b))
#define X264_MAX4(a, b, c, d) X264_MAX(X264_MAX(a, b), X264_MAX(c, d))

static uint32_t endian_fix32(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24);
}
#define WORD_SIZE 8
typedef struct bs_s {
    uint8_t *p_start;
    uint8_t *p;
    uint8_t *p_end;
    uint64_t cur_bits;
    int i_left;
    int i_bits_encoded;
} bs_t;
static void bs_init(bs_t *s, void *p_data, int i_data) {
    int offset = (int)((uintptr_t)p_data & 3);
    s->p = s->p_start = (uint8_t *)p_data - offset;
    s->p_end = (uint8_t *)p_data + i_data;
    s->i_left = (WORD_SIZE - offset) * 8;
    if (offset) {
        uint32_t v;
        memcpy(&v, s->p, 4);
        s->cur_bits = endian_fix32(v);
        s->cur_bits >>= (4 - offset) * 8;
    } else
        s->cur_bits = 0;
}
static int bs_pos(bs_t *s) {
    return (8 * (int)(s->p - s->p_start) + (WORD_SIZE * 8) - s->i_left);
}
static void bs_flush(bs_t *s) {
    uint32_t v = (uint32_t)(s->cur_bits << (s->i_left & 31));
    // endian_fix32 store, big-endian byte order:
    uint32_t e = endian_fix32(v);
    memcpy(s->p, &e, 4);
    s->p += WORD_SIZE - (s->i_left >> 3);
    s->i_left = WORD_SIZE * 8;
}
static void bs_realign(bs_t *s) {
    int offset = (int)((uintptr_t)s->p & 3);
    if (offset) {
        s->p = (uint8_t *)s->p - offset;
        s->i_left = (WORD_SIZE - offset) * 8;
        uint32_t w;
        memcpy(&w, s->p, 4);
        s->cur_bits = endian_fix32(w);
        s->cur_bits >>= (4 - offset) * 8;
    }
}
static inline void store32be(uint8_t *p, uint64_t bits) {
    uint32_t e = endian_fix32((uint32_t)bits);
    memcpy(p, &e, 4);
}
static inline void bs_write(bs_t *s, int i_count, uint32_t i_bits) {
    s->cur_bits = (s->cur_bits << i_count) | i_bits;
    s->i_left -= i_count;
    if (s->i_left <= 32) {
        // Upstream little-endian path stores endian_fix64(cur_bits<<i_left)
        // truncated to 32 bits, i.e. the big-endian word cur_bits>>(32-i_left)
        // (the WORDS_BIGENDIAN branch verbatim). store32be writes it BE.
        store32be(s->p, (uint32_t)(s->cur_bits >> (32 - s->i_left)));
        s->i_left += 32;
        s->p += 4;
    }
}
static inline void bs_write1(bs_t *s, uint32_t i_bit) {
    s->cur_bits <<= 1;
    s->cur_bits |= i_bit;
    s->i_left--;
    if (s->i_left == WORD_SIZE * 8 - 32) {
        uint32_t e = endian_fix32((uint32_t)s->cur_bits);
        memcpy(s->p, &e, 4);
        s->p += 4;
        s->i_left = WORD_SIZE * 8;
    }
}
static inline void bs_write32(bs_t *s, uint32_t i_bits) {
    bs_write(s, 16, i_bits >> 16);
    bs_write(s, 16, i_bits);
}
static inline void bs_align_10(bs_t *s) {
    if (s->i_left & 7)
        bs_write(s, s->i_left & 7, 1 << ((s->i_left & 7) - 1));
    bs_flush(s);
}
static const uint8_t x264_ue_size_tab[256] = {
#include "ue_tab.inc"
};
static inline void bs_write_ue_big(bs_t *s, unsigned int val) {
    int size = 0;
    int tmp = ++val;
    if (tmp >= 0x10000) {
        size = 32;
        tmp >>= 16;
    }
    if (tmp >= 0x100) {
        size += 16;
        tmp >>= 8;
    }
    size += x264_ue_size_tab[tmp];
    bs_write(s, size >> 1, 0);
    bs_write(s, (size >> 1) + 1, val);
}
#define bs_write_ue bs_write_ue_big
static inline void bs_write_se(bs_t *s, int val) {
    int size = 0;
    int tmp = 1 - val * 2;
    if (tmp < 0) tmp = val * 2;
    val = tmp;
    if (tmp >= 0x100) {
        size = 16;
        tmp >>= 8;
    }
    size += x264_ue_size_tab[tmp];
    bs_write(s, size, val);
}
static inline void bs_rbsp_trailing(bs_t *s) {
    bs_write1(s, 1);
    bs_write(s, s->i_left & 7, 0);
}
static inline int bs_size_se(int val) {
    int tmp = 1 - val * 2;
    if (tmp < 0) tmp = val * 2;
    if (tmp < 256)
        return x264_ue_size_tab[tmp];
    else
        return x264_ue_size_tab[tmp >> 8] + 16;
}

// ---- tables copied from common/tables.c / common/macroblock.h ----
static const uint8_t x264_cqm_jvt4i[16] = {6,13,20,28,13,20,28,32,20,28,32,37,28,32,37,42};
static const uint8_t x264_cqm_jvt4p[16] = {10,14,20,24,14,20,24,27,20,24,27,30,24,27,30,34};
static const uint8_t x264_cqm_jvt8i[64] = {
    6,10,13,16,18,23,25,27, 10,11,16,18,23,25,27,29,
    13,16,18,23,25,27,29,31, 16,18,23,25,27,29,31,33,
    18,23,25,27,29,31,33,36, 23,25,27,29,31,33,36,38,
    25,27,29,31,33,36,38,40, 27,29,31,33,36,38,40,42};
static const uint8_t x264_cqm_jvt8p[64] = {
    9,13,15,17,19,21,22,24, 13,13,17,19,21,22,24,25,
    15,17,19,21,22,24,25,27, 17,19,21,22,24,25,27,28,
    19,21,22,24,25,27,28,30, 21,22,24,25,27,28,30,32,
    22,24,25,27,28,30,32,33, 24,25,27,28,30,32,33,35};
static const uint8_t x264_cqm_flat16[64] = {
    16,16,16,16,16,16,16,16, 16,16,16,16,16,16,16,16,
    16,16,16,16,16,16,16,16, 16,16,16,16,16,16,16,16,
    16,16,16,16,16,16,16,16, 16,16,16,16,16,16,16,16,
    16,16,16,16,16,16,16,16, 16,16,16,16,16,16,16,16};
static const uint8_t *const x264_cqm_jvt[8] = {
    x264_cqm_jvt4i, x264_cqm_jvt4p, x264_cqm_jvt4i, x264_cqm_jvt4p,
    x264_cqm_jvt8i, x264_cqm_jvt8p, x264_cqm_jvt8i, x264_cqm_jvt8p};
static const uint8_t x264_zigzag_scan4[2][16] = {
    {0,4,1,2,5,8,12,9,6,3,7,10,13,14,11,15},
    {0,1,4,2,3,5,6,7,8,9,10,11,12,13,14,15}};
static const uint8_t x264_zigzag_scan8[2][64] = {
    {0,8,1,2,9,16,24,17,10,3,4,11,18,25,32,40,
     33,26,19,12,5,6,13,20,27,34,41,48,56,49,42,35,
     28,21,14,7,15,22,29,36,43,50,57,58,51,44,37,30,
     23,31,38,45,52,59,60,53,46,39,47,54,61,62,55,63},
    {0,1,2,8,9,3,4,10,16,11,5,6,7,12,17,24,
     18,13,14,15,19,25,32,26,20,21,22,23,27,33,40,34,
     28,29,30,31,35,41,48,42,36,37,38,39,43,49,50,44,
     45,46,47,51,56,57,52,53,54,55,58,59,60,61,62,63}};
static const uint8_t num_clock_ts_ref[10] = {0,1,1,1,2,2,3,3,2,3};
static const uint8_t avcintra_uuid_ref[16] = {0xF7,0x49,0x3E,0xB3,0xD4,0x00,0x47,0x96,0x86,0x86,0xC9,0x70,0x7B,0x64,0x37,0x2A};

// ---- minimal stubs (field names match upstream so bodies stay verbatim)
typedef struct {
    int i_cpb_cnt, i_bit_rate_scale, i_cpb_size_scale, i_bit_rate_value, i_cpb_size_value;
    int i_initial_cpb_removal_delay_length, i_cpb_removal_delay_length;
    int i_dpb_output_delay_length, i_time_offset_length;
} Hrd;
typedef struct {
    int b_aspect_ratio_info_present, i_sar_width, i_sar_height;
    int b_nal_hrd_parameters_present, b_vcl_hrd_parameters_present, b_pic_struct_present;
    Hrd hrd;
} Vui;
typedef struct {
    int i_id, b_frame_mbs_only;
    int i_mb_width, i_mb_height;
    int b_crop;
    struct { int i_left, i_right, i_top, i_bottom; } crop;
    Vui vui;
    int i_chroma_format_idc, b_avcintra_hd, b_avcintra_4k, i_cqm_preset;
    const uint8_t *scaling_list[8];
} Sps;
typedef struct {
    uint16_t i_green_x, i_green_y, i_blue_x, i_blue_y;
    uint16_t i_red_x, i_red_y, i_white_x, i_white_y;
    uint32_t i_display_max, i_display_min;
} Mastering;
typedef struct {
    int i_frame_packing, i_alternative_transfer;
    int i_width, i_height, i_cqm_preset;
    Mastering mastering_display;
    struct { uint16_t i_max_cll, i_max_fall; } content_light_level;
    uint8_t cqm_4iy[16], cqm_4py[16], cqm_4ic[16], cqm_4pc[16];
    uint8_t cqm_8iy[64], cqm_8py[64], cqm_8ic[64], cqm_8pc[64];
    struct { int i_left, i_top, i_right, i_bottom; } crop_rect;
    struct { int i_sar_width, i_sar_height; } vui;
} Param;
typedef struct {
    int i_cpb_delay, i_dpb_output_delay, i_pic_struct, i_frame;
} Fenc;
typedef struct {
    int i_frame_num, i_mmco_command_count;
    struct { int i_difference_of_pic_nums; } mmco[16];
} SliceHdr;
typedef struct x264_s x264_t;
struct x264_s {
    Sps *sps;
    Param param;
    Fenc *fenc;
    int initial_cpb_removal_delay, initial_cpb_removal_delay_offset;
    int i_cpb_delay_pir_offset;
    SliceHdr sh_backup;
    struct { bs_t bs; } out;
};
static void x264_log(x264_t *h, int lvl, const char *fmt, ...) {
    (void)h; (void)lvl; (void)fmt;
}

// ================= COPIED VERBATIM from encoder/set.c =================
static void transpose(uint8_t *buf, int w) {
    for (int i = 0; i < w; i++)
        for (int j = 0; j < i; j++) {
            uint8_t t = buf[w * i + j];
            buf[w * i + j] = buf[w * j + i];
            buf[w * j + i] = t;
        }
}
static void scaling_list_write(bs_t *s, Sps *sps, int idx) {
    const int len = idx < 4 ? 16 : 64;
    const uint8_t *zigzag = idx < 4 ? x264_zigzag_scan4[0] : x264_zigzag_scan8[0];
    const uint8_t *list = sps->scaling_list[idx];
    const uint8_t *def_list = (idx == CQM_4IC) ? sps->scaling_list[CQM_4IY]
                            : (idx == CQM_4PC) ? sps->scaling_list[CQM_4PY]
                            : (idx == CQM_8IC + 4) ? sps->scaling_list[CQM_8IY + 4]
                            : (idx == CQM_8PC + 4) ? sps->scaling_list[CQM_8PY + 4]
                            : x264_cqm_jvt[idx];
    if (!memcmp(list, def_list, len))
        bs_write1(s, 0);
    else if (!memcmp(list, x264_cqm_jvt[idx], len)) {
        bs_write1(s, 1);
        bs_write_se(s, -8);
    } else {
        int run;
        bs_write1(s, 1);
        for (run = len; run > 1; run--)
            if (list[zigzag[run - 1]] != list[zigzag[run - 2]])
                break;
        if (run < len && len - run < bs_size_se((int8_t)-list[zigzag[run]]))
            run = len;
        for (int j = 0; j < run; j++)
            bs_write_se(s, (int8_t)(list[zigzag[j]] - (j > 0 ? list[zigzag[j - 1]] : 8)));
        if (run < len)
            bs_write_se(s, (int8_t)-list[zigzag[run]]);
    }
}
void x264_sei_write(bs_t *s, uint8_t *payload, int payload_size, int payload_type) {
    int i;
    bs_realign(s);
    for (i = 0; i <= payload_type - 255; i += 255)
        bs_write(s, 8, 255);
    bs_write(s, 8, payload_type - i);
    for (i = 0; i <= payload_size - 255; i += 255)
        bs_write(s, 8, 255);
    bs_write(s, 8, payload_size - i);
    for (i = 0; i < payload_size; i++)
        bs_write(s, 8, payload[i]);
    bs_rbsp_trailing(s);
    bs_flush(s);
}
void x264_sps_init_reconfigurable(Sps *sps, Param *param) {
    sps->crop.i_left = param->crop_rect.i_left;
    sps->crop.i_top = param->crop_rect.i_top;
    sps->crop.i_right = param->crop_rect.i_right + sps->i_mb_width * 16 - param->i_width;
    sps->crop.i_bottom = param->crop_rect.i_bottom + sps->i_mb_height * 16 - param->i_height;
    sps->b_crop = sps->crop.i_left || sps->crop.i_top ||
                  sps->crop.i_right || sps->crop.i_bottom;
    sps->vui.b_aspect_ratio_info_present = 0;
    if (param->vui.i_sar_width > 0 && param->vui.i_sar_height > 0) {
        sps->vui.b_aspect_ratio_info_present = 1;
        sps->vui.i_sar_width = param->vui.i_sar_width;
        sps->vui.i_sar_height = param->vui.i_sar_height;
    }
}
void x264_sps_init_scaling_list(Sps *sps, Param *param) {
    switch (sps->i_cqm_preset) {
    case X264_CQM_FLAT:
        for (int i = 0; i < 8; i++)
            sps->scaling_list[i] = x264_cqm_flat16;
        break;
    case X264_CQM_JVT:
        for (int i = 0; i < 8; i++)
            sps->scaling_list[i] = x264_cqm_jvt[i];
        break;
    case X264_CQM_CUSTOM:
        transpose(param->cqm_4iy, 4);
        transpose(param->cqm_4py, 4);
        transpose(param->cqm_4ic, 4);
        transpose(param->cqm_4pc, 4);
        transpose(param->cqm_8iy, 8);
        transpose(param->cqm_8py, 8);
        transpose(param->cqm_8ic, 8);
        transpose(param->cqm_8pc, 8);
        sps->scaling_list[CQM_4IY] = param->cqm_4iy;
        sps->scaling_list[CQM_4PY] = param->cqm_4py;
        sps->scaling_list[CQM_4IC] = param->cqm_4ic;
        sps->scaling_list[CQM_4PC] = param->cqm_4pc;
        sps->scaling_list[CQM_8IY + 4] = param->cqm_8iy;
        sps->scaling_list[CQM_8PY + 4] = param->cqm_8py;
        sps->scaling_list[CQM_8IC + 4] = param->cqm_8ic;
        sps->scaling_list[CQM_8PC + 4] = param->cqm_8pc;
        for (int i = 0; i < 8; i++)
            for (int j = 0; j < (i < 4 ? 16 : 64); j++)
                if (sps->scaling_list[i][j] == 0)
                    sps->scaling_list[i] = x264_cqm_jvt[i];
        break;
    }
}
void x264_sei_recovery_point_write(x264_t *h, bs_t *s, int recovery_frame_cnt) {
    (void)h;
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write_ue(&q, recovery_frame_cnt);
    bs_write1(&q, 1);
    bs_write1(&q, 0);
    bs_write(&q, 2, 0);
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_RECOVERY_POINT);
}
// x264_sei_version_write with param2string()+sprintf prefix as fixtures.
int ref_sei_version_write(x264_t *h, bs_t *s, const char *opts, const char *prefix) {
    static const uint8_t uuid[16] = {0xdc,0x45,0xe9,0xbd,0xe6,0xd9,0x48,0xb7,
                                     0x96,0x2c,0xd8,0x20,0xd9,0x23,0xee,0xef};
    (void)h;
    if (!opts)
        return -1;
    std::string payload_str;
    payload_str.append((const char *)uuid, 16);
    payload_str += prefix;
    payload_str += opts;
    x264_sei_write(s, (uint8_t *)payload_str.data(),
                   (int)payload_str.size() + 1, SEI_USER_DATA_UNREGISTERED);
    return 0;
}
void x264_sei_buffering_period_write(x264_t *h, bs_t *s) {
    Sps *sps = h->sps;
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write_ue(&q, sps->i_id);
    if (sps->vui.b_nal_hrd_parameters_present) {
        bs_write(&q, sps->vui.hrd.i_initial_cpb_removal_delay_length, h->initial_cpb_removal_delay);
        bs_write(&q, sps->vui.hrd.i_initial_cpb_removal_delay_length, h->initial_cpb_removal_delay_offset);
    }
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_BUFFERING_PERIOD);
}
void x264_sei_pic_timing_write(x264_t *h, bs_t *s) {
    Sps *sps = h->sps;
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    if (sps->vui.b_nal_hrd_parameters_present || sps->vui.b_vcl_hrd_parameters_present) {
        bs_write(&q, sps->vui.hrd.i_cpb_removal_delay_length, h->fenc->i_cpb_delay - h->i_cpb_delay_pir_offset);
        bs_write(&q, sps->vui.hrd.i_dpb_output_delay_length, h->fenc->i_dpb_output_delay);
    }
    if (sps->vui.b_pic_struct_present) {
        bs_write(&q, 4, h->fenc->i_pic_struct - 1);
        for (int i = 0; i < num_clock_ts_ref[h->fenc->i_pic_struct]; i++)
            bs_write1(&q, 0);
    }
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_PIC_TIMING);
}
void x264_sei_frame_packing_write(x264_t *h, bs_t *s) {
    int quincunx_sampling_flag = h->param.i_frame_packing == 0;
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write_ue(&q, 0);
    bs_write1(&q, 0);
    bs_write(&q, 7, h->param.i_frame_packing);
    bs_write1(&q, quincunx_sampling_flag);
    bs_write(&q, 6, h->param.i_frame_packing != 6);
    bs_write1(&q, 0);
    bs_write1(&q, 0);
    bs_write1(&q, 0);
    bs_write1(&q, h->param.i_frame_packing == 5 && !(h->fenc->i_frame & 1));
    bs_write1(&q, 0);
    bs_write1(&q, 0);
    if (quincunx_sampling_flag == 0 && h->param.i_frame_packing != 5) {
        bs_write(&q, 4, 0);
        bs_write(&q, 4, 0);
        bs_write(&q, 4, 0);
        bs_write(&q, 4, 0);
    }
    bs_write(&q, 8, 0);
    bs_write_ue(&q, h->param.i_frame_packing != 5);
    bs_write1(&q, 0);
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_FRAME_PACKING);
}
void x264_sei_mastering_display_write(x264_t *h, bs_t *s) {
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write(&q, 16, h->param.mastering_display.i_green_x);
    bs_write(&q, 16, h->param.mastering_display.i_green_y);
    bs_write(&q, 16, h->param.mastering_display.i_blue_x);
    bs_write(&q, 16, h->param.mastering_display.i_blue_y);
    bs_write(&q, 16, h->param.mastering_display.i_red_x);
    bs_write(&q, 16, h->param.mastering_display.i_red_y);
    bs_write(&q, 16, h->param.mastering_display.i_white_x);
    bs_write(&q, 16, h->param.mastering_display.i_white_y);
    bs_write32(&q, h->param.mastering_display.i_display_max);
    bs_write32(&q, h->param.mastering_display.i_display_min);
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_MASTERING_DISPLAY);
}
void x264_sei_content_light_level_write(x264_t *h, bs_t *s) {
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write(&q, 16, h->param.content_light_level.i_max_cll);
    bs_write(&q, 16, h->param.content_light_level.i_max_fall);
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_CONTENT_LIGHT_LEVEL);
}
void x264_sei_alternative_transfer_write(x264_t *h, bs_t *s) {
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write(&q, 8, h->param.i_alternative_transfer);
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_ALTERNATIVE_TRANSFER);
}
void x264_filler_write(x264_t *h, bs_t *s, int filler) {
    (void)h;
    bs_realign(s);
    for (int i = 0; i < filler; i++)
        bs_write(s, 8, 0xff);
    bs_rbsp_trailing(s);
    bs_flush(s);
}
void x264_sei_dec_ref_pic_marking_write(x264_t *h, bs_t *s) {
    SliceHdr *sh = &h->sh_backup;
    bs_t q;
    alignas(4) uint8_t tmp_buf[100];
    memset(tmp_buf, 0, sizeof(tmp_buf));
    bs_init(&q, tmp_buf, 100);
    bs_realign(&q);
    bs_write1(&q, 0);
    bs_write_ue(&q, sh->i_frame_num);
    if (!h->sps->b_frame_mbs_only)
        bs_write1(&q, 0);
    bs_write1(&q, sh->i_mmco_command_count > 0);
    if (sh->i_mmco_command_count > 0) {
        for (int i = 0; i < sh->i_mmco_command_count; i++) {
            bs_write_ue(&q, 1);
            bs_write_ue(&q, sh->mmco[i].i_difference_of_pic_nums - 1);
        }
        bs_write_ue(&q, 0);
    }
    bs_align_10(&q);
    x264_sei_write(s, tmp_buf, bs_pos(&q) / 8, SEI_DEC_REF_PIC_MARKING);
}
int x264_sei_avcintra_umid_write(x264_t *h, bs_t *s) {
    (void)s;
    uint8_t data[512];
    const char *msg = "UMID";
    const int len = 497;
    memset(data, 0xff, len);
    memcpy(data, avcintra_uuid_ref, sizeof(avcintra_uuid_ref));
    memcpy(data + 16, msg, strlen(msg));
    data[20] = 0x13;
    data[22] = data[23] = data[25] = data[26] = 0;
    data[28] = 0x14;
    data[30] = data[31] = data[33] = data[34] = 0;
    data[36] = 0x60;
    data[41] = 0x22;
    data[60] = 0x62;
    data[62] = data[63] = data[65] = data[66] = 0;
    data[68] = 0x63;
    data[70] = data[71] = data[73] = data[74] = 0;
    x264_sei_write(&h->out.bs, data, len, SEI_USER_DATA_UNREGISTERED);
    return 0;
}
int x264_sei_avcintra_vanc_write(x264_t *h, bs_t *s, int len) {
    (void)s;
    uint8_t data[6000];
    const char *msg = "VANC";
    if (len < 0 || (unsigned)len > sizeof(data)) {
        x264_log(h, X264_LOG_ERROR, "AVC-Intra SEI is too large (%d)\n", len);
        return -1;
    }
    memset(data, 0xff, len);
    memcpy(data, avcintra_uuid_ref, sizeof(avcintra_uuid_ref));
    memcpy(data + 16, msg, strlen(msg));
    x264_sei_write(&h->out.bs, data, len, SEI_USER_DATA_UNREGISTERED);
    return 0;
}
// ================= COPIED from common/set.c =================
static int cqm_parse_jmlist(x264_t *h, char *buf, const char *name,
                            uint8_t *cqm, const uint8_t *jvt, int length) {
    int i;
    char *p = strstr(buf, name);
    if (!p) {
        memset(cqm, 16, length);
        return 0;
    }
    p += strlen(name);
    if (*p == 'U' || *p == 'V')
        p++;
    char *nextvar = strstr(p, "INT");
    for (i = 0; i < length && (p = strpbrk(p, " \t\n,")) && (p = strpbrk(p, "0123456789")); i++) {
        int coef = -1;
        sscanf(p, "%d", &coef);
        if (i == 0 && coef == 0) {
            memcpy(cqm, jvt, length);
            return 0;
        }
        if (coef < 1 || coef > 255) {
            x264_log(h, X264_LOG_ERROR, "bad coefficient in list '%s'\n", name);
            return -1;
        }
        cqm[i] = coef;
    }
    if ((nextvar && p > nextvar) || i != length) {
        x264_log(h, X264_LOG_ERROR, "not enough coefficients in list '%s'\n", name);
        return -1;
    }
    return 0;
}
// x264_cqm_parse_file body over an in-memory buffer (file slurp and the
// CHROMA444 macro replaced by parameters; see README).
static int ref_cqm_parse_buffer(x264_t *h, char *buf, int chroma444) {
    char *p;
    int b_error = 0;
    while ((p = strchr(buf, '#')) != NULL)
        memset(p, ' ', strcspn(p, "\n"));
    b_error |= cqm_parse_jmlist(h, buf, "INTRA4X4_LUMA", h->param.cqm_4iy, x264_cqm_jvt4i, 16);
    b_error |= cqm_parse_jmlist(h, buf, "INTER4X4_LUMA", h->param.cqm_4py, x264_cqm_jvt4p, 16);
    b_error |= cqm_parse_jmlist(h, buf, "INTRA4X4_CHROMA", h->param.cqm_4ic, x264_cqm_jvt4i, 16);
    b_error |= cqm_parse_jmlist(h, buf, "INTER4X4_CHROMA", h->param.cqm_4pc, x264_cqm_jvt4p, 16);
    b_error |= cqm_parse_jmlist(h, buf, "INTRA8X8_LUMA", h->param.cqm_8iy, x264_cqm_jvt8i, 64);
    b_error |= cqm_parse_jmlist(h, buf, "INTER8X8_LUMA", h->param.cqm_8py, x264_cqm_jvt8p, 64);
    if (chroma444) {
        b_error |= cqm_parse_jmlist(h, buf, "INTRA8X8_CHROMA", h->param.cqm_8ic, x264_cqm_jvt8i, 64);
        b_error |= cqm_parse_jmlist(h, buf, "INTER8X8_CHROMA", h->param.cqm_8pc, x264_cqm_jvt8p, 64);
    }
    return b_error;
}

// ---- x264_validate_levels: copied statements over flat locals ----
typedef struct {
    uint8_t level_idc; int32_t mbps, frame_size, dpb, bitrate, cpb;
    uint16_t mv_range; uint8_t frame_only;
} LevelRow;
static const LevelRow x264_levels_ref[] = {
    {10,1485,1485,396,64,175,64,1},{9,1485,1485,396,128,350,64,1},
    {11,3000,3000,900,192,500,128,1},{12,6000,6000,2376,384,1000,128,1},
    {13,11880,11880,2376,768,2000,128,1},{20,11880,11880,2376,2000,2000,128,1},
    {21,19800,19800,4752,4000,4000,256,0},{22,20250,1620,8100,4000,4000,256,0},
    {30,40500,40500,8100,10000,10000,256,0},{31,108000,108000,18000,14000,14000,512,0},
    {32,216000,216000,20480,20000,20000,512,0},{40,245760,245760,32768,20000,25000,512,0},
    {41,245760,245760,32768,25000,62500,512,0},{42,522240,522240,34816,50000,62500,512,1},
    {50,589824,589824,110400,135000,135000,512,1},{51,983040,983040,184320,240000,240000,512,1},
    {52,2073600,2073600,184320,240000,240000,512,1},{60,4177920,139264,696320,240000,240000,8192,1},
    {61,8355840,139264,696320,480000,480000,8192,1},{62,16711680,139264,696320,800000,800000,8192,1},
    {0,0,0,0,0,0,0,0}};
static int ref_validate_levels(int profile_idc, int mb_w, int mb_h, int max_dec,
                               int level_idc, int vbv_max, int vbv_buf, int mv_range,
                               int interlaced, int fake_interlaced, int fps_num, int fps_den) {
    int ret = 0;
    int mbs = mb_w * mb_h;
    int dpb = mbs * max_dec;
    int cbp_factor = profile_idc >= PROFILE_HIGH422 ? 16 :
                     profile_idc == PROFILE_HIGH10 ? 12 :
                     profile_idc == PROFILE_HIGH ? 5 : 4;
    const LevelRow *l = x264_levels_ref;
    while (l->level_idc != 0 && l->level_idc != level_idc)
        l++;
    if (l->frame_size < mbs
        || l->frame_size * 8 < mb_w * mb_w
        || l->frame_size * 8 < mb_h * mb_h)
        ret = 1;
    if (dpb > l->dpb)
        ret = 1;
    if (vbv_max > (l->bitrate * cbp_factor) / 4) ret = 1;
    if (vbv_buf > (l->cpb * cbp_factor) / 4) ret = 1;
    if (mv_range > l->mv_range) ret = 1;
    if (!l->frame_only && interlaced) ret = 1;
    if (!l->frame_only && fake_interlaced) ret = 1;
    if (fps_den > 0)
        if ((int64_t)mbs * fps_num / fps_den > l->mbps) ret = 1;
    return ret;
}

// ---- x264_sps_init scalar derivations (lines 147-242), flat version ----
static void ref_sps_init_scalar(const int in[], uint32_t out[]) {
    int mb_width = in[6];
    int num_reorder = in[1] ? 2 : in[2] ? 1 : 0;
    int max_dec = X264_MIN(X264_REF_MAX, X264_MAX4(in[0], 1 + num_reorder,
                              in[1] ? 4 : 1, in[3]));
    int num_ref = max_dec;
    num_ref -= in[1] == X264_B_PYRAMID_STRICT;
    if (in[4] == 1) { num_ref = 0; max_dec = 0; }
    int max_frame_num = max_dec * (!!in[1] + 1) + 1;
    if (in[5]) {
        int time_to_recovery = X264_MIN(mb_width - 1, in[4]) + in[2] - 1;
        max_frame_num = X264_MAX(max_frame_num, time_to_recovery + 1);
    }
    int log2fn = 4;
    while ((1 << log2fn) <= max_frame_num) log2fn++;
    int poc_type = in[2] || in[7] || in[8] ? 0 : 2;
    int log2poc = 0;
    if (poc_type == 0) {
        int max_delta_poc = (in[2] + 2) * (!!in[1] + 1) * 2;
        log2poc = 4;
        while ((1 << log2poc) <= max_delta_poc * 2) log2poc++;
    }
    int csp = in[12] & 0x00ff;
    int overscan_p = in[9] > 0 && in[9] <= 2;
    int overscan_i = overscan_p ? (in[9] == 2 ? 1 : 0) : 0;
    int vidformat = in[10] >= 0 && in[10] <= 5 ? in[10] : 5;
    int fullrange = in[11] >= 0 && in[11] <= 1 ? in[11] : (csp >= 0x000e ? 1 : 0);
    int colorprim = in[13] >= 0 && in[13] <= 12 ? in[13] : 2;
    int transfer = in[14] >= 0 && in[14] <= 18 ? in[14] : 2;
    int colmatrix = in[15] >= 0 && in[15] <= 14 ? in[15] : (csp >= 0x000e ? 0 : 2);
    int color_desc = colorprim != 2 || transfer != 2 || colmatrix != 2;
    int signal_type = vidformat != 5 || fullrange || color_desc;
    signal_type = signal_type ? 1 : 0;
    int chroma_loc_p = in[16] > 0 && in[16] <= 5 && in[17] == 1;
    int timing_p = in[18] > 0 && in[19] > 0;
    int restriction = !(in[23] && in[24] >= PROFILE_HIGH);
    int log2mv = 0;
    if (restriction) {
        int v = X264_MAX(1, in[25] * 4 - 1);
        log2mv = (int)log2f((float)v) + 1;
    }
    out[0] = num_reorder; out[1] = max_dec; out[2] = num_ref;
    out[3] = log2fn; out[4] = poc_type; out[5] = log2poc;
    out[6] = overscan_p; out[7] = overscan_i; out[8] = vidformat;
    out[9] = fullrange; out[10] = colorprim; out[11] = transfer;
    out[12] = colmatrix; out[13] = color_desc; out[14] = signal_type;
    out[15] = chroma_loc_p;
    out[16] = chroma_loc_p ? in[16] : 0;
    out[17] = chroma_loc_p ? in[16] : 0;
    out[18] = timing_p;
    out[19] = timing_p ? (uint32_t)in[18] : 0;
    out[20] = timing_p ? (uint32_t)(in[19] * 2) : 0;
    out[21] = timing_p && !in[20];
    out[22] = !!in[21]; out[23] = !!in[22];
    out[24] = restriction; out[25] = restriction;
    out[26] = 0; out[27] = 0; out[28] = log2mv; out[29] = log2mv;
}

// ---- x264_cqm_init MF computation (common/set.c), flat version ----
// SHIFT/DIV macros copied verbatim; emergency/QP-adjust tails excluded.
#define SHIFT(x, s) ((s) <= 0 ? (x) << -(s) : ((x) + (1 << ((s) - 1))) >> (s))
#define DIV(n, d) (((n) + ((d) >> 1)) / (d))
static const uint8_t dequant4_scale[6][3] = {{10,13,16},{11,14,18},{13,16,20},{14,18,23},{16,20,25},{18,23,29}};
static const uint16_t quant4_scale[6][3] = {{13107,8066,5243},{11916,7490,4660},{10082,6554,4194},{9362,5825,3647},{8192,5243,3355},{7282,4559,2893}};
static const uint8_t quant8_scan[16] = {0,3,4,3,3,1,5,1,4,5,2,5,3,1,5,1};
static const uint8_t dequant8_scale[6][6] = {{20,18,32,19,25,24},{22,19,35,21,28,26},{26,23,42,24,33,31},{28,25,45,26,35,33},{32,28,51,30,40,38},{36,32,58,34,46,43}};
static const uint16_t quant8_scale[6][6] = {{13107,11428,20972,12222,16777,15481},{11916,10826,19174,11058,14980,14290},{10082,8943,15978,9675,12710,11985},{9362,8228,14913,8931,11984,11259},{8192,7346,13159,7740,10486,9777},{7282,6428,11570,6830,9118,8640}};
// output layout must match shader mode 19
enum { MF_DQ4 = 0, MF_Q4 = 384, MF_UQ4 = 3712, MF_B4 = 7040, MF_B04 = 10368,
       MF_DQ8 = 13696, MF_Q8 = 15232, MF_UQ8 = 28544, MF_B8 = 41856, MF_B08 = 55168,
       MF_SIZE = 68480 };
static void ref_cqm_init_mf(const uint8_t lists[8][64], int dz0, int dz1,
                            int chroma_format, int transform8x8,
                            uint32_t out[MF_SIZE], int errs[3]) {
    int def_quant4[6][16], def_quant8[6][64], def_dequant4[6][16], def_dequant8[6][64];
    int quant4_mf[4][6][16], quant8_mf[4][6][64];
    int deadzone[4] = {32 - dz1, 32 - dz0, 32 - 11, 32 - 21};
    int max_qp_err = -1, max_chroma_qp_err = -1, min_qp_err = QP_MAX + 1;
    int num_8x8_lists = chroma_format == 3 ? 4 : transform8x8 ? 2 : 0;
    for (int q = 0; q < 6; q++) {
        for (int i = 0; i < 16; i++) {
            int j = (i & 1) + ((i >> 2) & 1);
            def_dequant4[q][i] = dequant4_scale[q][j];
            def_quant4[q][i] = quant4_scale[q][j];
        }
        for (int i = 0; i < 64; i++) {
            int j = quant8_scan[((i >> 1) & 12) | (i & 3)];
            def_dequant8[q][i] = dequant8_scale[q][j];
            def_quant8[q][i] = quant8_scale[q][j];
        }
    }
    for (int q = 0; q < 6; q++) {
        for (int i_list = 0; i_list < 4; i_list++)
            for (int i = 0; i < 16; i++) {
                out[MF_DQ4 + (i_list * 6 + q) * 16 + i] = def_dequant4[q][i] * lists[i_list][i];
                quant4_mf[i_list][q][i] = DIV(def_quant4[q][i] * 16, lists[i_list][i]);
            }
        for (int i_list = 0; i_list < num_8x8_lists; i_list++)
            for (int i = 0; i < 64; i++) {
                out[MF_DQ8 + (i_list * 6 + q) * 64 + i] = def_dequant8[q][i] * lists[4 + i_list][i];
                quant8_mf[i_list][q][i] = DIV(def_quant8[q][i] * 16, lists[4 + i_list][i]);
            }
    }
#define MAX_MF X264_MIN(0xffff, (1 << (25 - BIT_DEPTH)) - 1)
    for (int q = 0; q <= QP_MAX_SPEC; q++) {
        int j;
        for (int i_list = 0; i_list < 4; i_list++)
            for (int i = 0; i < 16; i++) {
                out[MF_UQ4 + (i_list * 52 + q) * 16 + i] =
                    (uint32_t)((1ULL << (q / 6 + 15 + 8)) / (uint64_t)quant4_mf[i_list][q % 6][i]);
                j = SHIFT(quant4_mf[i_list][q % 6][i], q / 6 - 1);
                out[MF_Q4 + (i_list * 52 + q) * 16 + i] = (uint16_t)j;
                if (!j) { min_qp_err = X264_MIN(min_qp_err, q); continue; }
                out[MF_B4 + (i_list * 52 + q) * 16 + i] = X264_MIN(DIV(deadzone[i_list] << 10, j), (1 << 15) / j);
                out[MF_B04 + (i_list * 52 + q) * 16 + i] = (1 << 15) / j;
                if (j > MAX_MF && q > max_qp_err && (i_list == CQM_4IY || i_list == CQM_4PY))
                    max_qp_err = q;
                if (j > MAX_MF && q > max_chroma_qp_err && (i_list == CQM_4IC || i_list == CQM_4PC))
                    max_chroma_qp_err = q;
            }
        if (transform8x8)
            for (int i_list = 0; i_list < num_8x8_lists; i_list++)
                for (int i = 0; i < 64; i++) {
                    out[MF_UQ8 + (i_list * 52 + q) * 64 + i] =
                        (uint32_t)((1ULL << (q / 6 + 16 + 8)) / (uint64_t)quant8_mf[i_list][q % 6][i]);
                    j = SHIFT(quant8_mf[i_list][q % 6][i], q / 6);
                    out[MF_Q8 + (i_list * 52 + q) * 64 + i] = (uint16_t)j;
                    if (!j) { min_qp_err = X264_MIN(min_qp_err, q); continue; }
                    out[MF_B8 + (i_list * 52 + q) * 64 + i] = X264_MIN(DIV(deadzone[i_list] << 10, j), (1 << 15) / j);
                    out[MF_B08 + (i_list * 52 + q) * 64 + i] = (1 << 15) / j;
                    if (j > MAX_MF && q > max_qp_err && (i_list == CQM_8IY || i_list == CQM_8PY))
                        max_qp_err = q;
                    if (j > MAX_MF && q > max_chroma_qp_err && (i_list == CQM_8IC || i_list == CQM_8PC))
                        max_chroma_qp_err = q;
                }
    }
    errs[0] = max_qp_err; errs[1] = max_chroma_qp_err; errs[2] = min_qp_err;
}
#undef SHIFT
#undef DIV

// ================= test scaffolding =================
static byteexact::Gpu *g_gpu;
static const char *g_spv;
static int g_total = 0, g_fail = 0;
static std::mt19937 g_rng(1234);

static void runCase(const std::string &name, uint32_t mode,
                    std::vector<uint32_t> in, std::vector<uint32_t> outInit,
                    const std::vector<uint32_t> &expectedOut,
                    const std::vector<uint32_t> &expectedStatus) {
    g_total++;
    std::vector<uint32_t> out = outInit;
    std::vector<uint32_t> status(16, 0xdeadbeefu);
    std::vector<std::vector<uint32_t>> bufs{in, out, status};
    try {
        g_gpu->run(g_spv, bufs, {mode}, 1);
    } catch (const std::exception &e) {
        std::cerr << "FAIL(run) " << name << ": " << e.what() << "\n";
        g_fail++;
        return;
    }
    bool ok = true;
    if (bufs[1].size() != expectedOut.size()) ok = false;
    else
        for (size_t i = 0; i < expectedOut.size(); i++)
            if (bufs[1][i] != expectedOut[i]) {
                std::cerr << "FAIL " << name << " out[" << i << "] got " << bufs[1][i]
                          << " exp " << expectedOut[i] << "\n";
                ok = false;
                break;
            }
    if (ok)
        for (size_t i = 0; i < expectedStatus.size(); i++)
            if (bufs[2][i] != expectedStatus[i]) {
                std::cerr << "FAIL " << name << " status[" << i << "] got " << bufs[2][i]
                          << " exp " << expectedStatus[i] << "\n";
                ok = false;
                break;
            }
    if (!ok) g_fail++;
}
static void pushI(std::vector<uint32_t> &v, int x) { v.push_back((uint32_t)x); }
static std::vector<uint32_t> bytesToWords(const uint8_t *p, size_t n, size_t total) {
    std::vector<uint32_t> v(total, 0);
    for (size_t i = 0; i < n && i < total; i++) v[i] = p[i];
    return v;
}
// C outer bit-writer context with optional flushed prefix (realign test)
struct OuterBs {
    // 16-byte aligned, zero-filled storage: x264 bs_init() supports
    // misaligned buffers via an offset, but the GPU port fixtures start
    // at a 4-aligned buffer (upstream uses ALIGNED_4 output buffers).
    uint8_t *buf = nullptr;
    size_t bufSize = 0;
    bs_t bs;
    int startByte = 0;
    OuterBs(const OuterBs &) = delete;
    OuterBs &operator=(const OuterBs &) = delete;
    ~OuterBs() { _aligned_free(buf); }
    explicit OuterBs(size_t n, int prefixKind = 0) : bufSize(n) {
        buf = (uint8_t *)_aligned_malloc(((n + 16) + 15) & ~(size_t)15, 16);
        memset(buf, 0, ((n + 16) + 15) & ~(size_t)15);
        bs_init(&bs, buf, (int)n);
        if (prefixKind == 1) { bs_write_ue(&bs, 5); bs_write1(&bs, 1); bs_write(&bs, 3, 5); }
        else if (prefixKind == 2) { bs_write(&bs, 8, 0xAB); bs_write_ue(&bs, 40); bs_write1(&bs, 0); bs_write1(&bs, 1); }
        else if (prefixKind == 3) { bs_write1(&bs, 1); }
        if (prefixKind) {
            bs_flush(&bs);
            startByte = (int)(bs.p - bs.p_start);
        }
    }
    std::vector<uint32_t> memberWords() const { return bytesToWords(buf, bufSize, bufSize); }
    int finalPos() const { return (int)(bs.p - bs.p_start); }
};
// generic SEI case (mode 0)
static void testGenericSei(int type, const std::vector<uint8_t> &payload, int prefixKind) {
    OuterBs o(8192, prefixKind);
    std::vector<uint32_t> initWords = o.memberWords();
    x264_sei_write(&o.bs, const_cast<uint8_t *>(payload.data()), (int)payload.size(), type);
    std::vector<uint32_t> in;
    pushI(in, type); pushI(in, (int)payload.size()); pushI(in, o.startByte);
    for (uint8_t b : payload) in.push_back(b);
    char nm[128];
    snprintf(nm, sizeof(nm), "sei_write type=%d size=%zu prefix=%d", type, payload.size(), prefixKind);
    runCase(nm, 0, in, initWords, o.memberWords(), {(uint32_t)0, (uint32_t)o.finalPos()});
}
// helper for builder cases: run C fn over OuterBs with prefix, compare.
template <typename F>
static void testBuilder(const std::string &name, uint32_t mode, std::vector<uint32_t> inHead,
                        int prefixKind, F &&callC, size_t outSize = 8192,
                        int statusWord0 = 0, bool checkStatus0 = true) {
    OuterBs o(outSize, prefixKind);
    std::vector<uint32_t> initWords = o.memberWords();
    x264_t h{};
    h.out.bs = o.bs;
    int ret = callC(h, &o.bs);
    (void)ret;
    // umid writes through &h.out.bs (a copy); its final position is in h.
    int finalPos = (mode == 10) ? (int)(h.out.bs.p - h.out.bs.p_start) : o.finalPos();
    std::vector<uint32_t> in = inHead;
    in.back() = (uint32_t)o.startByte; // last word is startByte placeholder
    std::vector<uint32_t> expStatus{(uint32_t)(checkStatus0 ? statusWord0 : 0), (uint32_t)finalPos};
    runCase(name, mode, in, initWords, o.memberWords(), expStatus);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        std::cerr << "usage: set_sei_parity <set_sei.spv>\n";
        return 2;
    }
    g_spv = argv[1];
    byteexact::Gpu gpu;
    g_gpu = &gpu;

    // ---- mode 0: generic sei_write ----
    {
        std::vector<int> types = {0, 1, 4, 5, 6, 7, 45, 137, 144, 147, 254, 255, 256, 510, 511, 765};
        std::vector<size_t> sizes = {0, 1, 2, 3, 254, 255, 256, 510, 511, 600};
        for (int t : types)
            for (size_t s : sizes) {
                if ((t + (int)s) % 3 == 0 && s > 300) continue; // keep count sane
                std::vector<uint8_t> pl(s);
                for (size_t i = 0; i < s; i++) pl[i] = (uint8_t)(i * 37 + t + s);
                testGenericSei(t, pl, 0);
            }
        for (int pk = 1; pk <= 3; pk++) {
            testGenericSei(5, {1, 2, 3, 4, 5}, pk);
            testGenericSei(0, {}, pk);
            testGenericSei(300, std::vector<uint8_t>(300, 0xCD), pk);
        }
        for (int k = 0; k < 20; k++) {
            int t = (int)(g_rng() % 800);
            size_t s = g_rng() % 700;
            std::vector<uint8_t> pl(s);
            for (auto &b : pl) b = (uint8_t)g_rng();
            testGenericSei(t, pl, (int)(g_rng() % 4));
        }
    }
    // ---- mode 1: recovery point ----
    for (int cnt : {0, 1, 2, 127, 128, 1000, 100000, 1 << 20}) {
        std::vector<uint32_t> in{(uint32_t)cnt, 0};
        testBuilder("recovery cnt=" + std::to_string(cnt), 1, in, cnt % 3 == 0 ? 1 : 0,
                    [cnt](x264_t &h, bs_t *s) { x264_sei_recovery_point_write(&h, s, cnt); return 0; });
    }
    // ---- mode 2: buffering period ----
    for (int hrd = 0; hrd <= 1; hrd++)
        for (auto [spsid, ilen, d1, d2] : std::vector<std::array<int, 4>>{
                 {0, 0, 0, 0}, {3, 5, 31, 7}, {1, 32, 0xFFFFFFFFu ? -1 : 0, 123456}, {2, 16, 65535, 0}}) {
            std::vector<uint32_t> in{(uint32_t)spsid, (uint32_t)hrd, (uint32_t)ilen,
                                     (uint32_t)d1, (uint32_t)d2, 0};
            testBuilder("buffering hrd=" + std::to_string(hrd), 2, in, 0,
                        [&](x264_t &h, bs_t *s) {
                            h.sps = new Sps{}; h.sps->i_id = spsid;
                            h.sps->vui.b_nal_hrd_parameters_present = hrd;
                            h.sps->vui.hrd.i_initial_cpb_removal_delay_length = ilen;
                            h.initial_cpb_removal_delay = d1;
                            h.initial_cpb_removal_delay_offset = d2;
                            x264_sei_buffering_period_write(&h, s);
                            return 0;
                        });
        }
    // ---- mode 3: pic timing ----
    for (int ps = 0; ps <= 9; ps++)
        for (int hrd = 0; hrd <= 1; hrd++) {
            std::vector<uint32_t> in{(uint32_t)hrd, (uint32_t)(hrd ? 0 : (ps & 1)), 18, 5000, 123, 5, 9,
                                     1u, (uint32_t)ps, 0};
            testBuilder("pic_timing ps=" + std::to_string(ps) + " hrd=" + std::to_string(hrd), 3, in,
                        ps % 4 == 0 ? 2 : 0, [&](x264_t &h, bs_t *s) {
                            static thread_local Sps sps; static thread_local Fenc fenc;
                            sps = Sps{}; fenc = Fenc{};
                            sps.vui.b_nal_hrd_parameters_present = hrd;
                            sps.vui.b_vcl_hrd_parameters_present = (hrd ? 0 : (ps & 1));
                            sps.vui.hrd.i_cpb_removal_delay_length = 18;
                            sps.vui.hrd.i_dpb_output_delay_length = 5;
                            sps.vui.b_pic_struct_present = 1;
                            fenc.i_cpb_delay = 5000; fenc.i_dpb_output_delay = 9;
                            fenc.i_pic_struct = ps;
                            h.sps = &sps; h.fenc = &fenc; h.i_cpb_delay_pir_offset = 123;
                            x264_sei_pic_timing_write(&h, s);
                            return 0;
                        });
        }
    // pic_timing: no hrd, no pic_struct (empty payload)
    {
        std::vector<uint32_t> in{0, 0, 99, 0, 0, 99, 0, 0, 1, 0};
        testBuilder("pic_timing empty", 3, in, 0, [](x264_t &h, bs_t *s) {
            static thread_local Sps sps; static thread_local Fenc fenc;
            sps = Sps{}; fenc = Fenc{}; fenc.i_pic_struct = 1;
            h.sps = &sps; h.fenc = &fenc;
            x264_sei_pic_timing_write(&h, s);
            return 0;
        });
    }
    // ---- mode 4: frame packing ----
    for (int fp = 0; fp <= 7; fp++)
        for (int odd = 0; odd <= 1; odd++) {
            std::vector<uint32_t> in{(uint32_t)fp, (uint32_t)odd, 0};
            testBuilder("frame_packing fp=" + std::to_string(fp) + " odd=" + std::to_string(odd), 4, in,
                        (fp + odd) % 3 == 0 ? 3 : 0, [=](x264_t &h, bs_t *s) {
                            h.param.i_frame_packing = fp;
                            h.fenc = new Fenc{}; h.fenc->i_frame = odd;
                            x264_sei_frame_packing_write(&h, s);
                            return 0;
                        });
        }
    // ---- mode 5: mastering display ----
    for (int k = 0; k < 6; k++) {
        uint16_t v[8];
        std::vector<uint32_t> in;
        for (int i = 0; i < 8; i++) {
            v[i] = k == 0 ? 0 : k == 1 ? 0xFFFF : (uint16_t)(g_rng() % 65536);
            in.push_back(v[i]);
        }
        uint32_t mx = k == 2 ? 0u : k == 3 ? 0xFFFFFFFFu : (uint32_t)g_rng();
        uint32_t mn = k == 4 ? 0x12345678u : (uint32_t)g_rng();
        in.push_back(mx); in.push_back(mn); in.push_back(0);
        testBuilder("mastering k=" + std::to_string(k), 5, in, k == 5 ? 1 : 0,
                    [=](x264_t &h, bs_t *s) {
                        for (int i = 0; i < 8; i++)
                            ((uint16_t *)&h.param.mastering_display)[i] = v[i];
                        h.param.mastering_display.i_display_max = mx;
                        h.param.mastering_display.i_display_min = mn;
                        x264_sei_mastering_display_write(&h, s);
                        return 0;
                    });
    }
    // ---- mode 6: content light level ----
    for (auto [a, b] : std::vector<std::pair<int, int>>{{0, 0}, {1, 2}, {65535, 65535}, {1000, 50}}) {
        std::vector<uint32_t> in{(uint32_t)a, (uint32_t)b, 0};
        testBuilder("cll", 6, in, 0, [=](x264_t &h, bs_t *s) {
            h.param.content_light_level.i_max_cll = a;
            h.param.content_light_level.i_max_fall = b;
            x264_sei_content_light_level_write(&h, s);
            return 0;
        });
    }
    // ---- mode 7: alternative transfer ----
    for (int v : {0, 1, 4, 8, 13, 255, -1}) {
        std::vector<uint32_t> in{(uint32_t)v, 0};
        testBuilder("alt_transfer v=" + std::to_string(v), 7, in, 0, [=](x264_t &h, bs_t *s) {
            h.param.i_alternative_transfer = v;
            x264_sei_alternative_transfer_write(&h, s);
            return 0;
        });
    }
    // ---- mode 8: filler ----
    for (int f : {0, 1, 2, 5, 100, 1000})
        for (int pk = 0; pk <= 1; pk++) {
            std::vector<uint32_t> in{(uint32_t)f, 0};
            testBuilder("filler f=" + std::to_string(f) + " pk=" + std::to_string(pk), 8, in, pk,
                        [=](x264_t &h, bs_t *s) { x264_filler_write(&h, s, f); return 0; });
        }
    // ---- mode 9: dec ref pic marking ----
    for (int fmbo = 0; fmbo <= 1; fmbo++)
        for (int cnt : {0, 1, 3}) {
            std::vector<int> diffs;
            std::vector<uint32_t> in{(uint32_t)fmbo, 17, (uint32_t)cnt};
            for (int i = 0; i < cnt; i++) {
                int d = 1 + (int)(g_rng() % 500);
                diffs.push_back(d);
                in.push_back((uint32_t)d);
            }
            in.push_back(0);
            testBuilder("dec_ref fmbo=" + std::to_string(fmbo) + " cnt=" + std::to_string(cnt), 9, in, 0,
                        [=](x264_t &hh, bs_t *s) {
                            hh.sps = new Sps{}; hh.sps->b_frame_mbs_only = fmbo;
                            hh.sh_backup.i_frame_num = 17;
                            hh.sh_backup.i_mmco_command_count = cnt;
                            for (int i = 0; i < cnt; i++)
                                hh.sh_backup.mmco[i].i_difference_of_pic_nums = diffs[i];
                            x264_sei_dec_ref_pic_marking_write(&hh, s);
                            return 0;
                        });
        }
    // ---- mode 10: avcintra umid ----
    for (int pk = 0; pk <= 2; pk++) {
        std::vector<uint32_t> in{0};
        testBuilder("umid pk=" + std::to_string(pk), 10, in, pk, [](x264_t &h, bs_t *s) {
            return x264_sei_avcintra_umid_write(&h, s);
        });
    }
    // ---- mode 11: avcintra vanc ----
    for (int len : {-1, 0, 1, 19, 20, 21, 100, 497, 6000, 6001}) {
        OuterBs o(8192, 0);
        x264_t h{};
        h.out.bs = o.bs;
        int ret = x264_sei_avcintra_vanc_write(&h, &o.bs, len);
        o.bs = h.out.bs; // umid/vanc advance h.out.bs, not o.bs
        std::vector<uint32_t> in{(uint32_t)len, 0};
        std::vector<uint32_t> expSt{(uint32_t)ret, (uint32_t)o.finalPos()};
        std::vector<uint32_t> init(8192, 0);
        runCase("vanc len=" + std::to_string(len), 11, in, init, o.memberWords(), expSt);
    }
    // ---- mode 12: version ----
    {
        struct VC { const char *prefix; const char *opts; };
        std::vector<VC> cases = {
            {"x264 - core 164 - H.264/MPEG-4 AVC codec - Copyleft 2003-2024 - http://www.videolan.org/x264.html - options: ", "cabac=1 ref=16"},
            {"x264 - core 164r1 - H.264/MPEG-4 AVC codec - Copyright 2003-2024 - http://www.videolan.org/x264.html - options: ", ""},
            {"P", "o"},
            {"pre ", std::string(400, 'x').c_str()},
        };
        std::string longOpts(400, 'x');
        cases[3].opts = longOpts.c_str();
        for (auto &c : cases) {
            OuterBs o(8192, 0);
            x264_t h{};
            int ret = ref_sei_version_write(&h, &o.bs, c.opts, c.prefix);
            std::vector<uint32_t> in{0, (uint32_t)strlen(c.prefix), (uint32_t)strlen(c.opts)};
            for (const char *p = c.prefix; *p; p++) in.push_back((uint8_t)*p);
            for (const char *p = c.opts; *p; p++) in.push_back((uint8_t)*p);
            runCase(std::string("version optslen=") + std::to_string(strlen(c.opts)), 12, in,
                    std::vector<uint32_t>(8192, 0), o.memberWords(),
                    {(uint32_t)ret, (uint32_t)o.finalPos()});
        }
        // NULL opts
        {
            OuterBs o(8192, 0);
            x264_t h{};
            int ret = ref_sei_version_write(&h, &o.bs, nullptr, "P");
            std::vector<uint32_t> in{0, 1, 0xFFFFFFFFu, (uint32_t)'P'};
            runCase("version null opts", 12, in, std::vector<uint32_t>(8192, 0),
                    o.memberWords(), {(uint32_t)ret, (uint32_t)o.finalPos()});
        }
    }
    // ---- mode 13: sps_init_scaling_list ----
    {
        auto runScaling = [&](int preset, const uint8_t cust[8][64], const std::string &name) {
            Sps sps{}; Param param{};
            sps.i_cqm_preset = preset;
            param.i_cqm_preset = preset;
            memcpy(param.cqm_4iy, cust[0], 16); memcpy(param.cqm_4py, cust[1], 16);
            memcpy(param.cqm_4ic, cust[2], 16); memcpy(param.cqm_4pc, cust[3], 16);
            memcpy(param.cqm_8iy, cust[4], 64); memcpy(param.cqm_8py, cust[5], 64);
            memcpy(param.cqm_8ic, cust[6], 64); memcpy(param.cqm_8pc, cust[7], 64);
            x264_sps_init_scaling_list(&sps, &param);
            std::vector<uint32_t> expected(512, 0);
            for (int l = 0; l < 8; l++) {
                int len = l < 4 ? 16 : 64;
                for (int i = 0; i < len; i++) expected[l * 64 + i] = sps.scaling_list[l][i];
            }
            std::vector<uint32_t> in{(uint32_t)preset};
            const uint8_t *srcs[8] = {cust[0], cust[1], cust[2], cust[3], cust[4], cust[5], cust[6], cust[7]};
            for (int l = 0; l < 8; l++) {
                int len = l < 4 ? 16 : 64;
                for (int i = 0; i < len; i++) in.push_back(srcs[l][i]);
            }
            // shader pads with zeros; expected built the same way, but
            // for FLAT the C list is flat16 (len<64 entries for 4x lists
            // are 16) so driver also asserts padding separately via the
            // zero-filled expected vector.
            runCase(name, 13, in, std::vector<uint32_t>(512, 0), expected, {});
        };
        uint8_t zeros[8][64] = {};
        uint8_t rnd[8][64];
        for (int l = 0; l < 8; l++)
            for (int i = 0; i < 64; i++) rnd[l][i] = (uint8_t)(1 + g_rng() % 255);
        uint8_t withZero[8][64];
        memcpy(withZero, rnd, sizeof(rnd));
        withZero[0][5] = 0; withZero[4][63] = 0; withZero[7][0] = 0;
        uint8_t maxv[8][64];
        memset(maxv, 255, sizeof(maxv));
        runScaling(0, zeros, "scaling_init flat");
        runScaling(1, zeros, "scaling_init jvt");
        runScaling(2, rnd, "scaling_init custom random");
        runScaling(2, withZero, "scaling_init custom zeros->jvt fallback");
        runScaling(2, zeros, "scaling_init custom all zero");
        runScaling(2, maxv, "scaling_init custom 255");
    }
    // ---- mode 14: cqm_parse_file (buffer) ----
    {
        auto jmlist = [](const char *name, const uint8_t *vals, int n, bool uSuffix) {
            std::string s = name;
            if (uSuffix) s += 'U';
            s += " = {";
            for (int i = 0; i < n; i++) {
                if (i) s += ", ";
                s += std::to_string(vals[i]);
            }
            s += " }\n";
            return s;
        };
        auto runParse = [&](const std::string &text, int chroma444, const std::string &name) {
            x264_t h{};
            uint8_t *arrs[8] = {h.param.cqm_4iy, h.param.cqm_4py, h.param.cqm_4ic, h.param.cqm_4pc,
                                h.param.cqm_8iy, h.param.cqm_8py, h.param.cqm_8ic, h.param.cqm_8pc};
            for (int l = 0; l < 8; l++) memset(arrs[l], 0xEE, 64);
            std::string buf = text;
            int ret = ref_cqm_parse_buffer(&h, buf.data(), chroma444);
            std::vector<uint32_t> expected(512, 0xEE);
            for (int l = 0; l < 8; l++) {
                int len = l < 4 ? 16 : 64;
                for (int i = 0; i < len; i++) expected[l * 64 + i] = arrs[l][i];
            }
            std::vector<uint32_t> in{(uint32_t)text.size(), (uint32_t)chroma444};
            for (char c : text) in.push_back((uint8_t)c);
            std::vector<uint32_t> expSt(16, 0);
            expSt[0] = (uint32_t)ret;
            // per-list rets not separately returned by C file parser;
            // compare only aggregate in status[0] via expectedStatus
            // trimmed to 1 word by runCase usage below.
            runCase(name, 14, in, std::vector<uint32_t>(512, 0), expected, {(uint32_t)ret});
            (void)expSt;
        };
        uint8_t v16[16], v64[64];
        for (int i = 0; i < 16; i++) v16[i] = (uint8_t)(1 + i);
        for (int i = 0; i < 64; i++) v64[i] = (uint8_t)(1 + i % 250);
        std::string full;
        full += jmlist("INTRA4X4_LUMA", v16, 16, false);
        full += jmlist("INTER4X4_LUMA", v16, 16, false);
        full += jmlist("INTRA4X4_CHROMA", v16, 16, false);
        full += jmlist("INTER4X4_CHROMA", v16, 16, false);
        full += jmlist("INTRA8X8_LUMA", v64, 64, false);
        full += jmlist("INTER8X8_LUMA", v64, 64, false);
        full += jmlist("INTRA8X8_CHROMA", v64, 64, false);
        full += jmlist("INTER8X8_CHROMA", v64, 64, false);
        runParse(full, 1, "cqm_parse full chroma444");
        runParse(full, 0, "cqm_parse full no-chroma444 (8ic/8pc untouched)");
        runParse("", 1, "cqm_parse empty (all memset16)");
        runParse("INTRA4X4_LUMA = {0}\n", 0, "cqm_parse first coef 0 -> jvt4i");
        runParse("INTRA8X8_LUMA = {0}\n", 0, "cqm_parse 8x8 first coef 0 -> jvt8i");
        runParse(std::string("INTRA4X4_LUMA = {1,2,0,4") + std::string(13, ' ') + "}\n", 0,
                 "cqm_parse bad coef 0 mid");
        runParse("INTER4X4_LUMA = {300}\n", 0, "cqm_parse coef 300 bad");
        runParse("INTER4X4_LUMA = {256}\n", 0, "cqm_parse coef 256 bad");
        runParse("INTER4X4_LUMA = {255,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15}\n", 0,
                 "cqm_parse coef 255 ok");
        runParse("INTRA4X4_LUMA = {1,2,3}\nINTRA4X4_CHROMA = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16}\n", 0,
                 "cqm_parse short then next INT var");
        runParse("INTRA4X4_LUMA = {1,2,3}\n", 0, "cqm_parse short at EOF");
        runParse(jmlist("INTRA4X4_LUMA", v16, 16, true), 0, "cqm_parse U suffix");
        std::string vname = jmlist("INTER4X4_LUMA", v16, 16, false);
        vname.insert(14, "V");
        runParse(vname, 0, "cqm_parse V suffix");
        runParse("# INTRA4X4_LUMA = {9,9,9}\nINTER4X4_LUMA = {-5,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16}\n", 0,
                 "cqm_parse comment + negative (digit strpbrk)");
        runParse("INTRA4X4_LUMA\t=\n1\t2\n3,4,5 6,7,8,9,10,11,12,13,14,15,16\n", 0,
                 "cqm_parse whitespace/commas");
        // truncated final list exactly at EOF after 63 of 64
        {
            std::string t = "INTRA8X8_LUMA = {";
            for (int i = 0; i < 63; i++) t += std::to_string(1 + i) + ",";
            runParse(t, 0, "cqm_parse 8x8 truncated EOF");
        }
    }
    // ---- mode 15: scaling_list_write ----
    {
        uint8_t lists[8][64];
        auto runSLW = [&](int idx, const std::string &name) {
            Sps sps{};
            for (int l = 0; l < 8; l++) sps.scaling_list[l] = lists[l];
            OuterBs o(4096, 0);
            scaling_list_write(&o.bs, &sps, idx);
            bs_flush(&o.bs);
            std::vector<uint32_t> in{(uint32_t)idx, 0};
            for (int l = 0; l < 8; l++)
                for (int i = 0; i < 64; i++) in.push_back(lists[l][i]);
            runCase(name, 15, in, std::vector<uint32_t>(4096, 0),
                    bytesToWords(o.buf, 4096, 4096), {0u, (uint32_t)o.finalPos()});
        };
        // variant A: all jvt
        for (int l = 0; l < 8; l++) memcpy(lists[l], x264_cqm_jvt[l], 64);
        for (int idx = 0; idx < 8; idx++) runSLW(idx, "slw jvt idx=" + std::to_string(idx));
        // variant B: flat (16) everywhere
        memset(lists, 16, sizeof(lists));
        for (int idx = 0; idx < 8; idx++) runSLW(idx, "slw flat idx=" + std::to_string(idx));
        // variant C: random distinct per list
        for (int l = 0; l < 8; l++)
            for (int i = 0; i < 64; i++) lists[l][i] = (uint8_t)(1 + g_rng() % 200);
        for (int idx = 0; idx < 8; idx++) runSLW(idx, "slw random idx=" + std::to_string(idx));
        // variant D: chroma == luma (def-list equality for idx 2,3,6,7)
        memcpy(lists[2], lists[0], 16); memcpy(lists[3], lists[1], 16);
        memcpy(lists[6], lists[4], 64); memcpy(lists[7], lists[5], 64);
        for (int idx = 0; idx < 8; idx++) runSLW(idx, "slw chroma=luma idx=" + std::to_string(idx));
        // variant E: constant tail (run-length path)
        for (int l = 0; l < 8; l++)
            for (int i = 0; i < 64; i++) lists[l][i] = (uint8_t)(10 + (i < 20 ? i : 0));
        for (int idx = 0; idx < 8; idx++) runSLW(idx, "slw const-tail idx=" + std::to_string(idx));
        // variant F: high values (negative deltas, int8 wrap)
        for (int l = 0; l < 8; l++)
            for (int i = 0; i < 64; i++) lists[l][i] = (uint8_t)(200 - (i % 90));
        for (int idx = 0; idx < 8; idx++) runSLW(idx, "slw high idx=" + std::to_string(idx));
    }
    // ---- mode 16: sps_init_reconfigurable (crop/aspect) ----
    for (int k = 0; k < 14; k++) {
        int mbw = 1 + (int)(g_rng() % 240);
        int mbh = 1 + (int)(g_rng() % 135);
        int w = mbw * 16 - (int)(g_rng() % 16);
        int hgt = mbh * 16 - (int)(g_rng() % 16);
        int cl = k == 0 ? 0 : (int)(g_rng() % 8);
        int ct = k == 1 ? 0 : (int)(g_rng() % 8);
        int cr = k == 2 ? 0 : (int)(g_rng() % 8);
        int cb = k == 3 ? 0 : (int)(g_rng() % 8);
        int sw = k == 4 ? 0 : k == 5 ? -3 : (int)(g_rng() % 200);
        int sh = k == 6 ? 0 : k == 7 ? -1 : (int)(g_rng() % 200);
        Sps sps{}; Param param{};
        sps.i_mb_width = mbw; sps.i_mb_height = mbh;
        param.i_width = w; param.i_height = hgt;
        param.crop_rect = {cl, ct, cr, cb};
        param.vui.i_sar_width = sw; param.vui.i_sar_height = sh;
        x264_sps_init_reconfigurable(&sps, &param);
        std::vector<uint32_t> in{(uint32_t)mbw, (uint32_t)mbh, (uint32_t)w, (uint32_t)hgt,
                                 (uint32_t)cl, (uint32_t)ct, (uint32_t)cr, (uint32_t)cb,
                                 (uint32_t)sw, (uint32_t)sh};
        std::vector<uint32_t> exp{(uint32_t)sps.crop.i_left, (uint32_t)sps.crop.i_top,
                                  (uint32_t)sps.crop.i_right, (uint32_t)sps.crop.i_bottom,
                                  (uint32_t)sps.b_crop, (uint32_t)sps.vui.b_aspect_ratio_info_present,
                                  (uint32_t)(sps.vui.b_aspect_ratio_info_present ? sps.vui.i_sar_width : 0),
                                  (uint32_t)(sps.vui.b_aspect_ratio_info_present ? sps.vui.i_sar_height : 0)};
        exp.resize(512, 0);
        runCase("reconfigurable k=" + std::to_string(k), 16, in, std::vector<uint32_t>(512, 0), exp, {});
    }
    // ---- mode 17: sps_init scalar derivations ----
    {
        auto runScalar = [&](const int inArr[26], const std::string &name) {
            uint32_t exp[30];
            ref_sps_init_scalar(inArr, exp);
            std::vector<uint32_t> in;
            for (int i = 0; i < 26; i++) in.push_back((uint32_t)inArr[i]);
            std::vector<uint32_t> expected(512, 0);
            for (int i = 0; i < 30; i++) expected[i] = exp[i];
            runCase(name, 17, in, std::vector<uint32_t>(512, 0), expected, {});
        };
        int base[26] = {};
        // directed edges
        for (int pyr = 0; pyr <= 3; pyr++)
            for (int keyint : {1, 2, 250}) {
                int a[26] = {0};
                memcpy(a, base, sizeof(a));
                a[0] = 4; a[1] = pyr; a[2] = 3; a[3] = 6; a[4] = keyint; a[6] = 120;
                a[9] = 1; a[11] = -1; a[12] = 2; a[17] = 1; a[16] = 3;
                a[18] = 1; a[19] = 30; a[25] = 16;
                runScalar(a, "sps_scalar pyr/keyint");
            }
        for (int k = 0; k < 200; k++) {
            int a[26];
            a[0] = (int)(g_rng() % 20);
            a[1] = (int)(g_rng() % 4);
            a[2] = (int)(g_rng() % 17);
            a[3] = (int)(g_rng() % 12);
            a[4] = (int)(g_rng() % 300);
            a[5] = (int)(g_rng() % 2);
            a[6] = 1 + (int)(g_rng() % 480);
            a[7] = (int)(g_rng() % 2);
            a[8] = (int)(g_rng() % 3 == 0 ? 100 * (int)(g_rng() % 3) : 0);
            a[9] = (int)(g_rng() % 6) - 1;
            a[10] = (int)(g_rng() % 9) - 1;
            a[11] = (int)(g_rng() % 5) - 1;
            a[12] = (int)(g_rng() % 40);
            a[13] = (int)(g_rng() % 17) - 2;
            a[14] = (int)(g_rng() % 23) - 2;
            a[15] = (int)(g_rng() % 19) - 2;
            a[16] = (int)(g_rng() % 9) - 1;
            a[17] = (int)(g_rng() % 4);
            a[18] = (int)(g_rng() % 4) - 1;
            a[19] = (int)(g_rng() % 4) - 1;
            a[20] = (int)(g_rng() % 2);
            a[21] = (int)(g_rng() % 2);
            a[22] = (int)(g_rng() % 2);
            a[23] = (int)(g_rng() % 2);
            a[24] = std::vector<int>{66, 77, 100, 110, 122, 244}[(int)(g_rng() % 6)];
            a[25] = (int)(g_rng() % 80);
            runScalar(a, "sps_scalar random k=" + std::to_string(k));
        }
    }
    // ---- mode 18: validate_levels ----
    {
        struct VL { int prof, mbw, mbh, maxdec, lvl, vbvmax, vbvbuf, mvr, inter, fake, fpsn, fpsd; };
        std::vector<VL> cases;
        for (int lvl : {10, 9, 11, 12, 20, 30, 40, 41, 42, 50, 51, 62, 99, 0})
            cases.push_back({100, 120, 68, 4, lvl, 1000, 1000, 16, 0, 0, 30, 1});
        cases.push_back({100, 120, 68, 4, 40, 1000, 1000, 16, 0, 0, 30, 1});
        cases.push_back({122, 1920, 1080, 16, 51, 999999, 999999, 9999, 1, 1, 60, 1});
        cases.push_back({66, 10, 10, 1, 10, 0, 0, 64, 0, 0, 0, 0});
        cases.push_back({77, 10, 10, 1, 10, 65, 0, 65, 0, 0, 0, 0});   // vbv/mv just over
        cases.push_back({110, 10, 10, 1, 10, 128 * 12 / 4, 350 * 12 / 4, 64, 0, 0, 5, 0}); // exact limits, fps_den=0
        cases.push_back({100, 10, 10, 1, 10, 128 * 5 / 4 + 1, 0, 0, 1, 0, 0, -1}); // fps_den<0 skipped
        cases.push_back({244, 500, 500, 3, 62, 0, 0, 0, 0, 0, 100000, 1}); // mb rate over
        for (int k = 0; k < 120; k++) {
            VL v;
            v.prof = std::vector<int>{66, 77, 100, 110, 122, 244}[(int)(g_rng() % 6)];
            v.mbw = 1 + (int)(g_rng() % 300);
            v.mbh = 1 + (int)(g_rng() % 300);
            v.maxdec = (int)(g_rng() % 20);
            v.lvl = std::vector<int>{10, 11, 20, 30, 31, 40, 41, 50, 51, 52, 60, 62, 77}[(int)(g_rng() % 13)];
            v.vbvmax = (int)(g_rng() % 300000);
            v.vbvbuf = (int)(g_rng() % 300000);
            v.mvr = (int)(g_rng() % 600);
            v.inter = (int)(g_rng() % 2);
            v.fake = (int)(g_rng() % 2);
            v.fpsn = (int)(g_rng() % 120);
            v.fpsd = (int)(g_rng() % 3) - 1;
            cases.push_back(v);
        }
        for (size_t i = 0; i < cases.size(); i++) {
            auto &v = cases[i];
            int ret = ref_validate_levels(v.prof, v.mbw, v.mbh, v.maxdec, v.lvl, v.vbvmax,
                                          v.vbvbuf, v.mvr, v.inter, v.fake, v.fpsn, v.fpsd);
            std::vector<uint32_t> in{(uint32_t)v.prof, (uint32_t)v.mbw, (uint32_t)v.mbh,
                                     (uint32_t)v.maxdec, (uint32_t)v.lvl, (uint32_t)v.vbvmax,
                                     (uint32_t)v.vbvbuf, (uint32_t)v.mvr, (uint32_t)v.inter,
                                     (uint32_t)v.fake, (uint32_t)v.fpsn, (uint32_t)v.fpsd};
            runCase("validate_levels i=" + std::to_string(i), 18, in,
                    std::vector<uint32_t>(64, 0), std::vector<uint32_t>(64, 0), {(uint32_t)ret});
        }
    }
    // ---- mode 19: cqm_init MF tables ----
    {
        auto runMf = [&](const uint8_t lists[8][64], int dz0, int dz1, int chroma,
                         int transform, const std::string &name) {
            std::vector<uint32_t> exp(MF_SIZE, 0);
            int errs[3];
            ref_cqm_init_mf(lists, dz0, dz1, chroma, transform, exp.data(), errs);
            std::vector<uint32_t> in{(uint32_t)dz0, (uint32_t)dz1, (uint32_t)chroma, (uint32_t)transform};
            for (int l = 0; l < 8; l++)
                for (int i = 0; i < 64; i++) in.push_back(lists[l][i]);
            runCase(name, 19, in, std::vector<uint32_t>(MF_SIZE, 0), exp,
                    {(uint32_t)errs[0], (uint32_t)errs[1], (uint32_t)errs[2]});
        };
        uint8_t flat[8][64], jvtl[8][64], rnd[8][64], ones[8][64], maxl[8][64];
        memset(flat, 16, sizeof(flat));
        memset(ones, 1, sizeof(ones));
        memset(maxl, 255, sizeof(maxl));
        for (int l = 0; l < 8; l++) memcpy(jvtl[l], x264_cqm_jvt[l], 64);
        for (int l = 0; l < 8; l++)
            for (int i = 0; i < 64; i++) rnd[l][i] = (uint8_t)(1 + g_rng() % 255);
        runMf(flat, 11, 21, 1, 0, "cqm_mf flat 420");
        runMf(flat, 11, 21, 1, 1, "cqm_mf flat 420 t8");
        runMf(jvtl, 11, 21, 1, 1, "cqm_mf jvt 420 t8");
        runMf(jvtl, 0, 32, 3, 0, "cqm_mf jvt 444 not8 (num8=4 dequant only)");
        runMf(jvtl, 5, 7, 3, 1, "cqm_mf jvt 444 t8");
        runMf(rnd, 11, 21, 1, 1, "cqm_mf random");
        runMf(ones, 32, 32, 1, 1, "cqm_mf ones dz32");
        runMf(maxl, 0, 0, 3, 1, "cqm_mf max dz0");
        runMf(rnd, 17, 3, 2, 1, "cqm_mf random2 422");
        runMf(rnd, 21, 11, 0, 0, "cqm_mf random3 400 not8");
    }

    std::cout << "set_sei_parity: " << (g_total - g_fail) << "/" << g_total
              << " cases passed";
    if (g_fail) std::cout << " (" << g_fail << " FAILURES)";
    std::cout << "\n";
    return g_fail ? 1 : 0;
}
