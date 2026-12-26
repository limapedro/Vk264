#include "rd_pixels.hpp"
#include "rd_pixels_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace rd_pixels {
namespace {

using Block = std::array<std::int32_t, 16>;
using Dc2x2 = std::array<std::int32_t, 4>;
using Blocks4 = std::array<Block, 4>;

constexpr int kCqm4Iy = 0;
constexpr int kCqm4Py = 1;
constexpr int kCqm4Ic = 2;
constexpr int kCqm4Pc = 3;
constexpr int kscan4[16] = {
    0, 4, 1, 2, 5, 8, 12, 9, 6, 3, 7, 10, 13, 14, 11, 15
};
constexpr std::uint8_t kHpelRef0[16] = {
    0, 1, 1, 1, 0, 1, 1, 1, 2, 3, 3, 3, 0, 1, 1, 1
};
constexpr std::uint8_t kHpelRef1[16] = {
    0, 0, 1, 0, 2, 2, 3, 2, 2, 2, 3, 2, 2, 2, 3, 2
};
constexpr std::uint8_t kDecimateTable4[16] = {
    3, 2, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

void require(bool condition, const char* message) {
    if (!condition)
        throw std::invalid_argument(message);
}

int floor_div(int value, int divisor) {
    int quotient = value / divisor;
    const int remainder = value % divisor;
    if (remainder < 0)
        --quotient;
    return quotient;
}

int positive_mod(int value, int divisor) {
    int remainder = value % divisor;
    return remainder < 0 ? remainder + divisor : remainder;
}

// The vendored C target uses arithmetic right shifts for negative signed
// values.  Spell out floor division so the standalone port does not depend on
// the host compiler's implementation-defined signed-shift behavior.
int ashift(int value, int shift) {
    require(shift >= 0 && shift < 31, "signed shift domain");
    if (shift == 0 || value == 0)
        return value;
    const std::int64_t wide = value;
    if (wide >= 0)
        return static_cast<int>(wide >> shift);
    const std::int64_t magnitude = -wide;
    const std::int64_t rounded = (magnitude + ((std::int64_t{1} << shift) - 1)) >> shift;
    return -static_cast<int>(rounded);
}

int clip8(int value) {
    return value < 0 ? 0 : value > 255 ? 255 : value;
}

std::uint32_t coefficient_magnitude(std::int32_t value) {
    return value > 0 ? static_cast<std::uint32_t>(value)
                     : static_cast<std::uint32_t>(-static_cast<std::int64_t>(value));
}

int div_round_positive(int numerator, int denominator) {
    return (numerator + (denominator >> 1)) / denominator;
}

int shift_quant_scale(int value, int shift) {
    // SHIFT(x,s) in common/set.c.  All inputs here are positive.
    if (shift <= 0)
        return value << -shift;
    return (value + (1 << (shift - 1))) >> shift;
}

void validate_storage(const Plane& plane, const char* name) {
    require(plane.width > 0 && plane.height > 0, name);
    require(plane.padding >= 0, "plane padding must be nonnegative");
    require(plane.stride >= plane.allocated_width(), "plane stride is too small");
    const std::size_t needed = static_cast<std::size_t>(plane.stride) *
                               static_cast<std::size_t>(plane.allocated_height());
    require(plane.pixels.size() >= needed, "plane storage is too small");
}

void validate_source(const Plane& plane, int width, int height, const char* name) {
    require(plane.width == width && plane.height == height && plane.padding == 0,
            "source planes must be unpadded 16x16/8x8 images");
    validate_storage(plane, name);
}

void validate_input(const P16Input& input, bool check_qp) {
    validate_source(input.source_y, 16, 16, "source_y");
    validate_source(input.source_u, 8, 8, "source_u");
    validate_source(input.source_v, 8, 8, "source_v");
    require(!input.references.empty() && input.references.size() <= 3,
            "P16 supports one to three references");
    require(input.reference >= 0 &&
            input.reference < static_cast<int>(input.references.size()),
            "P16 reference index is out of range");
    if (check_qp)
        require(input.qp >= 0 && input.qp <= 51, "P16 QP must be in 0..51");
    const Reference& ref = input.references[input.reference];
    validate_storage(ref.y, "reference_y");
    validate_storage(ref.u, "reference_u");
    validate_storage(ref.v, "reference_v");
}

std::int32_t horizontal_tap(const Plane& ref, int x, int y) {
    return static_cast<std::int32_t>(ref.at(x - 2, y)) +
           static_cast<std::int32_t>(ref.at(x + 3, y)) -
           5 * (static_cast<int>(ref.at(x - 1, y)) +
                static_cast<int>(ref.at(x + 2, y))) +
           20 * (static_cast<int>(ref.at(x, y)) +
                 static_cast<int>(ref.at(x + 1, y)));
}

std::int32_t vertical_tap_raw(const Plane& ref, int x, int y) {
    return static_cast<std::int32_t>(ref.at(x, y - 2)) +
           static_cast<std::int32_t>(ref.at(x, y + 3)) -
           5 * (static_cast<int>(ref.at(x, y - 1)) +
                static_cast<int>(ref.at(x, y + 2))) +
           20 * (static_cast<int>(ref.at(x, y)) +
                 static_cast<int>(ref.at(x, y + 1)));
}

std::uint8_t horizontal_half(const Plane& ref, int x, int y) {
    return static_cast<std::uint8_t>(clip8(ashift(horizontal_tap(ref, x, y) + 16, 5)));
}

std::uint8_t vertical_half(const Plane& ref, int x, int y) {
    return static_cast<std::uint8_t>(clip8(ashift(vertical_tap_raw(ref, x, y) + 16, 5)));
}

std::uint8_t centered_half(const Plane& ref, int x, int y) {
    // hpel_filter stores the unclipped vertical filter in buf, then applies
    // the horizontal TAPFILTER to that buffer with a +512 >> 10 rounding.
    const std::int32_t value =
        vertical_tap_raw(ref, x - 2, y) + vertical_tap_raw(ref, x + 3, y) -
        5 * (vertical_tap_raw(ref, x - 1, y) + vertical_tap_raw(ref, x + 2, y)) +
        20 * (vertical_tap_raw(ref, x, y) + vertical_tap_raw(ref, x + 1, y));
    return static_cast<std::uint8_t>(clip8(ashift(value + 512, 10)));
}

std::uint8_t sample_half(const Plane& ref, int which, int x, int y) {
    switch (which) {
    case 0: return ref.at(x, y);
    case 1: return horizontal_half(ref, x, y);
    case 2: return vertical_half(ref, x, y);
    case 3: return centered_half(ref, x, y);
    default: throw std::logic_error("invalid half-pel plane");
    }
}

void mc_luma(const Plane& ref, MV mv, Plane& dst) {
    require(dst.width == 16 && dst.height == 16 && dst.padding == 0,
            "luma MC destination must be 16x16");
    const int base_x = floor_div(mv.x, 4);
    const int base_y = floor_div(mv.y, 4);
    const int rem_x = positive_mod(mv.x, 4);
    const int rem_y = positive_mod(mv.y, 4);
    const int qpel = (rem_y << 2) + rem_x;

    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const int x1 = base_x + x;
            const int y1 = base_y + y + ((rem_y == 3) ? 1 : 0);
            const int a = sample_half(ref, kHpelRef0[qpel], x1, y1);
            int value = a;
            if (qpel & 5) {
                const int x2 = base_x + x + ((rem_x == 3) ? 1 : 0);
                const int y2 = base_y + y;
                const int b = sample_half(ref, kHpelRef1[qpel], x2, y2);
                value = (a + b + 1) >> 1;
            }
            dst.at(x, y) = static_cast<std::uint8_t>(value);
        }
    }
}

