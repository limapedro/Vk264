#include "rd_cost.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace x264_rd {
namespace {

using x264_rd_tables::Vlc;

constexpr int cbp_to_golomb[2][2][48] = {
    {
        { 0, 1, 2, 5, 3, 6, 14, 10, 4, 15, 7, 11, 8, 12, 13, 9 },
        { 1, 10, 11, 6, 12, 7, 14, 2, 13, 15, 8, 3, 9, 4, 5, 0 }
    },
    {
        { 0, 2, 3, 7, 4, 8, 17, 13, 5, 18, 9, 14, 10, 15, 16, 11,
          1, 32, 33, 36, 34, 37, 44, 40, 35, 45, 38, 41, 39, 42, 43, 19,
          6, 24, 25, 20, 26, 21, 46, 28, 27, 47, 22, 29, 23, 30, 31, 12 },
        { 3, 29, 30, 17, 31, 18, 37, 8, 32, 38, 19, 9, 20, 10, 11, 2,
          16, 33, 34, 21, 35, 22, 39, 4, 36, 40, 23, 5, 24, 6, 7, 1,
          41, 42, 43, 25, 44, 26, 46, 12, 45, 47, 27, 13, 28, 14, 15, 0 }
    }
};

constexpr int mb_type_b_to_golomb[3][9] = {
    { 4, 8, 12, 10, 6, 14, 16, 18, 20 },
    { 5, 9, 13, 11, 7, 15, 17, 19, 21 },
    { 1, -1, -1, -1, 2, -1, -1, -1, 3 }
};
constexpr int subpartition_p_to_golomb[4] = { 3, 1, 2, 0 };
constexpr int subpartition_b_to_golomb[13] = { 10, 4, 5, 1, 11, 6, 7, 2, 12, 8, 9, 3, 0 };

constexpr int mb_type_list[19][2][2] = {
    {{0,0},{0,0}}, {{0,0},{0,0}}, {{0,0},{0,0}}, {{0,0},{0,0}},
    {{1,1},{0,0}}, {{0,0},{0,0}}, {{1,1},{0,0}}, {{0,0},{0,0}},
    {{1,1},{0,0}}, {{1,0},{0,1}}, {{1,1},{0,1}}, {{0,1},{1,0}},
    {{0,0},{1,1}}, {{0,1},{1,1}}, {{1,1},{1,0}}, {{1,0},{1,1}},
    {{1,1},{1,1}}, {{0,0},{0,0}}, {{0,0},{0,0}}
};
constexpr int partition_listx[2][17] = {
    {1,1,1,1, 0,0,0,0, 1,1,1,1, 0, 0,0,0,0},
    {0,0,0,0, 1,1,1,1, 1,1,1,1, 0, 0,0,0,0}
};
constexpr int transform_allowed[19] = {0,0,0,0,1,2,0,1,1,1,1,1,1,1,1,1,1,1,0};
constexpr int ctx_cat_plane[6][3] = {
    {DCT_LUMA_DC, DCT_CHROMAU_DC, DCT_CHROMAV_DC},
    {DCT_LUMA_AC, DCT_CHROMAU_AC, DCT_CHROMAV_AC},
    {DCT_LUMA_4x4, DCT_CHROMAU_4x4, DCT_CHROMAV_4x4},
    {0,0,0}, {0,0,0},
    {DCT_LUMA_8x8, DCT_CHROMAU_8x8, DCT_CHROMAV_8x8}
};
constexpr int ct_index[17] = {0,0,1,1,2,2,2,2,3,3,3,3,3,3,3,3,3};
constexpr int count_cat[14] = {16,15,16,0,15,64,16,15,16,64,16,15,16,64};
constexpr int next_suffix[7] = {0,3,6,12,24,48,0xffff};
constexpr int block_idx_x[16] = {0,1,0,1,2,3,2,3,0,1,0,1,2,3,2,3};
constexpr int block_idx_y[16] = {0,0,1,1,0,0,1,1,2,2,3,3,2,2,3,3};
constexpr int pixel_height[7] = {16,8,16,8,4,8,4};
constexpr int coeff_abs_level1_ctx[8] = {1,2,3,4,0,0,0,0};
constexpr int coeff_abs_levelgt1_ctx[8] = {5,5,5,5,6,7,8,9};
constexpr int coeff_abs_levelgt1_ctx_chroma_dc[8] = {5,5,5,5,6,7,8,8};
constexpr int coeff_abs_level_transition[2][8] = {
    {1,2,3,3,4,5,6,7}, {4,4,4,4,5,6,7,7}
};
constexpr int cbf_base_ctx[14] = {85,89,93,97,101,1012,460,464,468,1016,472,476,480,1020};
constexpr int cabac_mb_bits[27] = {
    0x31,0x29,0x4, 0x35,0x2d,0, 0x43,0x63,0,
    0x3d,0x2f,0, 0x39,0x25,0x6, 0x53,0x73,0,
    0x4b,0x6b,0, 0x5b,0x7b,0, 0x47,0x67,0x21
};

[[noreturn]] void fail(const char* message) { throw std::invalid_argument(message); }
void require(bool condition, const char* message) { if (!condition) fail(message); }

bool is_intra(int type) {
    return type == I_4x4 || type == I_8x8 || type == I_16x16 || type == I_PCM;
}
bool is_skip(int type) { return type == P_SKIP || type == B_SKIP; }
int sign_bit(int value) { return value < 0 ? 1 : 0; }
int abs_int(int value) { return value < 0 ? -value : value; }

int fix4x4(int raw) {
    static constexpr int table[13] = {-1,0,1,2,3,4,5,6,7,8,2,2,2};
    require(raw >= -1 && raw <= 11, "intra4x4 mode outside cache domain");
    return table[raw + 1];
}
int fix16(int raw) {
    static constexpr int table[7] = {0,1,2,3,2,2,2};
    require(raw >= 0 && raw <= 6, "intra16 mode outside domain");
    return table[raw];
}
int fix_chroma(int raw) {
    static constexpr int table[7] = {0,1,2,3,0,0,0};
    require(raw >= 0 && raw <= 6, "chroma prediction mode outside domain");
    return table[raw];
}

int& ref_at(MbState& mb, int list, int scan) { return mb.ref[list][cache_index(scan)]; }
int& nnz_at(MbState& mb, int scan) { return mb.nnz[cache_index(scan)]; }
const int& ref_at(const MbState& mb, int list, int scan) { return mb.ref[list][cache_index(scan)]; }
const int& nnz_at(const MbState& mb, int scan) { return mb.nnz[cache_index(scan)]; }

std::uint8_t mvd_byte(const MbState& mb, int list, int scan, int component) {
    int index = 2 * cache_index(scan) + component;
    require(index >= 0 && index < static_cast<int>(mb.mvd_cache[list].size()), "MVD cache index");
    return mb.mvd_cache[list][index];
}
void set_mvd_byte(MbState& mb, int list, int scan, int component, std::uint8_t value) {
    int index = 2 * cache_index(scan) + component;
    require(index >= 0 && index < static_cast<int>(mb.mvd_cache[list].size()), "MVD cache index");
    mb.mvd_cache[list][index] = value;
}
void set_mvd(MbState& mb, int list, int scan, std::uint16_t value) {
    set_mvd_byte(mb,list,scan,0,static_cast<std::uint8_t>(value));
    set_mvd_byte(mb,list,scan,1,static_cast<std::uint8_t>(value >> 8));
}

// X264_SCAN8_0 is 4+1*8.  The rectangle writer stores one uint16_t per
// 4x4 block, with a row stride of eight such entries.
void cache_mvd_rect(MbState& mb, int x, int y, int width, int height, int list, std::uint16_t value) {
    const int base = 12 + x + 8*y;
    for (int row = 0; row < height; ++row)
        for (int col = 0; col < width; ++col)
            set_mvd(mb,list,base + col + 8*row,value);
}

std::uint16_t cabac_mvd_sum(const MbState& mb, int list, int scan) {
    int x = static_cast<int>(mvd_byte(mb,list,scan-1,0)) + mvd_byte(mb,list,scan-8,0);
    int y = static_cast<int>(mvd_byte(mb,list,scan-1,1)) + mvd_byte(mb,list,scan-8,1);
    x = (x > 2) + (x > 32);
    y = (y > 2) + (y > 32);
    return static_cast<std::uint16_t>(x + (y << 8));
}

bool transform_8x8_allowed(const MbState& mb) {
    if (!mb.pps_transform_8x8_mode) return false;
    if (mb.mb_type != P_8x8) return transform_allowed[mb.mb_type] != 0;
    for (int sub : mb.sub_partition) if (sub != D_L0_8x8) return false;
    return true;
}

int predict_non_zero_code(const MbState& mb, int idx) {
    int scan = scan8(idx);
    int za = nnz_at(mb,scan-1);
    int zb = nnz_at(mb,scan-8);
    int result = za + zb;
    if (result < 0x80) result = (result + 1) >> 1;
    return result & 0x7f;
}

int coefficient_count(const MbState& mb, int category) {
    if (category == DCT_LUMA_8x8 || category == DCT_CHROMAU_8x8 || category == DCT_CHROMAV_8x8)
        return 64;
    if (category == DCT_LUMA_AC || category == DCT_CHROMA_AC ||
        category == DCT_CHROMAU_AC || category == DCT_CHROMAV_AC)
        return 15;
    if (category == DCT_CHROMA_DC)
        return mb.chroma_format == CHROMA_422 ? 8 : 4;
    return 16;
}

int coefficient_last(const MbState& mb, int category, const std::int32_t* coefficients) {
    int count = coefficient_count(mb,category);
    int last = count - 1;
    while (last >= 0 && coefficients[last] == 0) --last;
    return last;
}

struct RunLevel {
    int last = -1;
    std::uint64_t mask = 0;
    std::array<std::int32_t,66> level{};
};

RunLevel coefficient_level_run(const std::int32_t* coefficients, int count) {
    RunLevel result;
    int last = count - 1;
    while (last >= 0 && coefficients[last] == 0) --last;
    result.last = last;
    int total = 0;
    do {
        require(last >= 0, "coefficient_level_run called for an empty block");
        result.level[total++] = coefficients[last];
        result.mask |= std::uint64_t{1} << last;
        while (--last >= 0 && coefficients[last] == 0) {}
    } while (last >= 0);
    return result;
}

int clz32(std::uint32_t value) {
    if (!value) return 32;
    int result = 0;
    std::uint32_t bit = 0x80000000u;
    while (!(value & bit)) { ++result; bit >>= 1; }
    return result;
}

struct VlcLarge {
    std::uint16_t bits = 0;
    std::uint8_t size = 0;
    std::uint8_t next = 0;
};

struct CavlcTables {
    std::array<std::array<VlcLarge,LEVEL_TABLE_SIZE>,7> level{};
    std::array<std::uint32_t,1u<<16> run_before{};

