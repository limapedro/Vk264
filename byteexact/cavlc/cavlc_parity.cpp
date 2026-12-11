// U07 cavlc parity driver.
// C reference: the CAVLC macroblock-syntax functions of
// x264-vulkan/encoder/cavlc.c (cavlc_mb_header_i/p/b, cavlc_mvd,
// cavlc_8x8_mvd, cavlc_qp_delta, cbp line of x264_macroblock_write_cavlc,
// residual-category head of the x264_cavlc_block_residual macro) and the
// Exp-Golomb writers of common/bitstream.h, copied with only the struct
// stubs needed to compile them standalone. Tables copied verbatim from
// encoder/cavlc.c and common/tables.c / common/macroblock.h.
// GPU side: cavlc_syntax.comp (this dir) and cavlc_packet.comp (verbatim
// copy of x264-vulkan/vulkan/cavlc_packet.comp, RBSP emulation prevention).
// cavlc_mvd's mv-prediction (x264_mb_predict_mv) is an mvpred unit; here the
// driver supplies mv-predicted_mv, which is exactly what cavlc_mvd encodes.
#include "../harness/parity_harness.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <utility>
#include <vector>

static int g_fail = 0;

// ---------- minimal bs_t stub (bit reservoir, MSB-first) ----------
struct bs_t { std::vector<std::uint32_t> words; int bitpos = 0; };
static void bs_write(bs_t* s, int i_count, uint32_t i_bits) {
    for (int k = i_count - 1; k >= 0; --k) {
        size_t w = size_t(s->bitpos) / 32;
        if (w >= s->words.size()) s->words.resize(w + 1, 0);
        if ((i_bits >> k) & 1u) s->words[w] |= 1u << (31 - (s->bitpos & 31));
        ++s->bitpos;
    }
}
static inline void bs_write1(bs_t* s, uint32_t i_bit) { bs_write(s, 1, i_bit); }
#define bs_write_vlc(s, v) bs_write(s, (v).i_size, (v).i_bits)
struct vlc_t { uint16_t i_bits; uint8_t i_size; };

// ---------- verbatim from common/bitstream.h ----------
static const uint8_t x264_ue_size_tab[256] =
{
     1, 1, 3, 3, 5, 5, 5, 5, 7, 7, 7, 7, 7, 7, 7, 7,
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
    11,11,11,11,11,11,11,11,11,11,11,11,11,11,11,11,
    11,11,11,11,11,11,11,11,11,11,11,11,11,11,11,11,
    13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,
    13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,
    13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,
    13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
};
/* Only works on values under 255. */
static inline void bs_write_ue(bs_t* s, int val) { bs_write(s, x264_ue_size_tab[val + 1], val + 1); }
static inline void bs_write_se(bs_t* s, int val) {
    int size = 0;
    int tmp = 1 - val * 2;
    if (tmp < 0) tmp = val * 2;
    val = tmp;
    if (tmp >= 0x100) { size = 16; tmp >>= 8; }
    size += x264_ue_size_tab[tmp];
    bs_write(s, size, val);
}
static inline void bs_write_te(bs_t* s, int x, int val) {
    if (x == 1) bs_write1(s, 1 ^ val);
    else bs_write_ue(s, val);
}
// ---------- verbatim from common/bitstream.c ----------
static uint8_t* nal_escape_c(uint8_t* dst, uint8_t* src, uint8_t* end) {
    if (src < end) *dst++ = *src++;
    if (src < end) *dst++ = *src++;
    while (src < end) {
        if (src[0] <= 0x03 && !dst[-2] && !dst[-1]) *dst++ = 0x03;
        *dst++ = *src++;
    }
    return dst;
}

// ---------- verbatim tables: encoder/cavlc.c ----------
static const uint8_t cbp_to_golomb[2][2][48] =
{
    {{ 0,  1,  2,  5,  3,  6, 14, 10,  4, 15,  7, 11,  8, 12, 13,  9 },
     { 1, 10, 11,  6, 12,  7, 14,  2, 13, 15,  8,  3,  9,  4,  5,  0 }},
    {{ 0,  2,  3,  7,  4,  8, 17, 13,  5, 18,  9, 14, 10, 15, 16, 11,
       1, 32, 33, 36, 34, 37, 44, 40, 35, 45, 38, 41, 39, 42, 43, 19,
       6, 24, 25, 20, 26, 21, 46, 28, 27, 47, 22, 29, 23, 30, 31, 12 },
     { 3, 29, 30, 17, 31, 18, 37,  8, 32, 38, 19,  9, 20, 10, 11,  2,
       16, 33, 34, 21, 35, 22, 39,  4, 36, 40, 23,  5, 24,  6,  7,  1,
       41, 42, 43, 25, 44, 26, 46, 12, 45, 47, 27, 13, 28, 14, 15,  0 }}
};
static const uint8_t mb_type_b_to_golomb[3][9]=
{
    { 4,  8, 12, 10,  6, 14, 16, 18, 20 },
    { 5,  9, 13, 11,  7, 15, 17, 19, 21 },
    { 1, -1, -1, -1,  2, -1, -1, -1,  3 }
};
static const uint8_t subpartition_p_to_golomb[4]={ 3, 1, 2, 0 };
static const uint8_t subpartition_b_to_golomb[13]={ 10,  4, 5,  1, 11,  6,  7,  2, 12,  8,  9,  3,  0 };
static const uint8_t ct_index[17] = {0,0,1,1,2,2,2,2,3,3,3,3,3,3,3,3,3};
// verbatim from common/tables.c
static const vlc_t x264_coeff0_token[6] =
{
    { 0x1, 1 }, { 0x3, 2 }, { 0xf, 4 }, { 0x3, 6 }, { 0x1, 2 }, { 0x1, 1 },
};
// verbatim from common/macroblock.h
static const uint8_t x264_mb_type_list_table[19][2][2] =
{
    {{0,0},{0,0}}, {{0,0},{0,0}}, {{0,0},{0,0}}, {{0,0},{0,0}},
    {{1,1},{0,0}}, {{0,0},{0,0}}, {{1,1},{0,0}}, {{0,0},{0,0}},
    {{1,1},{0,0}}, {{1,0},{0,1}}, {{1,1},{0,1}},
    {{0,1},{1,0}}, {{0,0},{1,1}}, {{0,1},{1,1}},
    {{1,1},{1,0}}, {{1,0},{1,1}}, {{1,1},{1,1}},
    {{0,0},{0,0}}, {{0,0},{0,0}}
};
static const uint8_t x264_mb_partition_listX_table[2][17] =
{{
    1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0
},{
    0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0
}};
// enums (common/macroblock.h, common/base.h, common/predict.h values used)
enum { I_4x4=0, I_8x8=1, I_16x16=2, I_PCM=3, P_L0=4, P_8x8=5, P_SKIP=6,
       B_DIRECT=7, B_L0_L0=8, B_L1_L1=12, B_BI_BI=16, B_8x8=17 };
