#pragma once

// CPU-only, byte-exact syntax bit-cost reference for the vendored x264
// core-164 snapshot.  This is an adapter around the entropy writers, not a
// replacement for x264's pixel encoding, motion prediction, deblocking, or SSD
// calculation.  Those inputs are supplied explicitly in MbState.

#include <array>
#include <cstdint>
#include <vector>

#include "x264_tables.hpp"

namespace x264_rd {

// Values are the vendored common/base.h and common/macroblock.h enumerations.
enum SliceType : int { SLICE_TYPE_P = 0, SLICE_TYPE_B = 1, SLICE_TYPE_I = 2 };
enum ChromaFormat : int {
    CHROMA_400 = 0,
    CHROMA_420 = 1,
    CHROMA_422 = 2,
    CHROMA_444 = 3
};
enum MbType : int {
    I_4x4 = 0,
    I_8x8 = 1,
    I_16x16 = 2,
    I_PCM = 3,
    P_L0 = 4,
    P_8x8 = 5,
    P_SKIP = 6,
    B_DIRECT = 7,
    B_L0_L0 = 8,
    B_L0_L1 = 9,
    B_L0_BI = 10,
    B_L1_L0 = 11,
    B_L1_L1 = 12,
    B_L1_BI = 13,
    B_BI_L0 = 14,
    B_BI_L1 = 15,
    B_BI_BI = 16,
    B_8x8 = 17,
    B_SKIP = 18
};
enum Partition : int {
    D_L0_4x4 = 0,
    D_L0_8x4 = 1,
    D_L0_4x8 = 2,
    D_L0_8x8 = 3,
    D_L1_4x4 = 4,
    D_L1_8x4 = 5,
    D_L1_4x8 = 6,
    D_L1_8x8 = 7,
    D_BI_4x4 = 8,
    D_BI_8x4 = 9,
    D_BI_4x8 = 10,
    D_BI_8x8 = 11,
    D_DIRECT_8x8 = 12,
    D_8x8 = 13,
    D_16x8 = 14,
    D_8x16 = 15,
    D_16x16 = 16
};
enum PixelSize : int {
    PIXEL_16x16 = 0,
    PIXEL_16x8 = 1,
    PIXEL_8x16 = 2,
    PIXEL_8x8 = 3,
    PIXEL_8x4 = 4,
    PIXEL_4x8 = 5,
    PIXEL_4x4 = 6
};
enum DctCategory : int {
    DCT_LUMA_DC = 0,
    DCT_LUMA_AC = 1,
    DCT_LUMA_4x4 = 2,
    DCT_CHROMA_DC = 3,
    DCT_CHROMA_AC = 4,
    DCT_LUMA_8x8 = 5,
    DCT_CHROMAU_DC = 6,
    DCT_CHROMAU_AC = 7,
    DCT_CHROMAU_4x4 = 8,
    DCT_CHROMAU_8x8 = 9,
    DCT_CHROMAV_DC = 10,
    DCT_CHROMAV_AC = 11,
    DCT_CHROMAV_4x4 = 12,
    DCT_CHROMAV_8x8 = 13
};

constexpr int MB_LEFT = 0x01;
constexpr int MB_TOP = 0x02;
constexpr int LUMA_DC = 48;
constexpr int CHROMA_DC = 49;
constexpr int QP_MAX_SPEC = 51; // 8-bit, 4:2:0 core-164 configuration
constexpr int COST_MAX = 1 << 28;
constexpr int PROFILE_HIGH = 100;
constexpr int LEVEL_TABLE_SIZE = 128;

// Cache arrays use the same signed scan8 neighbourhood as x264.  The offset
// makes negative left/top indices representable without pointer arithmetic.
constexpr int CACHE_OFFSET = 64;
constexpr int CACHE_SIZE = 256;
constexpr int SCAN8_SIZE = 51;

inline int cache_index(int scan8_index) { return scan8_index + CACHE_OFFSET; }
inline int scan8(int block_index) { return x264_rd_tables::scan8[block_index]; }

struct MbState {
    int slice_type = SLICE_TYPE_I;
    int mb_type = I_16x16;
    int partition = D_16x16;
    std::array<int, 4> sub_partition{{D_L0_8x8, D_L0_8x8, D_L0_8x8, D_L0_8x8}};

    std::array<int, 2> fref{{1, 1}};
    std::array<std::array<int, CACHE_SIZE>, 2> ref{};
    std::array<std::array<int, CACHE_SIZE>, 2> skip{};

    // mvd is already motion-vector-minus-predictor, exactly what the CAVLC
    // writer and the CABAC component coder consume.  The separate byte cache
    // models x264_macroblock_cache_mvd side effects used by CABAC contexts.
    std::array<std::array<std::array<int, 2>, 16>, 2> mvd{};
    std::array<std::array<std::uint8_t, CACHE_SIZE * 2>, 2> mvd_cache{};

    std::array<int, CACHE_SIZE> nnz{};
    std::array<int, CACHE_SIZE> intra4x4_cache{};
    // Predicted and actual intra4x4 modes are fixed-mode numbers (0..8), not
    // the raw cache encoding.  Supplying the predictor avoids pulling the MV /
    // intra prediction units into this entropy-only test.
    std::array<int, 16> intra4x4_pred{};
    std::array<int, 16> intra4x4_mode{};
    int intra16x16_pred_mode = 2; // raw x264 mode, before *_fix table
    int chroma_pred_mode = 0;     // raw x264 mode, before *_fix table
    int chroma_pred_left = 0;     // fixed mode stored in the neighbour cache
    int chroma_pred_top = 0;