    CavlcTables() {
        for (int suffix = 0; suffix < 7; ++suffix) {
            for (int level = -LEVEL_TABLE_SIZE/2; level < LEVEL_TABLE_SIZE/2; ++level) {
                int mask = level < 0 ? -1 : 0;
                int absolute = (level ^ mask) - mask;
                int code = absolute ? absolute*2 - mask - 2 : 0;
                int next = suffix;
                VlcLarge* vlc = &this->level[suffix][level + LEVEL_TABLE_SIZE/2];
                if ((code >> suffix) < 14) {
                    vlc->size = static_cast<std::uint8_t>((code >> suffix) + 1 + suffix);
                    vlc->bits = static_cast<std::uint16_t>((1 << suffix) +
                        (code & ((1 << suffix)-1)));
                } else if (suffix == 0 && code < 30) {
                    vlc->size = 19;
                    vlc->bits = static_cast<std::uint16_t>((1 << 4) + code - 14);
                } else if (suffix > 0 && (code >> suffix) == 14) {
                    vlc->size = static_cast<std::uint8_t>(15 + suffix);
                    vlc->bits = static_cast<std::uint16_t>((1 << suffix) +
                        (code & ((1 << suffix)-1)));
                } else {
                    code -= 15 << suffix;
                    if (suffix == 0) code -= 15;
                    vlc->size = 28;
                    vlc->bits = static_cast<std::uint16_t>((1 << 12) + code);
                }
                if (next == 0) ++next;
                if (absolute > (3 << (next-1)) && next < 6) ++next;
                vlc->next = static_cast<std::uint8_t>(next);
            }
        }

        run_before[0] = run_before[1] = 0;
        for (std::uint32_t i = 2; i < (1u<<16); ++i) {
            std::array<std::int32_t,16> dct{};
            for (int j = 0; j < 16; ++j) dct[j] = (i & (1u<<j)) != 0;
            RunLevel runlevel = coefficient_level_run(dct.data(),16);
            int total = 0;
            for (int j = 0; j < 16; ++j)
                total += (runlevel.mask & (std::uint64_t{1}<<j)) != 0;
            int zeros = runlevel.last + 1 - total;
            std::uint32_t mask = i << (clz32(i)+1);
            std::uint32_t bits = 0;
            int size = 0;
            for (int j = 0; j < total-1 && zeros > 0; ++j) {
                int index = std::min(zeros,7)-1;
                int run = clz32(mask);
                const Vlc& vlc = x264_rd_tables::run_before_init[index][run];
                size += vlc.size;
                bits <<= vlc.size;
                bits |= vlc.bits;
                zeros -= run;
                mask <<= run + 1;
            }
            run_before[i] = (bits << 5) + static_cast<std::uint32_t>(size);
        }
    }
};

const CavlcTables& cavlc_tables() {
    static const CavlcTables tables;
    return tables;
}

struct CavlcSink {
    int bits = 0;
    bool emit = false;
    std::vector<std::uint8_t> bytes;
    int bit_length = 0;
    std::uint8_t current = 0;
    int used = 0;
    int overflow_penalty = 0;

    explicit CavlcSink(bool emit_bits) : emit(emit_bits) {}