enum { D_L0_4x4=0, D_L0_8x4=1, D_L0_4x8=2, D_L0_8x8=3, D_8x8=13, D_16x8=14, D_8x16=15, D_16x16=16 };
enum { DCT_LUMA_DC=0, DCT_LUMA_AC=1, DCT_LUMA_4x4=2, DCT_CHROMA_DC=3, DCT_CHROMA_AC=4, DCT_LUMA_8x8=5 };
enum { SLICE_TYPE_P=0, SLICE_TYPE_B=1, SLICE_TYPE_I=2 };
#define IS_INTRA(t) ((t)==I_4x4||(t)==I_8x8||(t)==I_16x16||(t)==I_PCM)
#define QP_MAX_SPEC 51
#define CHROMA_V_SHIFT_OF(s) (s) // fixture-supplied, as in cavlc.c macro uses compile-time

// ---------- stub state ----------
struct Ref {
    bs_t bs;
    int slice_type, mb_type, partition, fref[2];
    int ref_[2][4];            // slots for scan indices 0,4,8,12
    int sub_partition[4];
    int cbp_luma, cbp_chroma, qp, last_qp;
    int intra16_fix, chroma_fix, tf8x8_flag, tf8x8_mode_pps, tf8x8_allowed;
    int analyse_psub8x8;
    int intra_pred[16], intra_mode[16];
    std::vector<std::pair<int,int>> mvd; // mv - predicted (what cavlc_mvd encodes)
    size_t mvd_cursor = 0;
    int nnz_luma_dc = 0, nnz_chroma_dc[2] = {0,0};
};