void mc_chroma(const Plane& ref, MV mv, Plane& dst) {
    require(dst.width == 8 && dst.height == 8 && dst.padding == 0,
            "chroma MC destination must be 8x8");
    // For 4:2:0, x264 passes mvx and (2*mvy>>1), which is the same numeric
    // quarter-pel value in mc_chroma's 1/8-chroma-pel coordinate system.
    const int base_x = floor_div(mv.x, 8);
    const int base_y = floor_div(mv.y, 8);
    const int d8x = positive_mod(mv.x, 8);
    const int d8y = positive_mod(mv.y, 8);
    const int ca = (8 - d8x) * (8 - d8y);
    const int cb = d8x * (8 - d8y);
    const int cc = (8 - d8x) * d8y;
    const int cd = d8x * d8y;

    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const int sx = base_x + x;
            const int sy = base_y + y;
            const int p00 = ref.at(sx, sy);
            const int p10 = ref.at(sx + 1, sy);
            const int p01 = ref.at(sx, sy + 1);
            const int p11 = ref.at(sx + 1, sy + 1);
            dst.at(x, y) = static_cast<std::uint8_t>(
                (ca * p00 + cb * p10 + cc * p01 + cd * p11 + 32) >> 6);
        }
    }
}

Block dct4x4(const Block& input) {
    Block d = input;
    Block tmp{};
    for (int i = 0; i < 4; ++i) {
        const int s03 = d[i * 4 + 0] + d[i * 4 + 3];
        const int s12 = d[i * 4 + 1] + d[i * 4 + 2];
        const int d03 = d[i * 4 + 0] - d[i * 4 + 3];
        const int d12 = d[i * 4 + 1] - d[i * 4 + 2];
        tmp[0 * 4 + i] = s03 + s12;
        tmp[1 * 4 + i] = 2 * d03 + d12;
        tmp[2 * 4 + i] = s03 - s12;
        tmp[3 * 4 + i] = d03 - 2 * d12;
    }
    for (int i = 0; i < 4; ++i) {
        const int s03 = tmp[i * 4 + 0] + tmp[i * 4 + 3];
        const int s12 = tmp[i * 4 + 1] + tmp[i * 4 + 2];
        const int d03 = tmp[i * 4 + 0] - tmp[i * 4 + 3];
        const int d12 = tmp[i * 4 + 1] - tmp[i * 4 + 2];
        d[i * 4 + 0] = s03 + s12;
        d[i * 4 + 1] = 2 * d03 + d12;
        d[i * 4 + 2] = s03 - s12;
        d[i * 4 + 3] = d03 - 2 * d12;
    }
    return d;
}

// The 16x16 DC transform is a distinct x264 kernel, not dct4x4 with a
// different scale.  Keep its pairwise operations and final rounding exact.
Block dct4x4_dc(const Block& input) {
    Block d = input;
    Block tmp{};
    for (int i = 0; i < 4; ++i) {
        const int s01 = d[i * 4 + 0] + d[i * 4 + 1];
        const int d01 = d[i * 4 + 0] - d[i * 4 + 1];
        const int s23 = d[i * 4 + 2] + d[i * 4 + 3];
        const int d23 = d[i * 4 + 2] - d[i * 4 + 3];
        tmp[0 * 4 + i] = s01 + s23;
        tmp[1 * 4 + i] = s01 - s23;
        tmp[2 * 4 + i] = d01 - d23;
        tmp[3 * 4 + i] = d01 + d23;
    }
    for (int i = 0; i < 4; ++i) {
        const int s01 = tmp[i * 4 + 0] + tmp[i * 4 + 1];
        const int d01 = tmp[i * 4 + 0] - tmp[i * 4 + 1];
        const int s23 = tmp[i * 4 + 2] + tmp[i * 4 + 3];
        const int d23 = tmp[i * 4 + 2] - tmp[i * 4 + 3];
        d[i * 4 + 0] = ashift(s01 + s23 + 1, 1);
        d[i * 4 + 1] = ashift(s01 - s23 + 1, 1);
        d[i * 4 + 2] = ashift(d01 - d23 + 1, 1);
        d[i * 4 + 3] = ashift(d01 + d23 + 1, 1);
    }
    return d;
}

Block idct4x4_dc(const Block& dct) {
    Block tmp{};
    Block d{};
    for (int i = 0; i < 4; ++i) {
        const int s01 = dct[i * 4 + 0] + dct[i * 4 + 1];
        const int d01 = dct[i * 4 + 0] - dct[i * 4 + 1];
        const int s23 = dct[i * 4 + 2] + dct[i * 4 + 3];
        const int d23 = dct[i * 4 + 2] - dct[i * 4 + 3];
        tmp[0 * 4 + i] = s01 + s23;
        tmp[1 * 4 + i] = s01 - s23;
        tmp[2 * 4 + i] = d01 - d23;
        tmp[3 * 4 + i] = d01 + d23;
    }
    for (int i = 0; i < 4; ++i) {
        const int s01 = tmp[i * 4 + 0] + tmp[i * 4 + 1];
        const int d01 = tmp[i * 4 + 0] - tmp[i * 4 + 1];
        const int s23 = tmp[i * 4 + 2] + tmp[i * 4 + 3];
        const int d23 = tmp[i * 4 + 2] - tmp[i * 4 + 3];
        d[i * 4 + 0] = s01 + s23;
        d[i * 4 + 1] = s01 - s23;
        d[i * 4 + 2] = d01 - d23;
        d[i * 4 + 3] = d01 + d23;
    }
    return d;
}

Block idct4x4_residual(const Block& dct) {
    Block tmp{};
    Block d{};
    for (int i = 0; i < 4; ++i) {
        const int s02 = dct[0 * 4 + i] + dct[2 * 4 + i];
        const int d02 = dct[0 * 4 + i] - dct[2 * 4 + i];
        const int s13 = dct[1 * 4 + i] + ashift(dct[3 * 4 + i], 1);
        const int d13 = ashift(dct[1 * 4 + i], 1) - dct[3 * 4 + i];
        tmp[i * 4 + 0] = s02 + s13;
        tmp[i * 4 + 1] = d02 + d13;
        tmp[i * 4 + 2] = d02 - d13;
        tmp[i * 4 + 3] = s02 - s13;
    }
    for (int i = 0; i < 4; ++i) {
        const int s02 = tmp[0 * 4 + i] + tmp[2 * 4 + i];
        const int d02 = tmp[0 * 4 + i] - tmp[2 * 4 + i];
        const int s13 = tmp[1 * 4 + i] + ashift(tmp[3 * 4 + i], 1);
        const int d13 = ashift(tmp[1 * 4 + i], 1) - tmp[3 * 4 + i];
        d[0 * 4 + i] = ashift(s02 + s13 + 32, 6);
        d[1 * 4 + i] = ashift(d02 + d13 + 32, 6);
        d[2 * 4 + i] = ashift(d02 - d13 + 32, 6);
        d[3 * 4 + i] = ashift(s02 - s13 + 32, 6);
    }
    return d;
}