    void write(int count, std::uint32_t value) {
        require(count >= 0 && count <= 32, "invalid CAVLC write width");
        bits += count;
        if (!emit) return;
        bit_length += count;
        for (int i = count-1; i >= 0; --i) {
            current = static_cast<std::uint8_t>((current << 1) | ((value >> i) & 1u));
            if (++used == 8) {
                bytes.push_back(current);
                current = 0;
                used = 0;
            }
        }
    }
    void write1(int value) { write(1,static_cast<std::uint32_t>(value)); }
    void ue(int value) {
        require(value >= 0 && value < 255, "CAVLC ue domain");
        write(bs_size_ue(static_cast<unsigned>(value)),static_cast<std::uint32_t>(value+1));
    }
    void se(int value) {
        int temporary = 1 - value*2;
        if (temporary < 0) temporary = value*2;
        int size = bs_size_se(value);
        write(size,static_cast<std::uint32_t>(temporary));
    }
    void te(int x, int value) {
        if (x == 1) write1(1 ^ value);
        else ue(value);
    }
    void vlc(const Vlc& value) { write(value.size,value.bits); }
};

// Golomb size functions are defined here as well as declared in the public
// header; keeping one implementation avoids table/index drift.
int bs_size_ue_impl(unsigned int value) {
    require(value < 255, "bs_size_ue input exceeds x264 table domain");
    return x264_rd_tables::ue_size_tab[value+1];
}
int bs_size_ue_big_impl(unsigned int value) {
    if (value < 255) return x264_rd_tables::ue_size_tab[value+1];
    std::uint32_t next = value + 1u;
    require((next >> 8) < 256, "bs_size_ue_big input exceeds x264 table domain");
    return x264_rd_tables::ue_size_tab[next >> 8] + 16;
}
int bs_size_se_impl(int value) {
    std::int64_t temporary = 1 - static_cast<std::int64_t>(value)*2;
    if (temporary < 0) temporary = static_cast<std::int64_t>(value)*2;
    if (temporary < 256) return x264_rd_tables::ue_size_tab[temporary];
    std::int64_t index = temporary >> 8;
    require(index >= 0 && index < 256, "bs_size_se input exceeds x264 table domain");
    return x264_rd_tables::ue_size_tab[index] + 16;
}
int bs_size_te_impl(int x, int value) {
    if (x == 1) return 1;
    return bs_size_ue_impl(static_cast<unsigned>(value));
}

namespace cavlc {

void block_residual(MbState& mb, CavlcSink& sink, int category, int idx, const std::int32_t* coefficients);

int escape_and_advance(MbState& mb, CavlcSink& sink, int suffix_length, int level) {
    int prefix = 15;
    int mask = level < 0 ? -1 : 0;
    int absolute = (level ^ mask) - mask;
    int code = absolute*2 - mask - 2;
    if ((code >> suffix_length) < 15) {
        sink.write((code >> suffix_length)+1+suffix_length,
                   static_cast<std::uint32_t>((1 << suffix_length) +
                       (code & ((1 << suffix_length)-1))));
    } else {
        code -= 15 << suffix_length;
        if (suffix_length == 0) code -= 15;
        if (code >= (1 << 12)) {
            if (mb.profile_idc >= PROFILE_HIGH) {
                while (code >= (1 << (prefix-3))) {
                    code -= 1 << (prefix-3);
                    ++prefix;
                }
            } else {
                // This synthetic RD penalty is not part of the emitted RBSP.
                sink.bits += 2000;
                sink.overflow_penalty += 2000;
            }
        }
        sink.write(prefix+1,1);
        sink.write(prefix-3,static_cast<std::uint32_t>(code & ((1 << (prefix-3))-1)));
    }
    if (suffix_length == 0) ++suffix_length;
    if (absolute > next_suffix[suffix_length]) ++suffix_length;
    return suffix_length;
}

int residual_internal(MbState& mb, CavlcSink& sink, int category,
                      const std::int32_t* coefficients, int nC) {
    const CavlcTables& tables = cavlc_tables();
    RunLevel runlevel = coefficient_level_run(coefficients,coefficient_count(mb,category));
    int total = 0;
    for (int i = 0; i < coefficient_count(mb,category); ++i)
        if (coefficients[i] != 0) ++total;
    int total_zero = runlevel.last + 1 - total;

    runlevel.level[total] = 2;
    runlevel.level[total+1] = 2;
    static constexpr int ctz_index[8] = {3,0,1,0,2,0,1,0};
    int trailing_mask = 0;
    for (int i = 0; i < 3; ++i) {
        int value = runlevel.level[i];
        if (abs_int(value) > 1) trailing_mask |= 1 << i;
    }
    int trailing = ctz_index[trailing_mask];
    int sign = ((sign_bit(runlevel.level[2]) & 1) |
                (sign_bit(runlevel.level[1]) & 2) |
                (sign_bit(runlevel.level[0]) & 4));
    sign >>= 3-trailing;

    require(total > 0 && total <= 16, "CAVLC coeff_token supports at most 16 coefficients");
    sink.vlc(x264_rd_tables::coeff_token[nC][total-1][trailing]);
    int suffix_length = total > 10 && trailing < 3;
    sink.write(trailing,static_cast<std::uint32_t>(sign));

    if (trailing < total) {
        int value = runlevel.level[trailing];
        int original = value + LEVEL_TABLE_SIZE/2;
        if (trailing < 3) value -= ((value < 0 ? -1 : 0) | 1);
        value += LEVEL_TABLE_SIZE/2;
        if (static_cast<unsigned>(original) < LEVEL_TABLE_SIZE) {
            const VlcLarge& vlc = tables.level[suffix_length][value];
            sink.write(vlc.size,vlc.bits);
            suffix_length = tables.level[suffix_length][original].next;
        } else {
            suffix_length = escape_and_advance(mb,sink,suffix_length,value-LEVEL_TABLE_SIZE/2);
        }
        for (int i = trailing+1; i < total; ++i) {
            value = runlevel.level[i] + LEVEL_TABLE_SIZE/2;
            if (static_cast<unsigned>(value) < LEVEL_TABLE_SIZE) {
                const VlcLarge& vlc = tables.level[suffix_length][value];
                sink.write(vlc.size,vlc.bits);
                suffix_length = vlc.next;
            } else {
                suffix_length = escape_and_advance(mb,sink,suffix_length,value-LEVEL_TABLE_SIZE/2);
            }
        }
    }

    if (category == DCT_CHROMA_DC) {
        if (total < (8 >> mb.chroma_v_shift())) {
            const Vlc& total_zeros = mb.chroma_format == CHROMA_420
                ? x264_rd_tables::total_zeros_2x2_dc[total-1][total_zero]
                : x264_rd_tables::total_zeros_2x4_dc[total-1][total_zero];
            sink.vlc(total_zeros);
        }
    } else if (static_cast<std::uint8_t>(total) < count_cat[category]) {
        sink.vlc(x264_rd_tables::total_zeros[total-1][total_zero]);
    }

    std::uint32_t zero_run = tables.run_before[runlevel.mask];
    sink.write(zero_run & 0x1f,zero_run >> 5);
    return total;
}

void block_residual(MbState& mb, CavlcSink& sink, int category, int idx,
                    const std::int32_t* coefficients) {
    int nC = category == DCT_CHROMA_DC ? 5-mb.chroma_v_shift()
        : ct_index[predict_non_zero_code(mb,category == DCT_LUMA_DC ? (idx-LUMA_DC)*16 : idx)];
    require(nC >= 0 && nC < 6, "CAVLC nC domain");
    int scan = scan8(idx);
    if (!nnz_at(mb,scan)) {
        sink.vlc(x264_rd_tables::coeff0_token[nC]);
    } else {
        nnz_at(mb,scan) = residual_internal(mb,sink,category,coefficients,nC);
    }
}

void qp_delta(MbState& mb, CavlcSink& sink) {
    int delta = mb.qp-mb.last_qp;
    if (mb.mb_type == I_16x16 && !(mb.cbp_luma | mb.cbp_chroma) &&
        !nnz_at(mb,scan8(LUMA_DC)) && !nnz_at(mb,scan8(CHROMA_DC+0)) &&
        !nnz_at(mb,scan8(CHROMA_DC+1)) && mb.qp > mb.last_qp) {
        delta = 0; // RDO_SKIP_BS deliberately leaves mb.qp unchanged.
    }
    if (delta) {
        if (delta < -(QP_MAX_SPEC+1)/2) delta += QP_MAX_SPEC+1;
        else if (delta > QP_MAX_SPEC/2) delta -= QP_MAX_SPEC+1;
    }
    sink.se(delta);
}

void mvd(MbState& mb, CavlcSink& sink, int list, int idx, int width) {
    (void)width; // the adapter supplies one already-predicted pair per block
    sink.se(mb.mvd[list][idx][0]);
    sink.se(mb.mvd[list][idx][1]);
}

void mvd_8x8(MbState& mb, CavlcSink& sink, int i) {
    switch (mb.sub_partition[i]) {
        case D_L0_8x8: mvd(mb,sink,0,4*i,2); break;
        case D_L0_8x4:
            mvd(mb,sink,0,4*i+0,2); mvd(mb,sink,0,4*i+2,2); break;
        case D_L0_4x8:
            mvd(mb,sink,0,4*i+0,1); mvd(mb,sink,0,4*i+1,1); break;
        case D_L0_4x4:
            mvd(mb,sink,0,4*i+0,1); mvd(mb,sink,0,4*i+1,1);
            mvd(mb,sink,0,4*i+2,1); mvd(mb,sink,0,4*i+3,1); break;
        default: fail("invalid P subpartition for CAVLC MVD");
    }
}

void header_i(MbState& mb, CavlcSink& sink, int type, int offset, bool chroma) {
    if (type == I_16x16) {
        sink.ue(offset + 1 + fix16(mb.intra16x16_pred_mode) + mb.cbp_chroma*4 +
                (mb.cbp_luma == 0 ? 0 : 12));
    } else {
        require(type == I_4x4 || type == I_8x8, "invalid intra CAVLC macroblock type");
        int step = type == I_8x8 ? 4 : 1;
        sink.ue(offset);
        if (mb.pps_transform_8x8_mode) sink.write1(mb.transform_8x8);
        for (int i = 0; i < 16; i += step) {
            int predicted = mb.intra4x4_pred[i];
            int mode = mb.intra4x4_mode[i];
            if (predicted == mode) sink.write1(1);
            else sink.write(4,static_cast<std::uint32_t>(mode - (mode > predicted)));
        }
    }
    if (chroma) sink.ue(fix_chroma(mb.chroma_pred_mode));
}

void header_p(MbState& mb, CavlcSink& sink, int type, bool chroma) {
    if (type == P_L0) {
        if (mb.partition == D_16x16) {
            sink.write1(1);
            if (mb.fref[0] > 1) sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(0)));
            mvd(mb,sink,0,0,4);
        } else if (mb.partition == D_16x8) {
            sink.ue(1);
            if (mb.fref[0] > 1) {
                sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(0)));
                sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(8)));
            }
            mvd(mb,sink,0,0,4); mvd(mb,sink,0,8,4);
        } else if (mb.partition == D_8x16) {
            sink.ue(2);
            if (mb.fref[0] > 1) {
                sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(0)));
                sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(4)));
            }
            mvd(mb,sink,0,0,2); mvd(mb,sink,0,4,2);
        } else fail("invalid P_L0 partition");
    } else if (type == P_8x8) {
        int sub_ref;
        if ((ref_at(mb,0,scan8(0)) | ref_at(mb,0,scan8(4)) |
             ref_at(mb,0,scan8(8)) | ref_at(mb,0,scan8(12))) == 0) {
            sink.ue(4); sub_ref = 0;
        } else {
            sink.ue(3); sub_ref = 1;
        }
        if (mb.analyse_inter_psub8x8) {
            for (int i = 0; i < 4; ++i) sink.ue(subpartition_p_to_golomb[mb.sub_partition[i]]);
        } else {
            sink.write(4,0xf);
        }
        if (sub_ref) {
            for (int idx : {0,4,8,12}) sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(idx)));
        }
        for (int i = 0; i < 4; ++i) mvd_8x8(mb,sink,i);
    } else {
        header_i(mb,sink,type,5,chroma);
    }
}

void header_b(MbState& mb, CavlcSink& sink, int type, bool chroma) {
    if (type == B_8x8) {
        sink.ue(22);
        for (int i = 0; i < 4; ++i) sink.ue(subpartition_b_to_golomb[mb.sub_partition[i]]);
        if (mb.fref[0] > 1)
            for (int i = 0; i < 4; ++i)
                if (partition_listx[0][mb.sub_partition[i]])
                    sink.te(mb.fref[0]-1,ref_at(mb,0,scan8(i*4)));
        if (mb.fref[1] > 1)
            for (int i = 0; i < 4; ++i)
                if (partition_listx[1][mb.sub_partition[i]])
                    sink.te(mb.fref[1]-1,ref_at(mb,1,scan8(i*4)));
        for (int i = 0; i < 4; ++i)
            if (partition_listx[0][mb.sub_partition[i]]) mvd(mb,sink,0,4*i,2);
        for (int i = 0; i < 4; ++i)
            if (partition_listx[1][mb.sub_partition[i]]) mvd(mb,sink,1,4*i,2);
    } else if (type >= B_L0_L0 && type <= B_BI_BI) {
        const auto& lists = mb_type_list[type];
        int ref0_max = mb.fref[0]-1;
        int ref1_max = mb.fref[1]-1;
        int golomb = mb_type_b_to_golomb[mb.partition-D_16x8][type-B_L0_L0];
        require(golomb >= 0, "invalid B partition/type combination");
        sink.ue(golomb);
        if (mb.partition == D_16x16) {
            if (ref0_max && lists[0][0]) sink.te(ref0_max,ref_at(mb,0,scan8(0)));
            if (ref1_max && lists[1][0]) sink.te(ref1_max,ref_at(mb,1,scan8(0)));
            if (lists[0][0]) mvd(mb,sink,0,0,4);
            if (lists[1][0]) mvd(mb,sink,1,0,4);
        } else {
            if (ref0_max && lists[0][0]) sink.te(ref0_max,ref_at(mb,0,scan8(0)));
            if (ref0_max && lists[0][1]) sink.te(ref0_max,ref_at(mb,0,scan8(12)));
            if (ref1_max && lists[1][0]) sink.te(ref1_max,ref_at(mb,1,scan8(0)));
            if (ref1_max && lists[1][1]) sink.te(ref1_max,ref_at(mb,1,scan8(12)));
            if (mb.partition == D_16x8) {
                if (lists[0][0]) mvd(mb,sink,0,0,4);
                if (lists[0][1]) mvd(mb,sink,0,8,4);
                if (lists[1][0]) mvd(mb,sink,1,0,4);
                if (lists[1][1]) mvd(mb,sink,1,8,4);
            } else if (mb.partition == D_8x16) {
                if (lists[0][0]) mvd(mb,sink,0,0,2);
                if (lists[0][1]) mvd(mb,sink,0,4,2);
                if (lists[1][0]) mvd(mb,sink,1,0,2);
                if (lists[1][1]) mvd(mb,sink,1,4,2);
            } else fail("invalid B partition");
        }
    } else if (type == B_DIRECT) {
        sink.write1(1);
    } else {
        header_i(mb,sink,type,23,chroma);
    }
}