// x264_mb_predict_intra4x4_mode / pred_mode4x4_fix results are supplied as
// intra_pred[]/intra_mode[] (fixed-mode domain), exactly the two integers
// cavlc_mb_header_i compares.
static void cavlc_mb_header_i(Ref& h, int i_mb_type, int i_mb_i_offset, int chroma) {
    bs_t* s = &h.bs;
    if (i_mb_type == I_16x16) {
        bs_write_ue(s, i_mb_i_offset + 1 + h.intra16_fix + h.cbp_chroma * 4 + (h.cbp_luma == 0 ? 0 : 12));
    } else {
        int di = i_mb_type == I_8x8 ? 4 : 1;
        bs_write_ue(s, i_mb_i_offset + 0);
        if (h.tf8x8_mode_pps) bs_write1(s, h.tf8x8_flag);
        for (int i = 0; i < 16; i += di) {
            int i_pred = h.intra_pred[i];
            int i_mode = h.intra_mode[i];
            if (i_pred == i_mode) bs_write1(s, 1);
            else bs_write(s, 4, i_mode - (i_mode > i_pred));
        }
    }
    if (chroma) bs_write_ue(s, h.chroma_fix);
}
static void cavlc_mvd(Ref& h) { // predictor stubbed: pair already mv-mvp
    auto p = h.mvd.at(h.mvd_cursor++);
    bs_write_se(&h.bs, p.first);
    bs_write_se(&h.bs, p.second);
}
static inline void cavlc_8x8_mvd(Ref& h, int i) {
    switch (h.sub_partition[i]) {
        case D_L0_8x8: cavlc_mvd(h); break;
        case D_L0_8x4: cavlc_mvd(h); cavlc_mvd(h); break;
        case D_L0_4x8: cavlc_mvd(h); cavlc_mvd(h); break;
        case D_L0_4x4: cavlc_mvd(h); cavlc_mvd(h); cavlc_mvd(h); cavlc_mvd(h); break;
    }
}
static void cavlc_mb_header_p(Ref& h, int i_mb_type, int chroma) {
    bs_t* s = &h.bs;
    if (i_mb_type == P_L0) {
        if (h.partition == D_16x16) {
            bs_write1(s, 1);
            if (h.fref[0] > 1) bs_write_te(s, h.fref[0] - 1, h.ref_[0][0]);
            cavlc_mvd(h);
        } else if (h.partition == D_16x8) {
            bs_write_ue(s, 1);
            if (h.fref[0] > 1) {
                bs_write_te(s, h.fref[0] - 1, h.ref_[0][0]);
                bs_write_te(s, h.fref[0] - 1, h.ref_[0][2]);
            }
            cavlc_mvd(h); cavlc_mvd(h);
        } else if (h.partition == D_8x16) {
            bs_write_ue(s, 2);
            if (h.fref[0] > 1) {
                bs_write_te(s, h.fref[0] - 1, h.ref_[0][0]);
                bs_write_te(s, h.fref[0] - 1, h.ref_[0][1]);
            }
            cavlc_mvd(h); cavlc_mvd(h);
        }
    } else if (i_mb_type == P_8x8) {
        int b_sub_ref;
        if ((h.ref_[0][0] | h.ref_[0][1] | h.ref_[0][2] | h.ref_[0][3]) == 0) {
            bs_write_ue(s, 4); b_sub_ref = 0;
        } else { bs_write_ue(s, 3); b_sub_ref = 1; }
        if (h.analyse_psub8x8)
            for (int i = 0; i < 4; i++) bs_write_ue(s, subpartition_p_to_golomb[h.sub_partition[i]]);
        else bs_write(s, 4, 0xf);
        if (b_sub_ref)
            for (int i = 0; i < 4; i++) bs_write_te(s, h.fref[0] - 1, h.ref_[0][i]);
        for (int i = 0; i < 4; i++) cavlc_8x8_mvd(h, i);
    } else {
        cavlc_mb_header_i(h, i_mb_type, 5, chroma);
    }
}
static void cavlc_mb_header_b(Ref& h, int i_mb_type, int chroma) {
    bs_t* s = &h.bs;
    if (i_mb_type == B_8x8) {
        bs_write_ue(s, 22);
        for (int i = 0; i < 4; i++) bs_write_ue(s, subpartition_b_to_golomb[h.sub_partition[i]]);
        if (h.fref[0] > 1)
            for (int i = 0; i < 4; i++)
                if (x264_mb_partition_listX_table[0][h.sub_partition[i]])
                    bs_write_te(s, h.fref[0] - 1, h.ref_[0][i]);
        if (h.fref[1] > 1)
            for (int i = 0; i < 4; i++)
                if (x264_mb_partition_listX_table[1][h.sub_partition[i]])
                    bs_write_te(s, h.fref[1] - 1, h.ref_[1][i]);
        for (int i = 0; i < 4; i++)
            if (x264_mb_partition_listX_table[0][h.sub_partition[i]]) cavlc_mvd(h);
        for (int i = 0; i < 4; i++)
            if (x264_mb_partition_listX_table[1][h.sub_partition[i]]) cavlc_mvd(h);
    } else if (i_mb_type >= B_L0_L0 && i_mb_type <= 16) {
        const uint8_t (*b_list)[2] = x264_mb_type_list_table[i_mb_type];
        const int i_ref0_max = h.fref[0] - 1;
        const int i_ref1_max = h.fref[1] - 1;
        bs_write_ue(s, mb_type_b_to_golomb[h.partition - D_16x8][i_mb_type - B_L0_L0]);
        if (h.partition == D_16x16) {
            if (i_ref0_max && b_list[0][0]) bs_write_te(s, i_ref0_max, h.ref_[0][0]);
            if (i_ref1_max && b_list[1][0]) bs_write_te(s, i_ref1_max, h.ref_[1][0]);
            if (b_list[0][0]) cavlc_mvd(h);
            if (b_list[1][0]) cavlc_mvd(h);
        } else {
            if (i_ref0_max && b_list[0][0]) bs_write_te(s, i_ref0_max, h.ref_[0][0]);
            if (i_ref0_max && b_list[0][1]) bs_write_te(s, i_ref0_max, h.ref_[0][3]);
            if (i_ref1_max && b_list[1][0]) bs_write_te(s, i_ref1_max, h.ref_[1][0]);
            if (i_ref1_max && b_list[1][1]) bs_write_te(s, i_ref1_max, h.ref_[1][3]);
            if (h.partition == D_16x8) {
                if (b_list[0][0]) cavlc_mvd(h);
                if (b_list[0][1]) cavlc_mvd(h);
                if (b_list[1][0]) cavlc_mvd(h);
                if (b_list[1][1]) cavlc_mvd(h);
            } else {
                if (b_list[0][0]) cavlc_mvd(h);
                if (b_list[0][1]) cavlc_mvd(h);
                if (b_list[1][0]) cavlc_mvd(h);
                if (b_list[1][1]) cavlc_mvd(h);
            }
        }
    } else if (i_mb_type == B_DIRECT) {
        bs_write1(s, 1);
    } else {
        cavlc_mb_header_i(h, i_mb_type, 23, chroma);
    }
}
static void cavlc_qp_delta_ref(Ref& h) {
    bs_t* s = &h.bs;
    int i_dqp = h.qp - h.last_qp;
    if (h.mb_type == I_16x16 && !(h.cbp_luma | h.cbp_chroma) && !h.nnz_luma_dc
        && !h.nnz_chroma_dc[0] && !h.nnz_chroma_dc[1] && h.qp > h.last_qp) i_dqp = 0;
    if (i_dqp) {
        if (i_dqp < -(QP_MAX_SPEC + 1) / 2) i_dqp += QP_MAX_SPEC + 1;
        else if (i_dqp > QP_MAX_SPEC / 2) i_dqp -= QP_MAX_SPEC + 1;
    }
    bs_write_se(s, i_dqp);
}
// residual-category head of the x264_cavlc_block_residual macro (cavlc.c:200)
static int ref_rescat_head(Ref& h, int cat, int nz_code, int nnz, int vshift, int& nc_out) {
    int nC = cat == DCT_CHROMA_DC ? 5 - vshift : ct_index[nz_code];
    nc_out = nC;
    if (!nnz) bs_write_vlc(&h.bs, x264_coeff0_token[nC]);
    return nC;
}