    int neighbour_flags = 0;
    int left_mb_type = I_4x4;
    int top_mb_type = I_4x4;
    std::array<bool, 2> left_transform_8x8{{false, false}};
    bool top_transform_8x8 = false;
    int cbp_luma = 0;
    int cbp_chroma = 0;
    int cbp = 0; // packed h->mb.cbp[mb_xy], used by CABAC QP-delta suppression
    int cbp_left = -1;
    int cbp_top = -1;

    int qp = 26;
    int last_qp = 26;
    int last_dqp = 0;
    int prev_mb_type = I_4x4;
    int prev_cbp = 0;

    bool transform_8x8 = false;
    bool pps_transform_8x8_mode = false;
    bool analyse_inter_psub8x8 = true;
    int neighbour_transform_size = 0;
    int neighbour_skip = 0;

    int chroma_format = CHROMA_420;
    int profile_idc = PROFILE_HIGH;

    // Coefficient storage follows encoder/macroblock.h.  For 4:2:0/4:2:2,
    // chroma AC blocks use luma4[0][16..47], as in the C writer's +1 path.
    std::array<std::array<std::array<std::int32_t, 16>, 48>, 3> luma4{};
    std::array<std::array<std::array<std::int32_t, 64>, 4>, 3> luma8{};
    std::array<std::array<std::int32_t, 16>, 3> luma16_dc{};
    std::array<std::array<std::int32_t, 8>, 2> chroma_dc{};

    int plane_count() const { return chroma_format == CHROMA_444 ? 3 : 1; }
    bool has_chroma() const { return chroma_format == CHROMA_420 || chroma_format == CHROMA_422; }
    int chroma_v_shift() const { return chroma_format == CHROMA_420 ? 1 : 0; }
    int chroma_h_shift() const {
        return chroma_format == CHROMA_420 || chroma_format == CHROMA_422 ? 1 : 0;
    }
};

struct CabacState {
    // x264 uses a signed int here.  int64_t keeps the same arithmetic for all
    // reachable macroblock costs while making overflow diagnostics possible.
    std::int64_t f8_bits_encoded = 0;
    std::array<std::uint8_t, 1024> state{};

    // Port of x264_cabac_context_init for the 8-bit 460/1024-context modes.
    // model is 0..2 for P/B; I slices ignore it.
    void init_context(int slice_type, int qp, int model, bool chroma444 = false);
};

struct CavlcResult {
    int bits = 0;
    // When emit_bitstream is true, bytes contains the actual MSB-first RBSP
    // bits (without NAL escaping) and bit_length is the exact unaligned length.
    std::vector<std::uint8_t> bytes;
    int bit_length = 0;
    // Synthetic RD-only overflow penalty from RDO_SKIP_BS.  It is included in
    // bits but is not part of bit_length or bytes.
    int overflow_penalty = 0;
};

// Port of the RDO_SKIP_BS macroblock_size_cavlc path.  The input cache and
// coefficients are consumed in C order; nnz entries are updated just as in the
// CAVLC residual writer.  emit_bitstream is a test oracle aid, not a NAL writer.
CavlcResult macroblock_size_cavlc(MbState& mb, bool emit_bitstream = false);

// Port of the RDO_SKIP_BS macroblock_size_cabac path.  cabac is passed by
// value to model COPY_CABAC: the caller's state is not modified by this function.
CabacState macroblock_size_cabac(MbState& mb, CabacState cabac);

struct RdCostResult {
    int cost = 0;
    int bits = 0;             // CAVLC integer bits, or zero for CABAC
    std::int64_t f8_bits = 0; // CABAC fixed-point bits, or zero for CAVLC
    std::int64_t bit_cost = 0; // lambda-scaled and rounded RD bit contribution
    CabacState cabac;         // resulting temporary state for CABAC
};

// rd_cost_mb's entropy/rounding/clamping layer with SSD supplied by the caller.
// It deliberately does not claim to perform x264_macroblock_encode, deblock,
// or ssd_mb.  Skip uses the exact rd_cost_mb one-lambda rounding branch.
RdCostResult rd_cost_mb_from_ssd(
    MbState& mb,
    CabacState cabac,
    int lambda2,
    std::int64_t ssd,
    bool use_cabac);

int lambda2_for_qp(int qp);

// The following size-only partition helpers are included because they are the
// other entry points called by rdo.c.  They share the same syntax/residual
// engines and are useful for testing sub-MB RD decisions without pixels.
int partition_size_cavlc(MbState& mb, int i8, int pixel);
int subpartition_size_cavlc(MbState& mb, int i4, int pixel);
int partition_i8x8_size_cavlc(MbState& mb, int i8, int mode);
int partition_i4x4_size_cavlc(MbState& mb, int i4, int mode);
int chroma_size_cavlc(MbState& mb);

CabacState partition_size_cabac(MbState& mb, CabacState cabac, int i8, int pixel);
CabacState subpartition_size_cabac(MbState& mb, CabacState cabac, int i4, int pixel);
CabacState partition_i8x8_size_cabac(MbState& mb, CabacState cabac, int i8, int mode);
CabacState partition_i4x4_size_cabac(MbState& mb, CabacState cabac, int i4, int mode);
CabacState chroma_size_cabac(MbState& mb, CabacState cabac);

// Golomb helpers are public so callers can cross-check the table-driven code
// without bringing in x264's bitstream implementation.
int bs_size_ue(unsigned int value);
int bs_size_ue_big(unsigned int value);
int bs_size_se(int value);
int bs_size_te(int x, int value);

} // namespace x264_rd