Block scan4(const Block& natural) {
    Block scanned{};
    for (int i = 0; i < 16; ++i)
        scanned[i] = natural[kscan4[i]];
    return scanned;
}

Dc2x2 scan2x2(const Dc2x2& natural) {
    // zigzag_scan_2x2_dc in encoder/macroblock.c.
    return {natural[0], natural[2], natural[1], natural[3]};
}

Block residual_block(const Plane& source, const Plane& prediction, int x, int y) {
    Block residual{};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            residual[row * 4 + col] =
                static_cast<int>(source.at(x + col, y + row)) -
                static_cast<int>(prediction.at(x + col, y + row));
    return residual;
}

Blocks4 make_blocks_8x8(const Plane& source, const Plane& prediction, int x, int y) {
    Blocks4 blocks{};
    for (int i = 0; i < 4; ++i) {
        const int bx = x + (i & 1) * 4;
        const int by = y + (i >> 1) * 4;
        blocks[i] = dct4x4(residual_block(source, prediction, bx, by));
    }
    return blocks;
}

std::array<Block, 16> make_blocks_16x16(const Plane& source, const Plane& prediction) {
    std::array<Block, 16> blocks{};
    // sub16x16_dct is 8x8-group-major: TL, TR, BL, BR, with raster 4x4
    // blocks inside each group.  This is not a simple 16-block raster.
    for (int group = 0; group < 4; ++group) {
        const int gx = (group & 1) * 8;
        const int gy = (group >> 1) * 8;
        for (int local = 0; local < 4; ++local) {
            const int idx = group * 4 + local;
            const int bx = gx + (local & 1) * 4;
            const int by = gy + (local >> 1) * 4;
            blocks[idx] = dct4x4(residual_block(source, prediction, bx, by));
        }
    }
    return blocks;
}

void add4x4_idct(Plane& dst, int x, int y, const Block& dct) {
    const Block residual = idct4x4_residual(dct);
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            const int old = dst.at(x + col, y + row);
            dst.at(x + col, y + row) = static_cast<std::uint8_t>(
                clip8(static_cast<int>(old) + residual[row * 4 + col]));
        }
}

void add8x8_idct(Plane& dst, int x, int y, const Blocks4& blocks) {
    for (int i = 0; i < 4; ++i)
        add4x4_idct(dst, x + (i & 1) * 4, y + (i >> 1) * 4, blocks[i]);
}

void add4x4_idct_dc(Plane& dst, int x, int y, int dc) {
    dc = ashift(dc + 32, 6);
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            const int old = dst.at(x + col, y + row);
            dst.at(x + col, y + row) = static_cast<std::uint8_t>(clip8(old + dc));
        }
}

void add8x8_idct_dc(Plane& dst, int x, int y, const Dc2x2& dc) {
    for (int i = 0; i < 4; ++i)
        add4x4_idct_dc(dst, x + (i & 1) * 4, y + (i >> 1) * 4, dc[i]);
}

Dc2x2 dct2x2dc(Blocks4& blocks) {
    const int d0 = blocks[0][0] + blocks[1][0];
    const int d1 = blocks[2][0] + blocks[3][0];
    const int d2 = blocks[0][0] - blocks[1][0];
    const int d3 = blocks[2][0] - blocks[3][0];
    Dc2x2 dc{{d0 + d1, d0 - d1, d2 + d3, d2 - d3}};
    for (Block& block : blocks)
        block[0] = 0;
    return dc;
}

struct QuantTables {
    int dequant[4][6][16]{};
    int mf[4][52][16]{};
    int bias[4][52][16]{};

    QuantTables() {
        static constexpr int dequant_scale[6][3] = {
            {10, 13, 16}, {11, 14, 18}, {13, 16, 20},
            {14, 18, 23}, {16, 20, 25}, {18, 23, 29}
        };
        static constexpr int quant_scale[6][3] = {
            {13107, 8066, 5243}, {11916, 7490, 4660},
            {10082, 6554, 4194}, {9362, 5825, 3647},
            {8192, 5243, 3355}, {7282, 4559, 2893}
        };
        // x264's default flat CQM has scaling_list=16.  The default deadzone
        // entries are {21,11,21,11} for IY, PY, IC, PC respectively.
        static constexpr int deadzone[4] = {21, 11, 21, 11};
        for (int q = 0; q < 6; ++q) {
            for (int i = 0; i < 16; ++i) {
                const int j = (i & 1) + ((i >> 2) & 1);
                for (int cat = 0; cat < 4; ++cat) {
                    dequant[cat][q][i] = dequant_scale[q][j] * 16;
                }
            }
        }
        for (int cat = 0; cat < 4; ++cat) {
            for (int qp = 0; qp <= 51; ++qp) {
                for (int i = 0; i < 16; ++i) {
                    const int j = (i & 1) + ((i >> 2) & 1);
                    const int base = quant_scale[qp % 6][j];
                    const int m = shift_quant_scale(base, qp / 6 - 1);
                    mf[cat][qp][i] = m;
                    if (m != 0) {
                        bias[cat][qp][i] = std::min(
                            div_round_positive(deadzone[cat] << 10, m),
                            32768 / m);
                    }
                }
            }
        }
    }
};

const QuantTables& quant_tables() {
    static const QuantTables tables;
    return tables;
}

bool quant_values(std::int32_t* coefficients, int count, int mf, int bias) {
    bool nonzero = false;
    for (int i = 0; i < count; ++i) {
        const std::int32_t coefficient = coefficients[i];
        const std::uint32_t magnitude = coefficient_magnitude(coefficient);
        const std::uint32_t product =
            (static_cast<std::uint32_t>(bias) + magnitude) *
            static_cast<std::uint32_t>(mf);
        const std::int32_t quantized = static_cast<std::int32_t>(product >> 16);
        coefficients[i] = coefficient > 0 ? quantized : -quantized;
        nonzero = nonzero || coefficients[i] != 0;
    }
    return nonzero;
}

bool quant_block_impl(Block& block, int qp, int category) {
    const QuantTables& tables = quant_tables();
    bool nonzero = false;
    for (int i = 0; i < 16; ++i) {
        const std::int32_t coefficient = block[i];
        const std::uint32_t magnitude = coefficient_magnitude(coefficient);
        const std::uint32_t product =
            (static_cast<std::uint32_t>(tables.bias[category][qp][i]) + magnitude) *
            static_cast<std::uint32_t>(tables.mf[category][qp][i]);
        const std::int32_t quantized = static_cast<std::int32_t>(product >> 16);
        block[i] = coefficient > 0 ? quantized : -quantized;
        nonzero = nonzero || block[i] != 0;
    }
    return nonzero;
}