void interleave_8x8(MbState& mb, int plane, int i8) {
    int base = i8*4 + plane*16;
    int nnz_base = scan8(base);
    for (int i = 0; i < 4; ++i) {
        int nz = 0;
        for (int j = 0; j < 16; ++j) {
            nz |= mb.luma8[plane][i8][i+j*4];
            mb.luma4[plane][base][i*16+j] = mb.luma8[plane][i8][i+j*4];
        }
        nnz_at(mb,nnz_base + (i&1) + (i>>1)*8) = !!nz;
    }
}

void partition_luma_residual(MbState& mb, CavlcSink& sink, int i8, int plane) {
    int base = i8*4 + plane*16;
    if (mb.transform_8x8 && nnz_at(mb,scan8(base))) interleave_8x8(mb,plane,i8);
    if (mb.cbp_luma & (1<<i8)) {
        for (int i4 = 0; i4 < 4; ++i4) {
            int idx = i4 + i8*4 + plane*16;
            block_residual(mb,sink,DCT_LUMA_4x4,idx,mb.luma4[plane][idx].data());
        }
    }
}

void macroblock_luma_residual(MbState& mb, CavlcSink& sink) {
    int planes = mb.plane_count();
    if (mb.transform_8x8) {
        for (int plane = 0; plane < planes; ++plane)
            for (int i8 = 0; i8 < 4; ++i8)
                if (nnz_at(mb,scan8(plane*16+i8*4))) interleave_8x8(mb,plane,i8);
    }
    for (int plane = 0; plane < planes; ++plane)
        for (int i8 = 0; i8 < 4; ++i8) if (mb.cbp_luma & (1<<i8))
            for (int i4 = 0; i4 < 4; ++i4) {
                int idx = i4+i8*4+plane*16;
                block_residual(mb,sink,DCT_LUMA_4x4,idx,mb.luma4[plane][idx].data());
            }
}

void chroma_residual(MbState& mb, CavlcSink& sink) {
    if (!mb.cbp_chroma) return;
    int count = mb.chroma_format == CHROMA_422 ? 8 : 4;
    (void)count;
    block_residual(mb,sink,DCT_CHROMA_DC,CHROMA_DC+0,mb.chroma_dc[0].data());
    block_residual(mb,sink,DCT_CHROMA_DC,CHROMA_DC+1,mb.chroma_dc[1].data());
    if (mb.cbp_chroma == 2) {
        int step = 8 << mb.chroma_v_shift();
        for (int i = 16; i < 3*16; i += step)
            for (int j = i; j < i+4; ++j)
                block_residual(mb,sink,DCT_CHROMA_AC,j,mb.luma4[0][j].data()+1);
    }
}

} // namespace cavlc

} // namespace

CavlcResult macroblock_size_cavlc(MbState& mb, bool emit_bitstream) {
    require(!is_skip(mb.mb_type) && mb.mb_type != I_PCM,
            "skip/PCM macroblocks are outside the RDO macroblock writer");
    CavlcSink sink(emit_bitstream);
    bool chroma = mb.has_chroma();
    if (mb.slice_type == SLICE_TYPE_P) cavlc::header_p(mb,sink,mb.mb_type,chroma);
    else if (mb.slice_type == SLICE_TYPE_B) cavlc::header_b(mb,sink,mb.mb_type,chroma);
    else if (mb.slice_type == SLICE_TYPE_I) cavlc::header_i(mb,sink,mb.mb_type,0,chroma);
    else fail("invalid slice type");

    if (mb.mb_type != I_16x16) {
        int index = (mb.cbp_chroma<<4) | mb.cbp_luma;
        require(index >= 0 && index < 48, "CBP index domain");
        sink.ue(cbp_to_golomb[chroma ? 1 : 0][is_intra(mb.mb_type) ? 1 : 0][index]);
    }
    if (transform_8x8_allowed(mb) && mb.cbp_luma) sink.write1(mb.transform_8x8);

    if (mb.mb_type == I_16x16) {
        cavlc::qp_delta(mb,sink);
        for (int plane = 0; plane < mb.plane_count(); ++plane) {
            cavlc::block_residual(mb,sink,DCT_LUMA_DC,LUMA_DC+plane,mb.luma16_dc[plane].data());
            if (mb.cbp_luma) {
                for (int i = plane*16; i < plane*16+16; ++i)
                    cavlc::block_residual(mb,sink,DCT_LUMA_AC,i,mb.luma4[plane][i].data()+1);
            }
        }
    } else if (mb.cbp_luma | mb.cbp_chroma) {
        cavlc::qp_delta(mb,sink);
        cavlc::macroblock_luma_residual(mb,sink);
    }
    if (mb.cbp_chroma) cavlc::chroma_residual(mb,sink);

    CavlcResult result;
    result.bits = sink.bits;
    result.bit_length = sink.bit_length;
    result.overflow_penalty = sink.overflow_penalty;
    result.bytes = std::move(sink.bytes);
    if (emit_bitstream) {
        if (sink.used) result.bytes.push_back(static_cast<std::uint8_t>(sink.current << (8-sink.used)));
        require(result.bit_length + result.overflow_penalty == result.bits,
                "CAVLC emitted bit count mismatch");
    }
    return result;
}

int partition_size_cavlc(MbState& mb, int i8, int pixel) {
    require(i8 >= 0 && i8 < 4 && pixel >= 0 && pixel < 7, "partition arguments");
    CavlcSink sink(false);
    if (mb.mb_type == P_8x8) {
        cavlc::mvd_8x8(mb,sink,i8);
        sink.ue(subpartition_p_to_golomb[mb.sub_partition[i8]]);
    } else if (mb.mb_type == P_L0) {
        cavlc::mvd(mb,sink,0,4*i8,4-(mb.partition == D_8x16));
    } else if (mb.mb_type > B_DIRECT && mb.mb_type < B_8x8) {
        if (mb_type_list[mb.mb_type][0][!!i8]) cavlc::mvd(mb,sink,0,4*i8,4-(mb.partition == D_8x16));
        if (mb_type_list[mb.mb_type][1][!!i8]) cavlc::mvd(mb,sink,1,4*i8,4-(mb.partition == D_8x16));
    } else {
        if (partition_listx[0][mb.sub_partition[i8]]) cavlc::mvd(mb,sink,0,4*i8,2);
        if (partition_listx[1][mb.sub_partition[i8]]) cavlc::mvd(mb,sink,1,4*i8,2);
    }
    for (int j = pixel < PIXEL_8x8; j >= 0; --j) {
        for (int plane = 0; plane < mb.plane_count(); ++plane)
            cavlc::partition_luma_residual(mb,sink,i8,plane);
        if (mb.cbp_chroma) {
            if (mb.chroma_format == CHROMA_422) {
                int offset = (5*i8) & 0x09;
                for (int idx : {16+offset,18+offset,32+offset,34+offset})
                    cavlc::block_residual(mb,sink,DCT_CHROMA_AC,idx,mb.luma4[0][idx].data()+1);
            } else {
                cavlc::block_residual(mb,sink,DCT_CHROMA_AC,16+i8,mb.luma4[0][16+i8].data()+1);
                cavlc::block_residual(mb,sink,DCT_CHROMA_AC,32+i8,mb.luma4[0][32+i8].data()+1);
            }
        }
        i8 += pixel_height[pixel] >> 3;
    }
    return sink.bits;
}

int subpartition_size_cavlc(MbState& mb, int i4, int pixel) {
    require(i4 >= 0 && i4 < 16 && pixel >= 0 && pixel < 7, "subpartition arguments");
    CavlcSink sink(false);
    bool is_8x4 = pixel == PIXEL_8x4;
    cavlc::mvd(mb,sink,0,i4,1+is_8x4);
    for (int plane = 0; plane < mb.plane_count(); ++plane) {
        int idx = plane*16+i4;
        cavlc::block_residual(mb,sink,DCT_LUMA_4x4,idx,mb.luma4[plane][idx].data());
        if (pixel != PIXEL_4x4) {
            idx = plane*16+i4+2-is_8x4;
            cavlc::block_residual(mb,sink,DCT_LUMA_4x4,idx,mb.luma4[plane][idx].data());
        }
    }
    return sink.bits;
}

int intra4x4_pred_size(const MbState& mb, int i4, int mode) {
    return mb.intra4x4_pred[i4] == fix4x4(mode) ? 1 : 4;
}

int partition_i8x8_size_cavlc(MbState& mb, int i8, int mode) {
    require(i8 >= 0 && i8 < 4, "i8x8 index");
    CavlcSink sink(false);
    sink.bits = intra4x4_pred_size(mb,4*i8,mode);
    int index = (mb.cbp_chroma<<4)|mb.cbp_luma;
    sink.ue(cbp_to_golomb[mb.chroma_format == CHROMA_444 ? 0 : 1][1][index]);
    for (int plane = 0; plane < mb.plane_count(); ++plane)
        cavlc::partition_luma_residual(mb,sink,i8,plane);
    return sink.bits;
}