// ---------- GPU fixture plumbing ----------
struct Case {
    int op; // 0 header, 1 cbp+tf+qp, 2 rescat, 3 full
    Ref ref;
    int chroma = 1, vshift = 1;
    int rescat_cat = 0, rescat_nz = 0, rescat_nnz = 0;
    struct RB { int cat, nz, nnz, shift; };
    std::vector<RB> blocks;
};
static std::vector<uint32_t> pack_in(const Case& c) {
    std::vector<uint32_t> in(256, 0);
    const Ref& h = c.ref;
    in[1] = h.slice_type; in[2] = h.mb_type; in[3] = h.partition;
    in[4] = h.fref[0]; in[5] = h.fref[1];
    in[6] = h.cbp_luma; in[7] = h.cbp_chroma; in[8] = c.chroma;
    in[9] = h.intra16_fix; in[10] = h.chroma_fix;
    in[11] = h.qp; in[12] = h.last_qp;
    in[13] = h.analyse_psub8x8; in[14] = h.tf8x8_allowed; in[15] = h.tf8x8_flag;
    in[16] = h.tf8x8_mode_pps; in[17] = c.vshift;
    in[18] = c.rescat_cat; in[19] = c.rescat_nz; in[20] = c.rescat_nnz;
    in[21] = h.nnz_luma_dc; in[22] = h.nnz_chroma_dc[0]; in[23] = h.nnz_chroma_dc[1];
    for (int i = 0; i < 4; i++) { in[24+i] = h.ref_[0][i]; in[28+i] = h.ref_[1][i]; in[32+i] = h.sub_partition[i]; }
    for (size_t i = 0; i < h.mvd.size() && i < 16; i++) {
        in[36 + i*2] = uint32_t(h.mvd[i].first); in[36 + i*2 + 1] = uint32_t(h.mvd[i].second);
    }
    for (int i = 0; i < 16; i++) { in[68+i] = h.intra_pred[i]; in[84+i] = h.intra_mode[i]; }
    in[100] = uint32_t(c.blocks.size());
    for (size_t i = 0; i < c.blocks.size(); i++) {
        in[101 + i*4 + 0] = c.blocks[i].cat; in[101 + i*4 + 1] = c.blocks[i].nz;
        in[101 + i*4 + 2] = c.blocks[i].nnz; in[101 + i*4 + 3] = c.blocks[i].shift;
    }
    return in;
}
static void run_ref(Case& c, std::vector<int>& exp_nc) {
    Ref& h = c.ref;
    if (c.op == 0 || c.op == 3) {
        if (h.slice_type == SLICE_TYPE_P) cavlc_mb_header_p(h, h.mb_type, c.chroma);
        else if (h.slice_type == SLICE_TYPE_B) cavlc_mb_header_b(h, h.mb_type, c.chroma);
        else cavlc_mb_header_i(h, h.mb_type, 0, c.chroma);
    }
    if (c.op == 1 || c.op == 3) {
        if (h.mb_type != I_16x16)
            bs_write_ue(&h.bs, cbp_to_golomb[c.chroma][IS_INTRA(h.mb_type)][(h.cbp_chroma << 4) | h.cbp_luma]);
        if (h.tf8x8_allowed && h.cbp_luma) bs_write1(&h.bs, h.tf8x8_flag);
        if (h.mb_type == I_16x16 || (h.cbp_luma | h.cbp_chroma)) cavlc_qp_delta_ref(h);
    }
    if (c.op == 2) { int nc; ref_rescat_head(h, c.rescat_cat, c.rescat_nz, c.rescat_nnz, c.vshift, nc); exp_nc = {nc}; }
    if (c.op == 3) for (auto& b : c.blocks) { int nc; ref_rescat_head(h, b.cat, b.nz, b.nnz, b.shift, nc); exp_nc.push_back(nc); }
}
static int check_case(byteexact::Gpu& gpu, const char* spv, Case& c, const char* tag, int idx) {
    std::vector<int> exp_nc;
    run_ref(c, exp_nc);
    auto in = pack_in(c);
    std::vector<std::vector<uint32_t>> bufs{in, std::vector<uint32_t>(2048, 0)};
    gpu.run(spv, bufs, {uint32_t(c.op)}, 1);
    auto& out = bufs[1];
    bool ok = true;
    if ((int)out[0] != c.ref.bs.bitpos) ok = false;
    if (out[63] != c.ref.mvd_cursor) ok = false;
    size_t nw = (size_t(c.ref.bs.bitpos) + 31) / 32;
    for (size_t i = 0; i < nw; i++) if (out[1+i] != (i < c.ref.bs.words.size() ? c.ref.bs.words[i] : 0u)) ok = false;
    if (c.op == 2 || c.op == 3) {
        if ((int)out[1023] != (int)exp_nc.size()) ok = false;
        for (size_t i = 0; i < exp_nc.size(); i++) if ((int)out[1024+i] != exp_nc[i]) ok = false;
    }
    if (!ok) {
        ++g_fail;
        std::printf("FAIL %s #%d op=%d slice=%d mb=%d part=%d bits gpu=%u ref=%d mvd gpu=%u ref=%zu\n",
                    tag, idx, c.op, c.ref.slice_type, c.ref.mb_type, c.ref.partition,
                    out[0], c.ref.bs.bitpos, out[63], c.ref.mvd_cursor);
    }
    return ok ? 1 : 0;
}
static Ref base_ref() {
    Ref h{}; h.slice_type = SLICE_TYPE_P; h.mb_type = P_L0; h.partition = D_16x16;
    h.fref[0] = h.fref[1] = 1; h.qp = h.last_qp = 26;
    for (int i = 0; i < 16; i++) { h.intra_pred[i] = 0; h.intra_mode[i] = 0; }
    return h;
}
static void fill_mvd(Ref& h, std::mt19937& rng, int n, int lo = -300, int hi = 300) {
    std::uniform_int_distribution<int> d(lo, hi);
    h.mvd.clear();
    for (int i = 0; i < n; i++) h.mvd.push_back({d(rng), d(rng)});
}