bool quant_dc(Dc2x2& dc, int qp, int category = kCqm4Pc) {
    const QuantTables& tables = quant_tables();
    const int mf = tables.mf[category][qp][0] >> 1;
    const int bias = tables.bias[category][qp][0] << 1;
    return quant_values(dc.data(), 4, mf, bias);
}

void dequant_block(Block& block, int qp, int category) {
    const QuantTables& tables = quant_tables();
    const int qbits = qp / 6 - 4;
    for (int i = 0; i < 16; ++i) {
        const int product = block[i] * tables.dequant[category][qp % 6][i];
        if (qbits >= 0)
            block[i] = product * (1 << qbits);
        else
            block[i] = ashift(product + (1 << (-qbits - 1)), -qbits);
    }
}

void dequant_dc(Block& block, int qp, int category) {
    const QuantTables& tables = quant_tables();
    const int qbits = qp / 6 - 6;
    if (qbits >= 0) {
        const int multiplier = tables.dequant[category][qp % 6][0] << qbits;
        for (int& coefficient : block)
            coefficient *= multiplier;
    } else {
        const int multiplier = tables.dequant[category][qp % 6][0];
        const int rounding = 1 << (-qbits - 1);
        for (int& coefficient : block)
            coefficient = ashift(coefficient * multiplier + rounding, -qbits);
    }
}

int decimate_score(const std::int32_t* coefficients, int count) {
    int index = count - 1;
    while (index >= 0 && coefficients[index] == 0)
        --index;
    int score = 0;
    while (index >= 0) {
        const std::uint32_t level = static_cast<std::uint32_t>(coefficients[index--] + 1);
        if (level > 2)
            return 9;
        int run = 0;
        while (index >= 0 && coefficients[index] == 0) {
            --index;
            ++run;
        }
        score += kDecimateTable4[run];
    }
    return score;
}

int nnz_at(const x264_rd::MbState& mb, int index) {
    return mb.nnz[x264_rd::cache_index(x264_rd::scan8(index))];
}

void set_nnz(x264_rd::MbState& mb, int index, int value) {
    mb.nnz[x264_rd::cache_index(x264_rd::scan8(index))] = value;
}

void clear_luma_nnz(x264_rd::MbState& mb) {
    for (int i = 0; i < 16; ++i)
        set_nnz(mb, i, 0);
}

void store_8x8_nnz(x264_rd::MbState& mb, int group, int value) {
    for (int local = 0; local < 4; ++local)
        set_nnz(mb, group * 4 + local, value);
}

void clear_chroma_ac_nnz(x264_rd::MbState& mb, int channel) {
    for (int local = 0; local < 4; ++local)
        set_nnz(mb, 16 + channel * 16 + local, 0);
}

void copy_scanned_block(x264_rd::MbState& mb, int index, const Block& scanned) {
    for (int i = 0; i < 16; ++i)
        mb.luma4[0][index][i] = scanned[i];
}

void copy_scanned_dc(x264_rd::MbState& mb, int channel, const Dc2x2& scanned) {
    mb.chroma_dc[channel].fill(0);
    for (int i = 0; i < 4; ++i)
        mb.chroma_dc[channel][i] = scanned[i];
}

int chroma_dmf(int qp, int category = kCqm4Pc) {
    const QuantTables& tables = quant_tables();
    return tables.dequant[category][qp % 6][0] << (qp / 6);
}

Dc2x2 optimize_idct_dequant_2x2(const Dc2x2& dc, int dmf) {
    const int d0 = dc[0] + dc[1];
    const int d1 = dc[2] + dc[3];
    const int d2 = dc[0] - dc[1];
    const int d3 = dc[2] - dc[3];
    return {
        ashift((d0 + d1) * dmf, 5) + 32,
        ashift((d0 - d1) * dmf, 5) + 32,
        ashift((d2 + d3) * dmf, 5) + 32,
        ashift((d2 - d3) * dmf, 5) + 32
    };
}

bool optimize_chroma_round(const Dc2x2& reference, const Dc2x2& dc, int dmf) {
    const Dc2x2 out = optimize_idct_dequant_2x2(dc, dmf);
    int sum = 0;
    for (int i = 0; i < 4; ++i)
        sum |= reference[i] ^ out[i];
    return ashift(sum, 6) != 0;
}

bool optimize_chroma_dc(Dc2x2& dc, int qp, int category = kCqm4Pc) {
    const int dmf = chroma_dmf(qp, category);
    if (dmf > 32 * 64)
        return true;
    const Dc2x2 original = optimize_idct_dequant_2x2(dc, dmf);
    int sum = 0;
    for (int value : original)
        sum |= value;
    if (ashift(sum, 6) == 0)
        return false;

    bool changed = false;
    for (int coefficient = 3; coefficient >= 0; --coefficient) {
        int level = dc[coefficient];
        const int sign = level < 0 ? -1 : 1;
        while (level != 0) {
            dc[coefficient] = level - sign;
            if (optimize_chroma_round(original, dc, dmf)) {
                changed = true;
                dc[coefficient] = level;
                break;
            }
            level -= sign;
        }
    }
    return changed;
}

Dc2x2 idct_dequant_2x2_dconly(const Dc2x2& dc, int qp, int category = kCqm4Pc) {
    const int dmf = chroma_dmf(qp, category);
    const int d0 = dc[0] + dc[1];
    const int d1 = dc[2] + dc[3];
    const int d2 = dc[0] - dc[1];
    const int d3 = dc[2] - dc[3];
    return {
        ashift((d0 + d1) * dmf, 5),
        ashift((d0 - d1) * dmf, 5),
        ashift((d2 + d3) * dmf, 5),
        ashift((d2 - d3) * dmf, 5)
    };
}

void idct_dequant_2x2_dc_to_blocks(const Dc2x2& dc, int qp, Blocks4& blocks,
                                   int category = kCqm4Pc) {
    const Dc2x2 reconstructed = idct_dequant_2x2_dconly(dc, qp, category);
    for (int i = 0; i < 4; ++i)
        blocks[i][0] = reconstructed[i];
}

std::int64_t ssd_plane(const Plane& source, const Plane& reconstructed,
                       int width, int height) {
    std::int64_t sum = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::int64_t difference =
                static_cast<int>(source.at(x, y)) -
                static_cast<int>(reconstructed.at(x, y));
            sum += difference * difference;
        }
    }
    return sum;
}

std::int64_t chroma_var2(const Plane& source_u, const Plane& prediction_u,
                         const Plane& source_v, const Plane& prediction_v,
                         std::int64_t ssd[2]) {
    std::int64_t sum_u = 0, sum_v = 0, square_u = 0, square_v = 0;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const int diff_u = static_cast<int>(source_u.at(x, y)) -
                               static_cast<int>(prediction_u.at(x, y));
            const int diff_v = static_cast<int>(source_v.at(x, y)) -
                               static_cast<int>(prediction_v.at(x, y));
            sum_u += diff_u;
            sum_v += diff_v;
            square_u += static_cast<std::int64_t>(diff_u) * diff_u;
            square_v += static_cast<std::int64_t>(diff_v) * diff_v;
        }
    }
    ssd[0] = square_u;
    ssd[1] = square_v;
    return square_u - ((sum_u * sum_u) >> 6) +
           square_v - ((sum_v * sum_v) >> 6);
}