int partition_i4x4_size_cavlc(MbState& mb, int i4, int mode) {
    require(i4 >= 0 && i4 < 16, "i4x4 index");
    CavlcSink sink(false);
    sink.bits = intra4x4_pred_size(mb,i4,mode);
    for (int plane = 0; plane < mb.plane_count(); ++plane) {
        int idx = plane*16+i4;
        cavlc::block_residual(mb,sink,DCT_LUMA_4x4,idx,mb.luma4[plane][idx].data());
    }
    return sink.bits;
}

int chroma_size_cavlc(MbState& mb) {
    CavlcSink sink(false);
    sink.bits = bs_size_ue_impl(fix_chroma(mb.chroma_pred_mode));
    if (mb.cbp_chroma) cavlc::chroma_residual(mb,sink);
    return sink.bits;
}

void CabacState::init_context(int slice_type, int qp, int model, bool chroma444) {
    require(slice_type >= SLICE_TYPE_P && slice_type <= SLICE_TYPE_I, "CABAC slice type");
    require(qp >= 0 && qp <= QP_MAX_SPEC, "CABAC QP domain");
    require(model >= 0 && model <= 2, "CABAC init model domain");
    int count = chroma444 ? 1024 : 460;
    for (int j = 0; j < count; ++j) {
        int m, n;
        if (slice_type == SLICE_TYPE_I) {
            m = x264_rd_tables::cabac_context_init_I[j][0];
            n = x264_rd_tables::cabac_context_init_I[j][1];
        } else {
            m = x264_rd_tables::cabac_context_init_PB[model][j][0];
            n = x264_rd_tables::cabac_context_init_PB[model][j][1];
        }
        int product = m*qp;
        // Arithmetic right shift by four, including negative products.
        int shifted = product >= 0 ? product >> 4 : -((-product + 15) >> 4);
        int state = std::max(1,std::min(126,shifted+n));
        state = (std::min(state,127-state) << 1) | (state >> 6);
        this->state[j] = static_cast<std::uint8_t>(state);
    }
}

namespace {

int cabac_size_decision2(std::uint8_t& state, int bit) {
    int old = state;
    state = x264_rd_tables::cabac_transition[old][bit];
    return x264_rd_tables::cabac_entropy[old ^ bit];
}

struct CabacRdoTables {
    std::array<std::array<std::uint8_t,128>,15> transition_unary{};
    std::array<std::array<std::uint16_t,128>,15> size_unary{};
    std::array<std::uint8_t,128> transition_5ones{};
    std::array<std::uint16_t,128> size_5ones{};

    CabacRdoTables() {
        for (int prefix = 0; prefix < 15; ++prefix) {
            for (int initial = 0; initial < 128; ++initial) {
                int f8 = 0;
                std::uint8_t context = static_cast<std::uint8_t>(initial);
                for (int i = 1; i < prefix; ++i) f8 += cabac_size_decision2(context,1);
                if (prefix > 0 && prefix < 14) f8 += cabac_size_decision2(context,0);
                f8 += 1 << 8; // bypass sign
                size_unary[prefix][initial] = static_cast<std::uint16_t>(f8);
                transition_unary[prefix][initial] = context;
            }
        }
        for (int initial = 0; initial < 128; ++initial) {
            int f8 = 0;
            std::uint8_t context = static_cast<std::uint8_t>(initial);
            for (int i = 0; i < 5; ++i) f8 += cabac_size_decision2(context,1);
            f8 += 1 << 8;
            size_5ones[initial] = static_cast<std::uint16_t>(f8);
            transition_5ones[initial] = context;
        }
    }
};

const CabacRdoTables& cabac_rdo_tables() {
    static const CabacRdoTables tables;
    return tables;
}

struct CabacSink {
    CabacState& cabac;
    explicit CabacSink(CabacState& state) : cabac(state) {}