int main(int argc, char** argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: cavlc_parity <syntax.spv> <packet.spv>\n"); return 2; }
    byteexact::Gpu gpu;
    std::mt19937 rng(0xca71c);
    int passed = 0, total = 0; int idx = 0;
    const int parts3[3] = {D_16x16, D_16x8, D_8x16};
    const int btypes3[3] = {B_L0_L0, B_L1_L1, B_BI_BI};
    const int itypes3[3] = {I_4x4, I_8x8, I_16x16};
    const int cats6[6] = {0,1,2,3,4,5};
    auto run = [&](Case& c, const char* tag) { total++; passed += check_case(gpu, argv[1], c, tag, idx++); };

    // P_L0 all partitions x fref{1,2,3,16}
    for (int part : {D_16x16, D_16x8, D_8x16}) for (int fr : {1,2,3,16}) for (int rep = 0; rep < 4; rep++) {
        Case c; c.op = 0; c.ref = base_ref(); c.ref.partition = part; c.ref.fref[0] = fr;
        std::uniform_int_distribution<int> rd(0, fr - 1);
        for (int i = 0; i < 4; i++) c.ref.ref_[0][i] = rd(rng);
        fill_mvd(c.ref, rng, 2); run(c, "P_L0");
    }
    // P_8x8: uniform subpartitions, uniform+random combos, psub on/off, ref patterns
    for (int sp = 0; sp < 4; sp++) for (int psub = 0; psub < 2; psub++) for (int fr : {1,2,4}) for (int rp = 0; rp < 3; rp++) {
        Case c; c.op = 0; c.ref = base_ref(); c.ref.mb_type = P_8x8; c.ref.partition = D_8x8;
        c.ref.analyse_psub8x8 = psub; c.ref.fref[0] = fr;
        for (int i = 0; i < 4; i++) c.ref.sub_partition[i] = sp;
        if (rp == 1) c.ref.ref_[0][2] = fr > 1 ? 1 : 0;
        if (rp == 2) for (int i = 0; i < 4; i++) c.ref.ref_[0][i] = fr > 1 ? (i % (fr)) : 0;
        // mvd consumption: 8x8:1, 8x4/4x8:2, 4x4:4 per sub
        int need = sp == 3 ? 1 : sp == 0 ? 4 : 2;
        fill_mvd(c.ref, rng, 4 * need); run(c, "P_8x8u");
    }
    for (int t = 0; t < 48; t++) {
        Case c; c.op = 0; c.ref = base_ref(); c.ref.mb_type = P_8x8; c.ref.partition = D_8x8;
        c.ref.analyse_psub8x8 = t & 1; c.ref.fref[0] = 1 + (t % 5);
        int need = 0;
        for (int i = 0; i < 4; i++) {
            c.ref.sub_partition[i] = int(rng() % 4);
            need += c.ref.sub_partition[i] == 3 ? 1 : c.ref.sub_partition[i] == 0 ? 4 : 2;
            c.ref.ref_[0][i] = c.ref.fref[0] > 1 ? int(rng() % c.ref.fref[0]) : 0;
        }
        fill_mvd(c.ref, rng, need); run(c, "P_8x8r");
    }
    // B_L0..BI (8..16) all partitions (valid golomb cells) x fref pairs
    const int frefpairs[][2] = {{1,1},{2,2},{3,5},{16,16},{1,4},{4,1}};
    for (int mb = B_L0_L0; mb <= 16; mb++) for (int part : {D_16x8, D_8x16, D_16x16}) {
        // D_16x16 row of mb_type_b_to_golomb has -1 for most B types: C writes ue(255); include only valid cells
        if (part == D_16x16 && !((mb - B_L0_L0) == 0 || (mb - B_L0_L0) == 4 || (mb - B_L0_L0) == 8)) continue;
        for (auto& fp : frefpairs) {
            Case c; c.op = 0; c.ref = base_ref(); c.ref.slice_type = SLICE_TYPE_B; c.ref.mb_type = mb; c.ref.partition = part;
            c.ref.fref[0] = fp[0]; c.ref.fref[1] = fp[1];
            for (int i = 0; i < 4; i++) {
                c.ref.ref_[0][i] = fp[0] > 1 ? int(rng() % fp[0]) : 0;
                c.ref.ref_[1][i] = fp[1] > 1 ? int(rng() % fp[1]) : 0;
            }
            fill_mvd(c.ref, rng, 4); run(c, "Bdirect2");
        }
    }
    // B_8x8: every subpartition value uniform + random combos
    for (int sp = 0; sp < 13; sp++) for (auto& fp : frefpairs) {
        Case c; c.op = 0; c.ref = base_ref(); c.ref.slice_type = SLICE_TYPE_B; c.ref.mb_type = B_8x8; c.ref.partition = D_8x8;
        c.ref.fref[0] = fp[0]; c.ref.fref[1] = fp[1];
        for (int i = 0; i < 4; i++) { c.ref.sub_partition[i] = sp;
            c.ref.ref_[0][i] = fp[0] > 1 ? int(rng() % fp[0]) : 0;
            c.ref.ref_[1][i] = fp[1] > 1 ? int(rng() % fp[1]) : 0; }
        fill_mvd(c.ref, rng, 8); run(c, "B_8x8u");
    }
    for (int t = 0; t < 40; t++) {
        Case c; c.op = 0; c.ref = base_ref(); c.ref.slice_type = SLICE_TYPE_B; c.ref.mb_type = B_8x8; c.ref.partition = D_8x8;
        c.ref.fref[0] = 1 + int(rng() % 6); c.ref.fref[1] = 1 + int(rng() % 6);
        for (int i = 0; i < 4; i++) { c.ref.sub_partition[i] = int(rng() % 13);
            c.ref.ref_[0][i] = c.ref.fref[0] > 1 ? int(rng() % c.ref.fref[0]) : 0;
            c.ref.ref_[1][i] = c.ref.fref[1] > 1 ? int(rng() % c.ref.fref[1]) : 0; }
        fill_mvd(c.ref, rng, 8); run(c, "B_8x8r");
    }
    // B_DIRECT
    for (int chr = 0; chr < 2; chr++) { Case c; c.op = 0; c.chroma = chr; c.ref = base_ref();
        c.ref.slice_type = SLICE_TYPE_B; c.ref.mb_type = B_DIRECT; run(c, "B_DIRECT"); }
    // Intra headers via I/P/B slices (offsets 0/5/23), I_16x16 formula, I_4x4/I_8x8 prev-mode bits
    for (int slice : {SLICE_TYPE_I, SLICE_TYPE_P, SLICE_TYPE_B})
     for (int mb : {I_16x16, I_4x4, I_8x8}) for (int chr = 0; chr < 2; chr++) for (int rep = 0; rep < 3; rep++) {
        Case c; c.op = 0; c.chroma = chr; c.ref = base_ref();
        c.ref.slice_type = slice; c.ref.mb_type = mb;
        c.ref.intra16_fix = int(rng() % 3); c.ref.chroma_fix = int(rng() % 3);
        c.ref.cbp_luma = int(rng() % 16); c.ref.cbp_chroma = int(rng() % 3);
        c.ref.tf8x8_mode_pps = rep == 1; c.ref.tf8x8_flag = rep == 2;
        for (int i = 0; i < 16; i++) { c.ref.intra_mode[i] = int(rng() % 9);
            c.ref.intra_pred[i] = (rng() % 2) ? c.ref.intra_mode[i] : int(rng() % 9); }
        run(c, "intra-hdr");
    }
    // MVD extremes (se coding) via P_L0_16x16
    const int ext[] = {0,1,-1,2,-2,3,-3,7,-8,15,-16,31,-32,63,-64,127,-128,255,-256,
                       1000,-1000,4095,-4096,32767,-32767,32000,-32000};
    // |mvd|>=32768 excluded: upstream bs_write_se indexes x264_ue_size_tab[tmp>>8]
    // with tmp>>8>=256 (out of bounds, UB). GLSL ue() is mathematically correct there.
    for (int v : ext) {
        Case c; c.op = 0; c.ref = base_ref(); c.ref.mvd = {{v, -v}};
        run(c, "mvd-ext");
        Case c2; c2.op = 0; c2.ref = base_ref(); c2.ref.fref[0] = 2; c2.ref.ref_[0][0] = (v & 1) ? 1 : 0;
        c2.ref.mvd = {{-v, v}}; run(c2, "mvd-ext2");
    }
    // CBP x chroma x intra x tf-flag (op1), qp included fixed equal
    for (int chr = 0; chr < 2; chr++) for (int intr = 0; intr < 2; intr++)
     for (int cc = 0; cc < 3; cc++) for (int cl = 0; cl < 16; cl++) for (int tf = 0; tf < 2; tf++) {
        if (tf && cl == 0) continue; // tf flag written only when cbp_luma (allowed=1 here) -- still covered by cl>0
        Case c; c.op = 1; c.chroma = chr; c.ref = base_ref();
        c.ref.mb_type = intr ? I_4x4 : P_L0;
        c.ref.cbp_chroma = cc; c.ref.cbp_luma = cl;
        c.ref.tf8x8_allowed = 1; c.ref.tf8x8_flag = tf;
        run(c, "cbp");
    }
    // I_16x16: cbp skipped; qp_delta special-case grid
    for (int t = 0; t < 16; t++) {
        Case c; c.op = 1; c.ref = base_ref(); c.ref.mb_type = I_16x16;
        c.ref.cbp_luma = (t & 1) ? 3 : 0; c.ref.cbp_chroma = (t & 2) ? 1 : 0;
        c.ref.nnz_luma_dc = (t & 4) ? 1 : 0; c.ref.nnz_chroma_dc[0] = (t & 8) ? 1 : 0;
        c.ref.qp = 40; c.ref.last_qp = 20;
        run(c, "qp16empty");
    }
    // qp_delta: all dqp -51..51 (last=25 & 51), wrap thresholds
    for (int last : {25, 51, 0}) for (int d = -51; d <= 51; d += (last == 25 ? 1 : 7)) {
        int qp = last + d; if (qp < 0 || qp > 51) continue;
        Case c; c.op = 1; c.ref = base_ref(); c.ref.mb_type = P_L0;
        c.ref.cbp_luma = 1; c.ref.qp = qp; c.ref.last_qp = last;
        run(c, "qpd");
    }
    // RESCAT: all nz_code for non-DC cats, chroma-DC shifts, empty & non-empty
    for (int cat : {DCT_LUMA_DC, DCT_LUMA_AC, DCT_LUMA_4x4, DCT_CHROMA_AC, DCT_LUMA_8x8})
     for (int nz = 0; nz <= 16; nz++) {
        Case c; c.op = 2; c.ref = base_ref(); c.rescat_cat = cat; c.rescat_nz = nz; c.rescat_nnz = 0;
        run(c, "rescat0");
        if (nz == 0 || nz == 1 || nz == 2 || nz == 4 || nz == 8 || nz == 16) {
            Case c2; c2.op = 2; c2.ref = base_ref(); c2.rescat_cat = cat; c2.rescat_nz = nz; c2.rescat_nnz = 7;
            run(c2, "rescatN");
        }
    }
    for (int sh = 0; sh < 2; sh++) for (int nn = 0; nn < 2; nn++) {
        Case c; c.op = 2; c.ref = base_ref(); c.vshift = sh; c.rescat_cat = DCT_CHROMA_DC;
        c.rescat_nz = 3; c.rescat_nnz = nn ? 4 : 0; run(c, "rescatDC");
    }
    // FULL (op3): random inter MBs with empty-residual sequences (header+cbp+tf+qp+coeff0 tokens)
    for (int t = 0; t < 220; t++) {
        Case c; c.op = 3; c.chroma = int(rng() % 2); c.vshift = int(rng() % 2);
        c.ref = base_ref();
        int kind = int(rng() % 5);
        c.ref.slice_type = kind < 2 ? SLICE_TYPE_P : SLICE_TYPE_B;
        if (kind == 0) { // P_L0
            c.ref.mb_type = P_L0;
            c.ref.partition = D_16x16 + int(rng() % 3) - 0; if (c.ref.partition > D_16x16) c.ref.partition = D_16x16;
            c.ref.partition = parts3[rng() % 3];
            c.ref.fref[0] = 1 + int(rng() % 6);
            for (int i = 0; i < 4; i++) c.ref.ref_[0][i] = c.ref.fref[0] > 1 ? int(rng() % c.ref.fref[0]) : 0;
            fill_mvd(c.ref, rng, 4);
        } else if (kind == 1) { // P_8x8
            c.ref.mb_type = P_8x8; c.ref.partition = D_8x8; c.ref.analyse_psub8x8 = int(rng() % 2);
            c.ref.fref[0] = 1 + int(rng() % 6); int need = 0;
            for (int i = 0; i < 4; i++) { c.ref.sub_partition[i] = int(rng() % 4);
                need += c.ref.sub_partition[i] == 3 ? 1 : c.ref.sub_partition[i] == 0 ? 4 : 2;
                c.ref.ref_[0][i] = c.ref.fref[0] > 1 ? int(rng() % c.ref.fref[0]) : 0; }
            fill_mvd(c.ref, rng, need);
        } else if (kind == 2) { // B types
            c.ref.mb_type = B_L0_L0 + int(rng() % 10); // 8..17 (17=B_8x8 ok)
            if (c.ref.mb_type == B_8x8) { c.ref.partition = D_8x8;
                for (int i = 0; i < 4; i++) c.ref.sub_partition[i] = int(rng() % 13);
            } else { c.ref.partition = parts3[rng() % 3];
                if (c.ref.partition == D_16x16) c.ref.mb_type = btypes3[rng() % 3]; }
            c.ref.fref[0] = 1 + int(rng() % 6); c.ref.fref[1] = 1 + int(rng() % 6);
            for (int i = 0; i < 4; i++) {
                c.ref.ref_[0][i] = c.ref.fref[0] > 1 ? int(rng() % c.ref.fref[0]) : 0;
                c.ref.ref_[1][i] = c.ref.fref[1] > 1 ? int(rng() % c.ref.fref[1]) : 0; }
            fill_mvd(c.ref, rng, 8);
        } else if (kind == 3) { // B_8x8
            c.ref.mb_type = B_8x8; c.ref.partition = D_8x8;
            c.ref.fref[0] = 1 + int(rng() % 6); c.ref.fref[1] = 1 + int(rng() % 6);
            for (int i = 0; i < 4; i++) { c.ref.sub_partition[i] = int(rng() % 13);
                c.ref.ref_[0][i] = c.ref.fref[0] > 1 ? int(rng() % c.ref.fref[0]) : 0;
                c.ref.ref_[1][i] = c.ref.fref[1] > 1 ? int(rng() % c.ref.fref[1]) : 0; }
            fill_mvd(c.ref, rng, 8);
        } else { // intra in P/B slice
            c.ref.mb_type = itypes3[rng() % 3];
            c.ref.intra16_fix = int(rng() % 3); c.ref.chroma_fix = int(rng() % 3);
            c.ref.tf8x8_mode_pps = int(rng() % 2); c.ref.tf8x8_flag = int(rng() % 2);
            for (int i = 0; i < 16; i++) { c.ref.intra_mode[i] = int(rng() % 9);
                c.ref.intra_pred[i] = (rng() % 2) ? c.ref.intra_mode[i] : int(rng() % 9); }
        }
        c.ref.cbp_luma = int(rng() % 16); c.ref.cbp_chroma = int(rng() % 3);
        c.ref.tf8x8_allowed = int(rng() % 2); c.ref.tf8x8_flag = int(rng() % 2);
        c.ref.qp = int(rng() % 52); c.ref.last_qp = int(rng() % 52);
        c.ref.nnz_luma_dc = int(rng() % 2); c.ref.nnz_chroma_dc[0] = int(rng() % 2); c.ref.nnz_chroma_dc[1] = int(rng() % 2);
        int nb = int(rng() % 7);
        for (int i = 0; i < nb; i++)
            c.blocks.push_back({cats6[rng() % 6], int(rng() % 17), 0, int(rng() % 2)});
        run(c, "full");
    }
    // ---------- cavlc_packet.comp: RBSP emulation prevention ----------
    int pkt_pass = 0, pkt_total = 0;
    auto run_packet = [&](const std::vector<uint8_t>& rbsp, uint32_t idr) {
        pkt_total++;
        constexpr uint32_t START = 16, SCRATCH = 1024;
        std::vector<uint32_t> arena(4096, 0), packet(1024, 0);
        // leading-zero bytes beyond packet are cleared by pass0 within its limits; zero-init here
        arena[13] = idr; arena[14] = START; arena[15] = SCRATCH;
        arena[START] = uint32_t(rbsp.size() * 8);
        for (size_t i = 0; i < rbsp.size(); i++)
            arena[START + 1 + i / 4] |= uint32_t(rbsp[i]) << (24 - 8 * (i & 3));
        std::vector<std::vector<uint32_t>> bufs{arena, std::vector<uint32_t>(1), std::vector<uint32_t>(1),
                                                std::vector<uint32_t>(1), packet};
        uint32_t bytes = uint32_t(rbsp.size());
        uint32_t chunks = bytes ? (bytes + 63) / 64 : 1;
        uint32_t groups = (chunks + 63) / 64; if (!groups) groups = 1;
        gpu.run(argv[2], bufs, {0u}, groups);
        gpu.run(argv[2], bufs, {1u}, 1);
        gpu.run(argv[2], bufs, {2u}, groups);
        // expected via verbatim nal_escape_c
        std::vector<uint8_t> esc(rbsp.size() + rbsp.size() / 2 + 4, 0);
        uint8_t* endp = nal_escape_c(esc.data(), const_cast<uint8_t*>(rbsp.data()),
                                     const_cast<uint8_t*>(rbsp.data()) + rbsp.size());
        size_t elen = size_t(endp - esc.data());
        std::vector<uint32_t> exp(1024, 0);
        if (rbsp.empty()) { // shader: bits==0 -> packet[0]=0, everything else untouched (zero)
            bool ok = bufs[4] == exp;
            if (!ok) ++g_fail; else pkt_pass++;
            return;
        }
        exp[0] = uint32_t(4 + elen);
        exp[1] = idr ? 0x65010000u : 0x61010000u;
        for (size_t i = 0; i < elen; i++) exp[2 + i / 4] |= uint32_t(esc[i]) << (8 * (i & 3));
        // regions pass0 may not clear beyond elen keep exp zeros if shader cleared; compare full buffer
        bool ok = bufs[4] == exp;
        if (!ok) {
            ++g_fail;
            std::printf("FAIL packet len=%zu idr=%u gpu0=%u exp0=%u\n", rbsp.size(), idr, bufs[4][0], exp[0]);
            for (size_t i = 0; i < exp.size(); i++) if (bufs[4][i] != exp[i]) {
                std::printf("  word %zu gpu=%08x exp=%08x\n", i, bufs[4][i], exp[i]); break; }
        } else pkt_pass++;
    };
    run_packet({}, 0); run_packet({}, 1);
    run_packet({0}, 0); run_packet({0,0,0,0}, 1); run_packet({0,0,1,2,3,0,0,0,3,0,0,4,255}, 0);
    for (size_t len : {63,64,65,127,128,129,200}) {
        std::vector<uint8_t> z(len, 0); run_packet(z, len & 1);
        std::vector<uint8_t> p(len); for (size_t i = 0; i < len; i++) p[i] = uint8_t(i % 5);
        run_packet(p, 0);
        std::vector<uint8_t> r(len); for (auto& b : r) b = uint8_t(rng() % 5);
        run_packet(r, 1);
        std::vector<uint8_t> f(len); for (auto& b : f) b = uint8_t(rng());
        run_packet(f, 0);
    }
    for (int t = 0; t < 24; t++) {
        size_t len = rng() % 190;
        std::vector<uint8_t> r(len);
        for (auto& b : r) b = uint8_t(rng() % (t % 3 == 0 ? 256 : 5));
        run_packet(r, rng() & 1);
    }

    std::printf("cavlc_syntax: %d/%d passed | cavlc_packet: %d/%d passed | total %d/%d\n",
                passed, total, pkt_pass, pkt_total, passed + pkt_pass, total + pkt_total);
    return (g_fail || passed != total || pkt_pass != pkt_total) ? 1 : 0;
}