x264_rd::MbState make_mb_state(const P16Input& input) {
    x264_rd::MbState mb = input.initial_mb ? *input.initial_mb : x264_rd::MbState{};
    if (!input.initial_mb)
        mb.nnz = input.initial_nnz;
    // x264 clears the current macroblock's NNZ entries before encoding;
    // initial_nnz/initial_mb supply only the surrounding cache/history state.
    for (int block = 0; block < 48; ++block)
        set_nnz(mb, block, 0);
    set_nnz(mb, x264_rd::LUMA_DC, 0);
    set_nnz(mb, x264_rd::CHROMA_DC + 0, 0);
    set_nnz(mb, x264_rd::CHROMA_DC + 1, 0);
    mb.slice_type = x264_rd::SLICE_TYPE_P;
    mb.mb_type = x264_rd::P_L0;
    mb.partition = x264_rd::D_16x16;
    mb.fref[0] = static_cast<int>(input.references.size());
    mb.fref[1] = 1;
    for (int block = 0; block < 16; ++block)
        mb.ref[0][x264_rd::cache_index(x264_rd::scan8(block))] = input.reference;
    mb.mvd[0][0][0] = input.mv.x - input.mvp.x;
    mb.mvd[0][0][1] = input.mv.y - input.mvp.y;
    mb.qp = input.qp;
    if (!input.initial_mb) {
        mb.last_qp = input.qp;
        mb.last_dqp = 0;
        mb.cbp_left = -1;
        mb.cbp_top = -1;
    }
    mb.chroma_format = x264_rd::CHROMA_420;
    mb.profile_idc = x264_rd::PROFILE_HIGH;
    mb.transform_8x8 = false;
    mb.pps_transform_8x8_mode = false;
    return mb;
}

void encode_luma(const Plane& source, Plane& reconstruction,
                 x264_rd::MbState& mb, int qp, P16RdResult& result) {
    auto blocks = make_blocks_16x16(source, reconstruction);
    int decimate_mb = 0;
    int plane_cbp = 0;
    bool any_nonzero = false;
    bool any_group_suppressed = false;

    for (int group = 0; group < 4; ++group) {
        int group_score = 0;
        int mask = 0;
        for (int local = 0; local < 4; ++local) {
            const int index = group * 4 + local;
            if (!quant_block_impl(blocks[index], qp, kCqm4Py))
                continue;
            mask |= 1 << local;
            any_nonzero = true;
            const Block scanned = scan4(blocks[index]);
            copy_scanned_block(mb, index, scanned);
            dequant_block(blocks[index], qp, kCqm4Py);
            if (group_score < 6)
                group_score += decimate_score(scanned.data(), 16);
            set_nnz(mb, index, 1);
        }
        if (mask != 0) {
            decimate_mb += group_score;
            if (group_score < 4) {
                store_8x8_nnz(mb, group, 0);
                any_group_suppressed = true;
            } else {
                plane_cbp |= 1 << group;
            }
        }
    }

    if (decimate_mb < 6) {
        plane_cbp = 0;
        clear_luma_nnz(mb);
        if (any_nonzero)
            any_group_suppressed = true;
    } else {
        mb.cbp_luma |= plane_cbp;
        for (int group = 0; group < 4; ++group) {
            if (!(plane_cbp & (1 << group)))
                continue;
            Blocks4 group_blocks{{blocks[group * 4 + 0], blocks[group * 4 + 1],
                                  blocks[group * 4 + 2], blocks[group * 4 + 3]}};
            add8x8_idct(reconstruction, (group & 1) * 8, (group >> 1) * 8, group_blocks);
        }
    }
    result.luma_decimated = any_group_suppressed;
}

void encode_chroma_channel(const Plane& source, Plane& reconstruction, int channel,
                           int qp, x264_rd::MbState& mb, bool& any_ac, bool& any_dc,
                           int category, bool decimate) {
    Blocks4 blocks = make_blocks_8x8(source, reconstruction, 0, 0);
    Dc2x2 dc = dct2x2dc(blocks);
    int decimate_score_value = decimate ? 0 : 7;
    int ac_mask = 0;

    for (int local = 0; local < 4; ++local) {
        if (!quant_block_impl(blocks[local], qp, category))
            continue;
        ac_mask |= 1 << local;
        const int index = 16 + channel * 16 + local;
        const Block scanned = scan4(blocks[local]);
        copy_scanned_block(mb, index, scanned);
        dequant_block(blocks[local], qp, category);
        if (decimate_score_value < 7)
            decimate_score_value += decimate_score(scanned.data() + 1, 15);
        set_nnz(mb, index, 1);
    }

    const bool nonzero_dc = quant_dc(dc, qp, category);
    set_nnz(mb, x264_rd::CHROMA_DC + channel, nonzero_dc ? 1 : 0);

    if (decimate_score_value < 7 || ac_mask == 0) {
        clear_chroma_ac_nnz(mb, channel);
        if (!nonzero_dc)
            return;
        if (!optimize_chroma_dc(dc, qp, category)) {
            set_nnz(mb, x264_rd::CHROMA_DC + channel, 0);
            return;
        }
        copy_scanned_dc(mb, channel, scan2x2(dc));
        const Dc2x2 reconstructed = idct_dequant_2x2_dconly(dc, qp, category);
        add8x8_idct_dc(reconstruction, 0, 0, reconstructed);
        any_dc = true;
        return;
    }

    any_ac = true;
    if (nonzero_dc) {
        copy_scanned_dc(mb, channel, scan2x2(dc));
        idct_dequant_2x2_dc_to_blocks(dc, qp, blocks, category);
        any_dc = true;
    }
    add8x8_idct(reconstruction, 0, 0, blocks);
}

void encode_chroma(const Plane& source_u, const Plane& source_v,
                   Plane& reconstruction_u, Plane& reconstruction_v,
                   x264_rd::MbState& mb, int qp, P16RdResult& result,
                   bool inter = true) {
    std::int64_t prediction_ssd[2] = {0, 0};
    const std::int64_t variance = chroma_var2(
        source_u, reconstruction_u, source_v, reconstruction_v, prediction_ssd);
    const int threshold = (x264_rd::lambda2_for_qp(qp) + 32) >> 6;

    // Non-trellis inter chroma early termination in encoder/macroblock.c.
    if (inter && qp >= 18 && variance < static_cast<std::int64_t>(threshold) * 4) {
        result.chroma_early_terminated = true;
        set_nnz(mb, x264_rd::CHROMA_DC + 0, 0);
        set_nnz(mb, x264_rd::CHROMA_DC + 1, 0);
        bool encoded_dc = false;
        for (int channel = 0; channel < 2; ++channel) {
            if (prediction_ssd[channel] <= threshold)
                continue;
            const Plane& source = channel == 0 ? source_u : source_v;
            Plane& reconstruction = channel == 0 ? reconstruction_u : reconstruction_v;
            Blocks4 blocks = make_blocks_8x8(source, reconstruction, 0, 0);
            Dc2x2 dc = dct2x2dc(blocks);
            if (!quant_dc(dc, qp) || !optimize_chroma_dc(dc, qp))
                continue;
            set_nnz(mb, x264_rd::CHROMA_DC + channel, 1);
            copy_scanned_dc(mb, channel, scan2x2(dc));
            const Dc2x2 reconstructed = idct_dequant_2x2_dconly(dc, qp);
            add8x8_idct_dc(reconstruction, 0, 0, reconstructed);
            encoded_dc = true;
        }
        // This branch returns before the normal CBP accumulation in the C
        // source; its i_cbp_chroma value is therefore 0 or 1 (DC only).
        mb.cbp_chroma = encoded_dc ? 1 : 0;
        result.chroma_dc_only = encoded_dc;
        return;
    }

    bool any_ac = false;
    bool any_dc = false;
    const int category = inter ? kCqm4Pc : kCqm4Ic;
    encode_chroma_channel(source_u, reconstruction_u, 0, qp, mb, any_ac, any_dc,
                          category, inter);
    encode_chroma_channel(source_v, reconstruction_v, 1, qp, mb, any_ac, any_dc,
                          category, inter);

    // Preserve the snapshot's += (DC flags | AC flag) expression.  It yields
    // 0=none, 1=DC only, 2=AC present (with or without DC).
    int cbp_chroma = any_ac ? 1 : 0;
    cbp_chroma += ((any_dc ? 1 : 0) | cbp_chroma);
    mb.cbp_chroma = cbp_chroma;
    result.chroma_dc_only = cbp_chroma == 1;
}