    void decision(int context, int bit) {
        int old = cabac.state[context];
        cabac.state[context] = x264_rd_tables::cabac_transition[old][bit];
        cabac.f8_bits_encoded += x264_rd_tables::cabac_entropy[old ^ bit];
    }
    void decision_noup(int context, int bit) {
        int old = cabac.state[context];
        cabac.f8_bits_encoded += x264_rd_tables::cabac_entropy[old ^ bit];
    }
    void terminal() { cabac.f8_bits_encoded += 7; }
    void bypass(int) { cabac.f8_bits_encoded += 256; }
    void ue_bypass(int exp_bits, int value) {
        unsigned int mapped = static_cast<unsigned int>(value + (1<<exp_bits) - 1);
        cabac.f8_bits_encoded += static_cast<std::int64_t>(bs_size_ue_big_impl(mapped)-exp_bits) << 8;
    }
    void unary(int prefix, int context) {
        const CabacRdoTables& tables = cabac_rdo_tables();
        int old = cabac.state[context];
        cabac.f8_bits_encoded += tables.size_unary[prefix][old];
        cabac.state[context] = tables.transition_unary[prefix][old];
    }
    void unary_5ones(int context) {
        const CabacRdoTables& tables = cabac_rdo_tables();
        int old = cabac.state[context];
        cabac.f8_bits_encoded += tables.size_5ones[old];
        cabac.state[context] = tables.transition_5ones[old];
    }
};

int ashift(int value, int amount) {
    if (value >= 0) return value >> amount;
    return -((-value + (1<<amount)-1) >> amount);
}

namespace cabac {

void ref_internal(CabacSink& sink, const MbState& mb, int list, int idx, bool bframe) {
    int scan = scan8(idx);
    int refa = ref_at(mb,list,scan-1);
    int refb = ref_at(mb,list,scan-8);
    int context = 0;
    if (refa > 0 && (!bframe || !mb.skip[list][cache_index(scan-1)])) ++context;
    if (refb > 0 && (!bframe || !mb.skip[list][cache_index(scan-8)])) context += 2;
    for (int ref = ref_at(mb,list,scan); ref > 0; --ref) {
        sink.decision(54+context,1);
        context = (context>>2)+4;
    }
    sink.decision(54+context,0);
}

int mvd_cpn(CabacSink& sink, int list, int mvd, int context) {
    int base = list ? 47 : 40;
    if (mvd == 0) {
        sink.decision(base+context,0);
        return 0;
    }
    int absolute = abs_int(mvd);
    sink.decision(base+context,1);
    if (absolute <= 3) {
        int i = 1;
        for (; i < absolute; ++i) sink.decision(base+i+2,1);
        sink.decision(base+absolute+2,0);
        sink.bypass(sign_bit(mvd));
    } else {
        sink.decision(base+3,1);
        sink.decision(base+4,1);
        sink.decision(base+5,1);
        if (absolute < 9) {
            sink.unary(absolute-3,base+6);
        } else {
            sink.unary_5ones(base+6);
            sink.ue_bypass(3,absolute-9);
        }
    }
    return std::min(absolute,66);
}

void mvd(CabacSink& sink, MbState& mb, int list, int idx, int width, int height) {
    int scan = scan8(idx);
    std::uint16_t neighbour = cabac_mvd_sum(mb,list,scan);
    int dx = mvd_cpn(sink,0,mb.mvd[list][idx][0],neighbour & 0xff);
    int dy = mvd_cpn(sink,1,mb.mvd[list][idx][1],neighbour >> 8);
    std::uint16_t packed = static_cast<std::uint16_t>((dx & 0xff) | ((dy & 0xff)<<8));
    cache_mvd_rect(mb,block_idx_x[idx],block_idx_y[idx],width,height,list,packed);
}

void subpartition_p(CabacSink& sink, int sub) {
    if (sub == D_L0_8x8) { sink.decision(21,1); return; }
    sink.decision(21,0);
    if (sub == D_L0_8x4) sink.decision(22,0);
    else {
        sink.decision(22,1);
        sink.decision(23,sub == D_L0_4x8);
    }
}

void subpartition_b(CabacSink& sink, int sub) {
    if (sub == D_DIRECT_8x8) { sink.decision(36,0); return; }
    sink.decision(36,1);
    if (sub == D_BI_8x8) {
        sink.decision(37,1); sink.decision(38,0);
        sink.decision(39,0); sink.decision(39,0);
        return;
    }
    sink.decision(37,0);
    sink.decision(39,sub == D_L1_8x8);
}

void mvd_8x8(CabacSink& sink, MbState& mb, int i) {
    switch (mb.sub_partition[i]) {
        case D_L0_8x8: mvd(sink,mb,0,4*i,2,2); break;
        case D_L0_8x4:
            mvd(sink,mb,0,4*i+0,2,1); mvd(sink,mb,0,4*i+2,2,1); break;
        case D_L0_4x8:
            mvd(sink,mb,0,4*i+0,1,2); mvd(sink,mb,0,4*i+1,1,2); break;
        case D_L0_4x4:
            mvd(sink,mb,0,4*i+0,1,1); mvd(sink,mb,0,4*i+1,1,1);
            mvd(sink,mb,0,4*i+2,1,1); mvd(sink,mb,0,4*i+3,1,1); break;
        default: fail("invalid P subpartition for CABAC MVD");
    }
}

void transform_size(CabacSink& sink, const MbState& mb) {
    sink.decision_noup(399+mb.neighbour_transform_size,mb.transform_8x8);
}

void intra4x4_pred_mode(CabacSink& sink, int predicted, int mode) {
    if (predicted == mode) {
        sink.decision(68,1);
    } else {
        sink.decision(68,0);
        if (mode > predicted) --mode;
        sink.decision(69,mode & 0x01);
        sink.decision(69,(mode>>1)&0x01);
        sink.decision(69,(mode>>2));
    }
}

void intra_chroma_pred_mode(CabacSink& sink, const MbState& mb) {
    int mode = fix_chroma(mb.chroma_pred_mode);
    int context = 0;
    if ((mb.neighbour_flags & MB_LEFT) && mb.chroma_pred_left != 0) ++context;
    if ((mb.neighbour_flags & MB_TOP) && mb.chroma_pred_top != 0) ++context;
    sink.decision_noup(64+context,mode > 0);
    if (mode > 0) {
        sink.decision(64+3,mode > 1);
        if (mode > 1) sink.decision_noup(64+3,mode > 2);
    }
}

void mb_type_intra(CabacSink& sink, const MbState& mb, int type,
                   int ctx0, int ctx1, int ctx2, int ctx3, int ctx4, int ctx5) {
    if (type == I_4x4 || type == I_8x8) {
        sink.decision_noup(ctx0,0);
    } else {
        require(type == I_16x16, "PCM is outside the RDO CABAC writer");
        int predicted = fix16(mb.intra16x16_pred_mode);
        sink.decision_noup(ctx0,1);
        sink.terminal();
        sink.decision_noup(ctx1,!!mb.cbp_luma);
        if (mb.cbp_chroma == 0) sink.decision_noup(ctx2,0);
        else {
            sink.decision(ctx2,1);
            sink.decision_noup(ctx3,mb.cbp_chroma>>1);
        }
        sink.decision(ctx4,predicted>>1);
        sink.decision_noup(ctx5,predicted&1);
    }
}

void header_i(CabacSink& sink, MbState& mb, int type, int slice_type, bool chroma) {
    if (slice_type == SLICE_TYPE_I) {
        int context = 0;
        if ((mb.neighbour_flags & MB_LEFT) && mb.left_mb_type != I_4x4) ++context;
        if ((mb.neighbour_flags & MB_TOP) && mb.top_mb_type != I_4x4) ++context;
        mb_type_intra(sink,mb,type,3+context,6,7,8,9,10);
    } else if (slice_type == SLICE_TYPE_P) {
        sink.decision_noup(14,1);
        mb_type_intra(sink,mb,type,17,18,19,19,20,20);
    } else if (slice_type == SLICE_TYPE_B) {
        sink.decision_noup(30,1);
        sink.decision_noup(31,1);
        sink.decision(32,1); sink.decision(32,0); sink.decision(32,1);
        mb_type_intra(sink,mb,type,32,33,34,34,35,35);
    } else fail("invalid CABAC slice type");
    if (type == I_PCM) return;
    if (type != I_16x16) {
        if (mb.pps_transform_8x8_mode) transform_size(sink,mb);
        int step = mb.transform_8x8 ? 4 : 1;
        for (int i = 0; i < 16; i += step)
            intra4x4_pred_mode(sink,mb.intra4x4_pred[i],mb.intra4x4_mode[i]);
    }
    if (chroma) intra_chroma_pred_mode(sink,mb);
}

void header_p(CabacSink& sink, MbState& mb, int type, bool chroma) {
    if (type == P_L0) {
        sink.decision_noup(14,0);
        if (mb.partition == D_16x16) {
            sink.decision_noup(15,0); sink.decision_noup(16,0);
            if (mb.fref[0] > 1) ref_internal(sink,mb,0,0,false);
            mvd(sink,mb,0,0,4,4);
        } else if (mb.partition == D_16x8) {
            sink.decision_noup(15,1); sink.decision_noup(17,1);
            if (mb.fref[0] > 1) { ref_internal(sink,mb,0,0,false); ref_internal(sink,mb,0,8,false); }
            mvd(sink,mb,0,0,4,2); mvd(sink,mb,0,8,4,2);
        } else if (mb.partition == D_8x16) {
            sink.decision_noup(15,1); sink.decision_noup(17,0);
            if (mb.fref[0] > 1) { ref_internal(sink,mb,0,0,false); ref_internal(sink,mb,0,4,false); }
            mvd(sink,mb,0,0,2,4); mvd(sink,mb,0,4,2,4);
        } else fail("invalid P_L0 partition");
    } else if (type == P_8x8) {
        sink.decision_noup(14,0); sink.decision_noup(15,0); sink.decision_noup(16,1);
        for (int i = 0; i < 4; ++i) subpartition_p(sink,mb.sub_partition[i]);
        if (mb.fref[0] > 1) {
            for (int idx : {0,4,8,12}) ref_internal(sink,mb,0,idx,false);
        }
        for (int i = 0; i < 4; ++i) mvd_8x8(sink,mb,i);
    } else {
        header_i(sink,mb,type,SLICE_TYPE_P,chroma);
    }
}

void header_b(CabacSink& sink, MbState& mb, int type, bool chroma) {
    int context = 0;
    if ((mb.neighbour_flags & MB_LEFT) && mb.left_mb_type != B_SKIP && mb.left_mb_type != B_DIRECT) ++context;
    if ((mb.neighbour_flags & MB_TOP) && mb.top_mb_type != B_SKIP && mb.top_mb_type != B_DIRECT) ++context;
    if (type == B_DIRECT) { sink.decision_noup(27+context,0); return; }
    sink.decision_noup(27+context,1);
    if (type == B_8x8) {
        sink.decision_noup(30,1); sink.decision_noup(31,1);
        sink.decision(32,1); sink.decision(32,1); sink.decision_noup(32,1);
        for (int i = 0; i < 4; ++i) subpartition_b(sink,mb.sub_partition[i]);
        if (mb.fref[0] > 1)
            for (int i = 0; i < 4; ++i)
                if (partition_listx[0][mb.sub_partition[i]]) ref_internal(sink,mb,0,4*i,true);
        if (mb.fref[1] > 1)
            for (int i = 0; i < 4; ++i)
                if (partition_listx[1][mb.sub_partition[i]]) ref_internal(sink,mb,1,4*i,true);
        for (int i = 0; i < 4; ++i)
            if (partition_listx[0][mb.sub_partition[i]]) mvd(sink,mb,0,4*i,2,2);
        for (int i = 0; i < 4; ++i)
            if (partition_listx[1][mb.sub_partition[i]]) mvd(sink,mb,1,4*i,2,2);
    } else if (type >= B_L0_L0 && type <= B_BI_BI) {
        int index = (type-B_L0_L0)*3 + (mb.partition-D_16x8);
        require(index >= 0 && index < 27, "B macroblock bit-table index");
        int bits = cabac_mb_bits[index];
        sink.decision_noup(30,bits&1);
        sink.decision(32-(bits&1),(bits>>1)&1); bits >>= 2;
        if (bits != 1) {
            sink.decision(32,bits&1); bits >>= 1;
            sink.decision(32,bits&1); bits >>= 1;
            sink.decision(32,bits&1); bits >>= 1;
            if (bits != 1) sink.decision_noup(32,bits&1);
        }
        const auto& lists = mb_type_list[type];
        if (mb.fref[0] > 1) {
            if (lists[0][0]) ref_internal(sink,mb,0,0,true);
            if (lists[0][1] && mb.partition != D_16x16)
                ref_internal(sink,mb,0,(mb.partition == D_8x16 ? 4 : 8),true);
        }
        if (mb.fref[1] > 1) {
            if (lists[1][0]) ref_internal(sink,mb,1,0,true);
            if (lists[1][1] && mb.partition != D_16x16)
                ref_internal(sink,mb,1,(mb.partition == D_8x16 ? 4 : 8),true);
        }
        for (int list = 0; list < 2; ++list) {
            if (mb.partition == D_16x16) {
                if (lists[list][0]) mvd(sink,mb,list,0,4,4);
            } else if (mb.partition == D_16x8) {
                if (lists[list][0]) mvd(sink,mb,list,0,4,2);
                if (lists[list][1]) mvd(sink,mb,list,8,4,2);
            } else if (mb.partition == D_8x16) {
                if (lists[list][0]) mvd(sink,mb,list,0,2,4);
                if (lists[list][1]) mvd(sink,mb,list,4,2,4);
            } else fail("invalid B partition");
        }
    } else {
        header_i(sink,mb,type,SLICE_TYPE_B,chroma);
    }
}

void cbp_luma(CabacSink& sink, const MbState& mb) {
    int cbp = mb.cbp_luma;
    int left = mb.cbp_left;
    int top = mb.cbp_top;
    sink.decision(76-(ashift(left,1)&1)-(ashift(top,1)&2),cbp&1);
    sink.decision(76-(cbp&1)-(ashift(top,2)&2),(cbp>>1)&1);
    sink.decision(76-(ashift(left,3)&1)-((cbp<<1)&2),(cbp>>2)&1);
    sink.decision_noup(76-((cbp>>2)&1)-(cbp&2),(cbp>>3)&1);
}

void cbp_chroma(CabacSink& sink, const MbState& mb) {
    int left = mb.cbp_left & 0x30;
    int top = mb.cbp_top & 0x30;
    int context = 0;
    if (left && mb.cbp_left != -1) ++context;
    if (top && mb.cbp_top != -1) context += 2;
    if (mb.cbp_chroma == 0) sink.decision_noup(77+context,0);
    else {
        sink.decision_noup(77+context,1);
        context = 4;
        if (left == 0x20) ++context;
        if (top == 0x20) context += 2;
        sink.decision_noup(77+context,mb.cbp_chroma>>1);
    }
}

void qp_delta(CabacSink& sink, const MbState& mb) {
    int delta = mb.qp-mb.last_qp;
    if (mb.mb_type == I_16x16 && !mb.cbp && mb.qp > mb.last_qp) delta = 0;
    int context = mb.last_dqp && (mb.prev_mb_type == I_16x16 || (mb.prev_cbp&0x3f));
    if (delta != 0) {
        delta *= 2;
        int value = 1-delta;
        if (value < 0) value = delta;
        --value;
        if (value >= QP_MAX_SPEC && value != QP_MAX_SPEC+1)
            value = 2*QP_MAX_SPEC+1-value;
        do {
            sink.decision(60+context,1);
            context = 2+(context>>1);
        } while (--value);
    }
    sink.decision_noup(60+context,0);
}

int cbf_ctxidxinc(const MbState& mb, int category, int idx, bool intra, bool dc,
                  bool constant_intra) {
    if (dc) {
        int index = idx-LUMA_DC;
        if (category == DCT_CHROMA_DC) {
            int left = mb.cbp_left != -1 ? (ashift(mb.cbp_left,8+index)&1) : (int)intra;
            int top = mb.cbp_top != -1 ? (ashift(mb.cbp_top,8+index)&1) : (int)intra;
            return cbf_base_ctx[category] + 2*top + left;
        }
        int left = ashift(mb.cbp_left,8+index)&1;
        int top = ashift(mb.cbp_top,8+index)&1;
        return cbf_base_ctx[category] + 2*top + left;
    }
    int scan = scan8(idx);
    int left = nnz_at(mb,scan-1);
    int top = nnz_at(mb,scan-8);
    // The C macro uses __builtin_constant_p(b_intra).  The macroblock
    // writer passes a runtime value, whereas the partition helpers pass
    // literals 0/1.  Preserve both branches rather than assuming one.
    if (constant_intra && !intra)
        return cbf_base_ctx[category] + ((2*top+left)&0x7f);
    left &= 0x7f + (intra << 7);
    top &= 0x7f + (intra << 7);
    return cbf_base_ctx[category] + 2*!!top + !!left;
}

void residual_internal(CabacSink& sink, const MbState& mb, int category,
                       const std::int32_t* coefficients, bool b_8x8, bool chroma422dc) {
    const auto& sig8 = x264_rd_tables::significant_coeff_flag_offset_8x8[0];
    const auto& last8 = x264_rd_tables::last_coeff_flag_offset_8x8;
    const auto& offset422 = x264_rd_tables::coeff_flag_offset_chroma_422_dc;
    int ctx_sig = x264_rd_tables::significant_coeff_flag_offset[0][category];
    int ctx_last = x264_rd_tables::last_coeff_flag_offset[0][category];
    int ctx_level = x264_rd_tables::coeff_abs_level_m1_offset[category];
    int last = coefficient_last(mb,category,coefficients);
    require(last >= 0, "CABAC residual called for an empty block");
    int node_context = 0;
    const int* levelgt1 = chroma422dc
        ? coeff_abs_levelgt1_ctx_chroma_dc : coeff_abs_levelgt1_ctx;
    int terminal_last = b_8x8 ? 63 : chroma422dc ? 7 : x264_rd_tables::count_cat_m1[category];

    if (last != terminal_last) {
        int sig_offset = b_8x8 ? sig8[last] : chroma422dc ? offset422[last] : last;
        int last_offset = b_8x8 ? last8[last] : chroma422dc ? offset422[last] : last;
        sink.decision(ctx_sig+sig_offset,1);
        sink.decision(ctx_last+last_offset,1);
    }

    auto write_level = [&](int value, int& node) {
        int mag = abs_int(value);
        int ctx = coeff_abs_level1_ctx[node] + ctx_level;
        if (mag > 1) {
            sink.decision(ctx,1);
            ctx = levelgt1[node] + ctx_level;
            if (mag < 15) {
                sink.unary(mag-1,ctx);
            } else {
                sink.unary(14,ctx);
                sink.ue_bypass(0,mag-15);
            }
            node = coeff_abs_level_transition[1][node];
        } else {
            sink.decision(ctx,0);
            node = coeff_abs_level_transition[0][node];
            // This is the RDO_SKIP_BS variant's sign approximation.
            sink.bypass(0);
        }
    };

    write_level(coefficients[last],node_context);
    for (int i = last-1; i >= 0; --i) {
        if (coefficients[i]) {
            int sig_offset = b_8x8 ? sig8[i] : chroma422dc ? offset422[i] : i;
            int last_offset = b_8x8 ? last8[i] : chroma422dc ? offset422[i] : i;
            sink.decision(ctx_sig+sig_offset,1);
            sink.decision(ctx_last+last_offset,0);
            write_level(coefficients[i],node_context);
        } else {
            int sig_offset = b_8x8 ? sig8[i] : chroma422dc ? offset422[i] : i;
            sink.decision(ctx_sig+sig_offset,0);
        }
    }
}

void residual_cbf(CabacSink& sink, MbState& mb, int category, int idx,
                  const std::int32_t* coefficients, bool intra, bool dc,
                  bool b_8x8 = false, bool chroma422dc = false,
                  bool constant_intra = false) {
    int context = cbf_ctxidxinc(mb,category,idx,intra,dc,constant_intra);
    if (nnz_at(mb,scan8(idx))) {
        sink.decision(context,1);
        residual_internal(sink,mb,category,coefficients,b_8x8,chroma422dc);
    } else {
        sink.decision(context,0);
    }
}

void residual_8x8(CabacSink& sink, const MbState& mb, int category,
                  const std::int32_t* coefficients) {
    residual_internal(sink,mb,category,coefficients,true,false);
}

struct NnzOp {
    int plane;
    int backup_index;
    int scan;
};

std::vector<NnzOp> munge_8x8_nnz(MbState& mb, std::array<std::array<int,8>,3>& backup) {
    std::vector<NnzOp> operations;
    auto apply = [&](int plane, int backup_index, int scan) {
        backup[plane][backup_index] = nnz_at(mb,scan);
        nnz_at(mb,scan) = 0;
        operations.push_back({plane,backup_index,scan});
    };
    if ((mb.neighbour_flags & MB_LEFT) && !mb.left_transform_8x8[0] && !(mb.cbp_left&0x1000)) {
        for (int plane = 0; plane < 3; ++plane) {
            apply(plane,0,scan8(plane*16+0)-1);
            apply(plane,1,scan8(plane*16+2)-1);
        }
    }
    if ((mb.neighbour_flags & MB_LEFT) && !mb.left_transform_8x8[1] && !(mb.cbp_left&0x1000)) {
        for (int plane = 0; plane < 3; ++plane) {
            apply(plane,2,scan8(plane*16+8)-1);
            apply(plane,3,scan8(plane*16+10)-1);
        }
    }
    if ((mb.neighbour_flags & MB_TOP) && !mb.top_transform_8x8 && !(mb.cbp_top&0x1000)) {
        for (int plane = 0; plane < 3; ++plane)
            for (int k = 0; k < 4; ++k)
                apply(plane,4+k,scan8(plane*16)-8+k);
    }
    return operations;
}

void restore_8x8_nnz(MbState& mb, const std::array<std::array<int,8>,3>& backup,
                     const std::vector<NnzOp>& operations) {
    for (const NnzOp& op : operations) nnz_at(mb,op.scan) = backup[op.plane][op.backup_index];
}

void macroblock_write(CabacSink& sink, MbState& mb) {
    const int type = mb.mb_type;
    bool chroma = mb.has_chroma();
    if (mb.slice_type == SLICE_TYPE_P) header_p(sink,mb,type,chroma);
    else if (mb.slice_type == SLICE_TYPE_B) header_b(sink,mb,type,chroma);
    else if (mb.slice_type == SLICE_TYPE_I) header_i(sink,mb,type,SLICE_TYPE_I,chroma);
    else fail("invalid CABAC slice type");

    if (type != I_16x16) {
        cbp_luma(sink,mb);
        if (chroma) cbp_chroma(sink,mb);
    }
    if (transform_8x8_allowed(mb) && mb.cbp_luma) transform_size(sink,mb);

    if (mb.cbp_luma || (chroma && mb.cbp_chroma) || type == I_16x16) {
        bool intra = is_intra(type);
        qp_delta(sink,mb);
        if (type == I_16x16) {
            for (int plane = 0; plane < mb.plane_count(); ++plane) {
                residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_DC][plane],LUMA_DC+plane,
                             mb.luma16_dc[plane].data(),true,true);
                if (mb.cbp_luma) {
                    for (int i = plane*16; i < plane*16+16; ++i)
                        residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_AC][plane],i,
                                     mb.luma4[plane][i].data()+1,true,false);
                }
            }
        } else if (mb.transform_8x8) {
            if (mb.plane_count() == 3) {
                std::array<std::array<int,8>,3> backup{};
                std::vector<NnzOp> operations = munge_8x8_nnz(mb,backup);
                for (int plane = 0; plane < 3; ++plane)
                    for (int i = 0; i < 4; ++i) if (mb.cbp_luma & (1<<i))
                        residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_8x8][plane],i*4+plane*16,
                                     mb.luma8[plane][i].data(),intra,false,true,false);
                restore_8x8_nnz(mb,backup,operations);
            } else {
                for (int i = 0; i < 4; ++i) if (mb.cbp_luma & (1<<i))
                    residual_8x8(sink,mb,DCT_LUMA_8x8,mb.luma8[0][i].data());
            }
        } else {
            for (int plane = 0; plane < mb.plane_count(); ++plane)
                for (int i8 = 0; i8 < 4; ++i8) if (mb.cbp_luma & (1<<i8))
                    for (int i = 0; i < 4; ++i) {
                        int idx = i+i8*4+plane*16;
                        residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_4x4][plane],idx,
                                     mb.luma4[plane][idx].data(),intra,false);
                    }
        }

        if (chroma && mb.cbp_chroma) {
            if (mb.chroma_format == CHROMA_422) {
                for (int channel = 0; channel < 2; ++channel)
                    residual_cbf(sink,mb,DCT_CHROMA_DC,CHROMA_DC+channel,
                                 mb.chroma_dc[channel].data(),intra,true,false,true);
            } else {
                for (int channel = 0; channel < 2; ++channel)
                    residual_cbf(sink,mb,DCT_CHROMA_DC,CHROMA_DC+channel,
                                 mb.chroma_dc[channel].data(),intra,true);
            }
            if (mb.cbp_chroma == 2) {
                int step = 8 << mb.chroma_v_shift();
                for (int i = 16; i < 3*16; i += step)
                    for (int j = i; j < i+4; ++j)
                        residual_cbf(sink,mb,DCT_CHROMA_AC,j,mb.luma4[0][j].data()+1,intra,false);
            }
        }
    }
}

} // namespace cabac
} // namespace