constexpr int kBlockIdxX[16] = {
    0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3
};
constexpr int kBlockIdxY[16] = {
    0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3
};
constexpr int kBlockIdxXy1d[16] = {
    0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15
};

x264_rd::MbState make_intra_mb_state(const IntraInput& input) {
    x264_rd::MbState mb = input.initial_mb ? *input.initial_mb : x264_rd::MbState{};
    if (!input.initial_mb) {
        // macroblock_cache_load marks every unavailable neighbour as 0x80;
        // the current MB's entries are cleared below.
        mb.nnz.fill(0x80);
        mb.intra4x4_cache.fill(-1);
        mb.cbp_left = -1;
        mb.cbp_top = -1;
        mb.last_qp = input.qp;
        mb.last_dqp = 0;
        mb.prev_mb_type = x264_rd::I_4x4;
        mb.prev_cbp = 0;
        mb.neighbour_flags = 0;
        mb.left_mb_type = x264_rd::I_4x4;
        mb.top_mb_type = x264_rd::I_4x4;
    }
    mb.slice_type = x264_rd::SLICE_TYPE_I;
    mb.mb_type = input.type == IntraType::I16x16 ? x264_rd::I_16x16 : x264_rd::I_4x4;
    mb.partition = x264_rd::D_16x16;
    mb.qp = input.qp;
    mb.fref[0] = 1;
    mb.fref[1] = 1;
    mb.transform_8x8 = false;
    mb.pps_transform_8x8_mode = false;
    mb.chroma_format = x264_rd::CHROMA_420;
    mb.profile_idc = x264_rd::PROFILE_HIGH;
    mb.cbp_luma = 0;
    mb.cbp_chroma = 0;
    mb.cbp = 0;
    for (int block = 0; block < 48; ++block)
        set_nnz(mb, block, 0);
    set_nnz(mb, x264_rd::LUMA_DC, 0);
    set_nnz(mb, x264_rd::CHROMA_DC + 0, 0);
    set_nnz(mb, x264_rd::CHROMA_DC + 1, 0);
    for (auto& plane : mb.luma4)
        for (auto& block : plane)
            block.fill(0);
    for (auto& plane : mb.luma8)
        for (auto& block : plane)
            block.fill(0);
    for (auto& plane : mb.luma16_dc)
        plane.fill(0);
    for (auto& plane : mb.chroma_dc)
        plane.fill(0);
    mb.intra16x16_pred_mode = input.intra16x16_pred_mode;
    mb.chroma_pred_mode = input.chroma_pred_mode;
    mb.intra4x4_pred = input.intra4x4_pred;
    mb.intra4x4_mode = input.intra4x4_mode;
    return mb;
}

void encode_i16_luma(const Plane& source, const Plane& prediction, Plane& reconstruction,
                     x264_rd::MbState& mb, int qp, P16RdResult& result) {
    reconstruction = prediction;
    std::array<Block, 16> blocks = make_blocks_16x16(source, prediction);
    Block dc{};
    for (int index = 0; index < 16; ++index) {
        dc[kBlockIdxXy1d[index]] = blocks[index][0];
        blocks[index][0] = 0;
    }

    int decimate_score_value = 0;
    int block_cbp = 0;
    bool any_ac = false;
    for (int group = 0; group < 4; ++group) {
        for (int local = 0; local < 4; ++local) {
            const int index = group * 4 + local;
            if (!quant_block_impl(blocks[index], qp, kCqm4Iy))
                continue;
            any_ac = true;
            block_cbp = 0xf;
            const Block scanned = scan4(blocks[index]);
            copy_scanned_block(mb, index, scanned);
            dequant_block(blocks[index], qp, kCqm4Iy);
            if (decimate_score_value < 6)
                decimate_score_value += decimate_score(scanned.data() + 1, 15);
            set_nnz(mb, index, 1);
        }
    }
    if (decimate_score_value < 6) {
        clear_luma_nnz(mb);
        block_cbp = 0;
        result.luma_decimated = any_ac;
    } else {
        mb.cbp_luma |= block_cbp;
    }

    Block dc_quantized = dct4x4_dc(dc);
    const QuantTables& tables = quant_tables();
    const bool nonzero_dc = quant_values(
        dc_quantized.data(), 16, tables.mf[kCqm4Iy][qp][0] >> 1,
        tables.bias[kCqm4Iy][qp][0] << 1);
    set_nnz(mb, x264_rd::LUMA_DC, nonzero_dc ? 1 : 0);
    Block dc_dequantized{};
    if (nonzero_dc) {
        const Block scanned = scan4(dc_quantized);
        for (int i = 0; i < 16; ++i)
            mb.luma16_dc[0][i] = scanned[i];
        dc_dequantized = idct4x4_dc(dc_quantized);
        dequant_dc(dc_dequantized, qp, kCqm4Iy);
        if (block_cbp) {
            for (int index = 0; index < 16; ++index)
                blocks[index][0] = dc_dequantized[kBlockIdxXy1d[index]];
        }
    }

    if (block_cbp) {
        for (int group = 0; group < 4; ++group) {
            Blocks4 group_blocks{{blocks[group * 4 + 0], blocks[group * 4 + 1],
                                  blocks[group * 4 + 2], blocks[group * 4 + 3]}};
            add8x8_idct(reconstruction, (group & 1) * 8, (group >> 1) * 8, group_blocks);
        }
    } else if (nonzero_dc) {
        for (int group = 0; group < 4; ++group) {
            for (int local = 0; local < 4; ++local) {
                const int index = group * 4 + local;
                const int x = (group & 1) * 8 + (local & 1) * 4;
                const int y = (group >> 1) * 8 + (local >> 1) * 4;
                add4x4_idct_dc(reconstruction, x, y, dc_dequantized[kBlockIdxXy1d[index]]);
            }
        }
    }
}