CabacState macroblock_size_cabac(MbState& mb, CabacState cabac) {
    require(!is_skip(mb.mb_type) && mb.mb_type != I_PCM,
            "skip/PCM macroblocks are outside the RDO macroblock writer");
    CabacState result = std::move(cabac);
    CabacSink sink(result);
    cabac::macroblock_write(sink,mb);
    return result;
}

CabacState partition_size_cabac(MbState& mb, CabacState cabac, int i8, int pixel) {
    require(i8 >= 0 && i8 < 4 && pixel >= 0 && pixel < 7, "partition arguments");
    CabacState result = std::move(cabac);
    CabacSink sink(result);
    if (mb.mb_type == P_8x8) {
        cabac::mvd_8x8(sink,mb,i8);
        cabac::subpartition_p(sink,mb.sub_partition[i8]);
    } else if (mb.mb_type == P_L0) {
        cabac::mvd(sink,mb,0,4*i8,4-(mb.partition == D_8x16),(mb.partition == D_8x16 ? 4 : 2));
    } else if (mb.mb_type > B_DIRECT && mb.mb_type < B_8x8) {
        if (mb_type_list[mb.mb_type][0][!!i8])
            cabac::mvd(sink,mb,0,4*i8,4-(mb.partition == D_8x16),(mb.partition == D_8x16 ? 4 : 2));
        if (mb_type_list[mb.mb_type][1][!!i8])
            cabac::mvd(sink,mb,1,4*i8,4-(mb.partition == D_8x16),(mb.partition == D_8x16 ? 4 : 2));
    } else {
        if (partition_listx[0][mb.sub_partition[i8]]) cabac::mvd(sink,mb,0,4*i8,2,2);
        if (partition_listx[1][mb.sub_partition[i8]]) cabac::mvd(sink,mb,1,4*i8,2,2);
    }
    for (int j = pixel < PIXEL_8x8; j >= 0; --j) {
        if (mb.cbp_luma & (1<<i8)) {
            if (mb.transform_8x8) {
                if (mb.plane_count() == 3) {
                    for (int plane = 0; plane < 3; ++plane)
                        cabac::residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_8x8][plane],i8*4+plane*16,
                                            mb.luma8[plane][i8].data(),false,false,true,false,true);
                } else {
                    cabac::residual_8x8(sink,mb,DCT_LUMA_8x8,mb.luma8[0][i8].data());
                }
            } else {
                for (int plane = 0; plane < mb.plane_count(); ++plane)
                    for (int i4 = 0; i4 < 4; ++i4) {
                        int idx = i4+i8*4+plane*16;
                        cabac::residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_4x4][plane],idx,
                                            mb.luma4[plane][idx].data(),false,false,false,false,true);
                    }
            }
        }
        if (mb.cbp_chroma) {
            if (mb.chroma_format == CHROMA_422) {
                int offset = (5*i8)&0x09;
                for (int idx : {16+offset,18+offset,32+offset,34+offset})
                    cabac::residual_cbf(sink,mb,DCT_CHROMA_AC,idx,mb.luma4[0][idx].data()+1,false,false,false,false,true);
            } else {
                cabac::residual_cbf(sink,mb,DCT_CHROMA_AC,16+i8,mb.luma4[0][16+i8].data()+1,false,false,false,false,true);
                cabac::residual_cbf(sink,mb,DCT_CHROMA_AC,32+i8,mb.luma4[0][32+i8].data()+1,false,false,false,false,true);
            }
        }
        i8 += pixel_height[pixel] >> 3;
    }
    return result;
}