void encode_i4_luma(const Plane& source, const Plane& prediction, Plane& reconstruction,
                    x264_rd::MbState& mb, int qp) {
    reconstruction = prediction;
    for (int index = 0; index < 16; ++index) {
        const int x = kBlockIdxX[index] * 4;
        const int y = kBlockIdxY[index] * 4;
        Block block = dct4x4(residual_block(source, prediction, x, y));
        const bool nonzero = quant_block_impl(block, qp, kCqm4Iy);
        set_nnz(mb, index, nonzero ? 1 : 0);
        if (!nonzero)
            continue;
        mb.cbp_luma |= 1 << (index >> 2);
        const Block scanned = scan4(block);
        copy_scanned_block(mb, index, scanned);
        dequant_block(block, qp, kCqm4Iy);
        add4x4_idct(reconstruction, x, y, block);
    }
}

void finalize_cbp(x264_rd::MbState& mb) {
    int packed = (mb.cbp_chroma << 4) | mb.cbp_luma;
    // CABAC uses these NNZ bits for QP-delta suppression.  Keeping them in the
    // canonical state lets the same state be observed with either writer.
    packed |= nnz_at(mb, x264_rd::LUMA_DC) << 8;
    packed |= nnz_at(mb, x264_rd::CHROMA_DC + 0) << 9;
    packed |= nnz_at(mb, x264_rd::CHROMA_DC + 1) << 10;
    mb.cbp = packed;
}

} // namespace

Plane::Plane(int visible_width, int visible_height, int border, std::uint8_t fill)
    : width(visible_width), height(visible_height), padding(border) {
    if (width <= 0 || height <= 0 || padding < 0)
        throw std::invalid_argument("invalid plane dimensions");
    stride = allocated_width();
    pixels.assign(static_cast<std::size_t>(stride) *
                  static_cast<std::size_t>(allocated_height()), fill);
}

std::uint8_t Plane::at(int x, int y) const {
    const int allocated_x = x + padding;
    const int allocated_y = y + padding;
    if (allocated_x < 0 || allocated_x >= allocated_width() ||
        allocated_y < 0 || allocated_y >= allocated_height())
        throw std::out_of_range("Plane coordinate is outside the allocated border");
    return pixels[static_cast<std::size_t>(allocated_y) * stride + allocated_x];
}

std::uint8_t& Plane::at(int x, int y) {
    const int allocated_x = x + padding;
    const int allocated_y = y + padding;
    if (allocated_x < 0 || allocated_x >= allocated_width() ||
        allocated_y < 0 || allocated_y >= allocated_height())
        throw std::out_of_range("Plane coordinate is outside the allocated border");
    return pixels[static_cast<std::size_t>(allocated_y) * stride + allocated_x];
}

Plane make_plane(int width, int height, int padding, std::uint8_t fill) {
    return Plane(width, height, padding, fill);
}

Plane make_edge_replicated(const Plane& visible, int padding) {
    require(visible.padding == 0, "edge replication source must be unpadded");
    validate_storage(visible, "edge replication source");
    Plane output(visible.width, visible.height, padding);
    for (int y = -padding; y < visible.height + padding; ++y) {
        for (int x = -padding; x < visible.width + padding; ++x) {
            const int sx = std::max(0, std::min(visible.width - 1, x));
            const int sy = std::max(0, std::min(visible.height - 1, y));
            output.at(x, y) = visible.at(sx, sy);
        }
    }
    return output;
}

int chroma_qp_for_luma_qp(int qp) {
    require(qp >= 0 && qp <= 51, "chroma QP mapping input must be in 0..51");
    static constexpr int high[22] = {
        29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36,
        36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39
    };
    return qp < 30 ? qp : high[qp - 30];
}

P16Prediction motion_compensate_p16(const P16Input& input) {
    validate_input(input, false);
    P16Prediction prediction{
        Plane(16, 16), Plane(8, 8), Plane(8, 8)
    };
    const Reference& reference = input.references[input.reference];
    mc_luma(reference.y, input.mv, prediction.y);
    mc_chroma(reference.u, input.mv, prediction.u);
    mc_chroma(reference.v, input.mv, prediction.v);
    return prediction;
}

SkipProbeResult probe_p16_skip(const P16Input& input, MV skip_mv) {
    validate_input(input, true);
    SkipProbeResult result;

    P16Input probe_input = input;
    probe_input.reference = 0;
    probe_input.mv = skip_mv;
    probe_input.mvp = MV{};
    const P16Prediction prediction = motion_compensate_p16(probe_input);

    // Luma: quantize each 4x4 block in the same 8x8-group-major order and
    // accumulate decimate_score16 until x264's early rejection threshold.
    const std::array<Block, 16> luma_blocks =
        make_blocks_16x16(input.source_y, prediction.y);
    for (int group = 0; group < 4; ++group) {
        for (int local = 0; local < 4; ++local) {
            Block block = luma_blocks[group * 4 + local];
            if (!quant_block_impl(block, input.qp, kCqm4Py))
                continue;
            const Block scanned = scan4(block);
            result.luma_decimate += decimate_score(scanned.data(), 16);
            if (result.luma_decimate >= 6)
                return result;
        }
    }

    // Chroma: first reject low-SSD planes, then test DC-only coding, then the
    // higher-threshold AC decimation path.  All arithmetic uses the chroma QP
    // and the same flat-CQM tables as the normal P16 producer.
    const int chroma_qp = chroma_qp_for_luma_qp(input.qp);
    const std::int64_t threshold =
        (x264_rd::lambda2_for_qp(chroma_qp) + 32) >> 6;
    for (int channel = 0; channel < 2; ++channel) {
        const Plane& source = channel == 0 ? input.source_u : input.source_v;
        const Plane& predicted = channel == 0 ? prediction.u : prediction.v;
        const std::int64_t ssd = ssd_plane(source, predicted, 8, 8);
        result.chroma_ssd[channel] = ssd;
        if (ssd < threshold)
            continue;

        Blocks4 blocks = make_blocks_8x8(source, predicted, 0, 0);
        Dc2x2 dc = dct2x2dc(blocks);
        if (quant_dc(dc, chroma_qp)) {
            result.chroma_dc_nonzero[channel] = true;
            return result;
        }
        if (ssd < threshold * 4)
            continue;

        blocks = make_blocks_8x8(source, predicted, 0, 0);
        for (int local = 0; local < 4; ++local) {
            blocks[local][0] = 0;
            if (!quant_block_impl(blocks[local], chroma_qp, kCqm4Pc))
                continue;
            const Block scanned = scan4(blocks[local]);
            result.chroma_decimate[channel] +=
                decimate_score(scanned.data() + 1, 15);
            if (result.chroma_decimate[channel] >= 7)
                return result;
        }
    }

    result.skip = true;
    return result;
}