CabacState subpartition_size_cabac(MbState& mb, CabacState cabac, int i4, int pixel) {
    require(i4 >= 0 && i4 < 16 && pixel >= 0 && pixel < 7, "subpartition arguments");
    CabacState result = std::move(cabac);
    CabacSink sink(result);
    bool is_8x4 = pixel == PIXEL_8x4;
    if (pixel == PIXEL_4x4) cabac::mvd(sink,mb,0,i4,1,1);
    else cabac::mvd(sink,mb,0,i4,1+is_8x4,2-is_8x4);
    for (int plane = 0; plane < mb.plane_count(); ++plane) {
        int idx = plane*16+i4;
        cabac::residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_4x4][plane],idx,
                            mb.luma4[plane][idx].data(),false,false,false,false,true);
        if (pixel != PIXEL_4x4) {
            idx = plane*16+i4+2-is_8x4;
            cabac::residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_4x4][plane],idx,
                                mb.luma4[plane][idx].data(),false,false,false,false,true);
        }
    }
    return result;
}

CabacState partition_i8x8_size_cabac(MbState& mb, CabacState cabac, int i8, int mode) {
    require(i8 >= 0 && i8 < 4, "i8x8 index");
    CabacState result = std::move(cabac);
    CabacSink sink(result);
    cabac::intra4x4_pred_mode(sink,mb.intra4x4_pred[4*i8],fix4x4(mode));
    cabac::cbp_luma(sink,mb);
    if (mb.cbp_luma & (1<<i8)) {
        if (mb.plane_count() == 3) {
            for (int plane = 0; plane < 3; ++plane)
                cabac::residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_8x8][plane],i8*4+plane*16,
                                    mb.luma8[plane][i8].data(),true,false,true,false,true);
        } else {
            cabac::residual_8x8(sink,mb,DCT_LUMA_8x8,mb.luma8[0][i8].data());
        }
    }
    return result;
}

CabacState partition_i4x4_size_cabac(MbState& mb, CabacState cabac, int i4, int mode) {
    require(i4 >= 0 && i4 < 16, "i4x4 index");
    CabacState result = std::move(cabac);
    CabacSink sink(result);
    cabac::intra4x4_pred_mode(sink,mb.intra4x4_pred[i4],fix4x4(mode));
    for (int plane = 0; plane < mb.plane_count(); ++plane) {
        int idx = plane*16+i4;
        cabac::residual_cbf(sink,mb,ctx_cat_plane[DCT_LUMA_4x4][plane],idx,
                            mb.luma4[plane][idx].data(),true,false,false,false,true);
    }
    return result;
}

CabacState chroma_size_cabac(MbState& mb, CabacState cabac) {
    CabacState result = std::move(cabac);
    CabacSink sink(result);
    cabac::intra_chroma_pred_mode(sink,mb);
    cabac::cbp_chroma(sink,mb);
    if (mb.cbp_chroma) {
        if (mb.chroma_format == CHROMA_422) {
            for (int channel = 0; channel < 2; ++channel)
                cabac::residual_cbf(sink,mb,DCT_CHROMA_DC,CHROMA_DC+channel,
                                    mb.chroma_dc[channel].data(),true,true,false,true,true);
        } else {
            for (int channel = 0; channel < 2; ++channel)
                cabac::residual_cbf(sink,mb,DCT_CHROMA_DC,CHROMA_DC+channel,
                                    mb.chroma_dc[channel].data(),true,true,false,false,true);
        }
        if (mb.cbp_chroma == 2) {
            int step = 8 << mb.chroma_v_shift();
            for (int i = 16; i < 3*16; i += step)
                for (int j = i; j < i+4; ++j)
                    cabac::residual_cbf(sink,mb,DCT_CHROMA_AC,j,mb.luma4[0][j].data()+1,true,false);
        }
    }
    return result;
}

int lambda2_for_qp(int qp) {
    qp = std::max(0,std::min(81,qp));
    return x264_rd_tables::lambda2_tab[qp];
}

RdCostResult rd_cost_mb_from_ssd(MbState& mb, CabacState cabac, int lambda2,
                                 std::int64_t ssd, bool use_cabac) {
    RdCostResult result;
    result.cabac = std::move(cabac);
    std::int64_t bit_cost = 0;
    if (is_skip(mb.mb_type)) {
        bit_cost = (static_cast<std::int64_t>(lambda2)+128) >> 8;
    } else if (use_cabac) {
        result.cabac = macroblock_size_cabac(mb,std::move(result.cabac));
        result.f8_bits = result.cabac.f8_bits_encoded;
        require(result.f8_bits >= 0, "negative CABAC fixed-point bit count");
        bit_cost = (static_cast<std::uint64_t>(result.f8_bits)*
                    static_cast<std::uint64_t>(lambda2) + 32768) >> 16;
    } else {
        CavlcResult cavlc_result = macroblock_size_cavlc(mb,false);
        result.bits = cavlc_result.bits;
        bit_cost = (static_cast<std::uint64_t>(result.bits)*
                    static_cast<std::uint64_t>(lambda2) + 128) >> 8;
    }
    result.bit_cost = bit_cost;
    std::int64_t total = ssd + bit_cost;
    result.cost = total > COST_MAX ? COST_MAX : static_cast<int>(total);
    return result;
}

// Public Golomb wrappers.
int bs_size_ue(unsigned int value) { return bs_size_ue_impl(value); }
int bs_size_ue_big(unsigned int value) { return bs_size_ue_big_impl(value); }
int bs_size_se(int value) { return bs_size_se_impl(value); }
int bs_size_te(int x, int value) { return bs_size_te_impl(x,value); }

} // namespace x264_rd