P16RdResult produce_p16_rd(const P16Input& input, EntropyMode mode) {
    validate_input(input, true);
    P16RdResult result;
    result.prediction = motion_compensate_p16(input);
    result.reconstructed_y = result.prediction.y;
    result.reconstructed_u = result.prediction.u;
    result.reconstructed_v = result.prediction.v;
    result.mb = make_mb_state(input);
    result.chroma_qp = chroma_qp_for_luma_qp(input.qp);
    result.lambda2 = x264_rd::lambda2_for_qp(input.qp);
    result.chroma_lambda2_offset = kNoPsyChromaLambda2Offset;
    result.mode = mode;

    encode_luma(input.source_y, result.reconstructed_y, result.mb, input.qp, result);
    encode_chroma(input.source_u, input.source_v,
                  result.reconstructed_u, result.reconstructed_v,
                  result.mb, result.chroma_qp, result);
    result.cbp_luma = result.mb.cbp_luma;
    result.cbp_chroma = result.mb.cbp_chroma;
    finalize_cbp(result.mb);

    result.ssd_luma = ssd_plane(input.source_y, result.reconstructed_y, 16, 16);
    result.ssd_chroma_u = ssd_plane(input.source_u, result.reconstructed_u, 8, 8);
    result.ssd_chroma_v = ssd_plane(input.source_v, result.reconstructed_v, 8, 8);
    const std::int64_t chroma_ssd = result.ssd_chroma_u + result.ssd_chroma_v;
    result.ssd = result.ssd_luma +
        ((chroma_ssd * result.chroma_lambda2_offset + 128) >> 8);

    // Observe both writers on independent copies.  CAVLC updates nnz to exact
    // counts and CABAC updates its temporary MVD cache; the canonical result.mb
    // remains the pixel-encoded 0/1-NNZ state.
    x264_rd::MbState cavlc_mb = result.mb;
    result.cavlc = x264_rd::macroblock_size_cavlc(cavlc_mb, true);

    x264_rd::MbState cabac_mb = result.mb;
    x264_rd::CabacState initial_cabac;
    if (input.initial_cabac)
        initial_cabac = *input.initial_cabac;
    else
        initial_cabac.init_context(x264_rd::SLICE_TYPE_P, input.qp, 0, false);
    result.cabac = x264_rd::macroblock_size_cabac(cabac_mb, initial_cabac);

    x264_rd::MbState selected_mb = result.mb;
    x264_rd::CabacState selected_cabac = initial_cabac;
    result.rd = x264_rd::rd_cost_mb_from_ssd(
        selected_mb, selected_cabac, result.lambda2, result.ssd,
        mode == EntropyMode::Cabac);
    return result;
}

P16RdResult produce_intra_rd(const IntraInput& input, EntropyMode mode) {
    validate_source(input.source_y, 16, 16, "intra source_y");
    validate_source(input.source_u, 8, 8, "intra source_u");
    validate_source(input.source_v, 8, 8, "intra source_v");
    validate_source(input.prediction_y, 16, 16, "intra prediction_y");
    validate_source(input.prediction_u, 8, 8, "intra prediction_u");
    validate_source(input.prediction_v, 8, 8, "intra prediction_v");
    require(input.qp >= 0 && input.qp <= 51, "intra QP must be in 0..51");
    require(input.intra16x16_pred_mode >= 0 && input.intra16x16_pred_mode <= 6,
            "intra16 prediction mode is out of range");
    require(input.chroma_pred_mode >= 0 && input.chroma_pred_mode <= 6,
            "intra chroma prediction mode is out of range");
    if (input.type == IntraType::I4x4) {
        for (int i = 0; i < 16; ++i) {
            require(input.intra4x4_pred[i] >= 0 && input.intra4x4_pred[i] <= 8 &&
                    input.intra4x4_mode[i] >= 0 && input.intra4x4_mode[i] <= 8,
                    "I4x4 fixed prediction mode is out of range");
        }
    }

    P16RdResult result;
    result.prediction.y = input.prediction_y;
    result.prediction.u = input.prediction_u;
    result.prediction.v = input.prediction_v;
    result.reconstructed_y = input.prediction_y;
    result.reconstructed_u = input.prediction_u;
    result.reconstructed_v = input.prediction_v;
    result.mb = make_intra_mb_state(input);
    result.chroma_qp = chroma_qp_for_luma_qp(input.qp);
    result.lambda2 = x264_rd::lambda2_for_qp(input.qp);
    result.chroma_lambda2_offset = kNoPsyChromaLambda2Offset;
    result.mode = mode;

    if (input.type == IntraType::I16x16)
        encode_i16_luma(input.source_y, input.prediction_y, result.reconstructed_y,
                        result.mb, input.qp, result);
    else
        encode_i4_luma(input.source_y, input.prediction_y, result.reconstructed_y,
                       result.mb, input.qp);
    encode_chroma(input.source_u, input.source_v, result.reconstructed_u,
                  result.reconstructed_v, result.mb, result.chroma_qp, result, false);
    result.cbp_luma = result.mb.cbp_luma;
    result.cbp_chroma = result.mb.cbp_chroma;
    finalize_cbp(result.mb);

    result.ssd_luma = ssd_plane(input.source_y, result.reconstructed_y, 16, 16);
    result.ssd_chroma_u = ssd_plane(input.source_u, result.reconstructed_u, 8, 8);
    result.ssd_chroma_v = ssd_plane(input.source_v, result.reconstructed_v, 8, 8);
    const std::int64_t chroma_ssd = result.ssd_chroma_u + result.ssd_chroma_v;
    result.ssd = result.ssd_luma +
        ((chroma_ssd * result.chroma_lambda2_offset + 128) >> 8);

    x264_rd::MbState cavlc_mb = result.mb;
    result.cavlc = x264_rd::macroblock_size_cavlc(cavlc_mb, true);

    x264_rd::CabacState initial_cabac;
    if (input.initial_cabac)
        initial_cabac = *input.initial_cabac;
    else
        initial_cabac.init_context(x264_rd::SLICE_TYPE_I, input.qp, 0, false);
    x264_rd::MbState cabac_mb = result.mb;
    result.cabac = x264_rd::macroblock_size_cabac(cabac_mb, initial_cabac);

    x264_rd::MbState selected_mb = result.mb;
    x264_rd::CabacState selected_cabac = initial_cabac;
    result.rd = x264_rd::rd_cost_mb_from_ssd(
        selected_mb, selected_cabac, result.lambda2, result.ssd,
        mode == EntropyMode::Cabac);
    return result;
}

namespace detail {

Block16 dct4x4_oracle(const Block16& input) { return dct4x4(input); }
Block16 idct4x4_oracle(const Block16& input) { return idct4x4_residual(input); }
Block16 scan4_oracle(const Block16& input) { return scan4(input); }
bool quant4x4_oracle(Block16& block, int qp, bool chroma) {
    return quant_block_impl(block, qp, chroma ? kCqm4Pc : kCqm4Py);
}
void dequant4x4_oracle(Block16& block, int qp, bool chroma) {
    dequant_block(block, qp, chroma ? kCqm4Pc : kCqm4Py);
}
int decimate_score_oracle(const std::int32_t* coefficients, int count) {
    return decimate_score(coefficients, count);
}
void mc_luma_oracle(const Plane& reference, MV mv, Plane& destination) {
    mc_luma(reference, mv, destination);
}
void mc_chroma_oracle(const Plane& reference, MV mv, Plane& destination) {
    mc_chroma(reference, mv, destination);
}

} // namespace detail

} // namespace rd_pixels
