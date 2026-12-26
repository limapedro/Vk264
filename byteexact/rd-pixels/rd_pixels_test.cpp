#include "rd_pixels.hpp"
#include "rd_pixels_internal.hpp"
#include "c_oracle.h"
#include "intra_mb0_fixture.inc"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

void expect(bool condition, const char* label, int id = -1) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL id=%d: %s\n", id, label);
    }
}

void expect_eq(std::int64_t actual, std::int64_t expected, const char* label, int id = -1) {
    ++checks;
    if (actual != expected) {
        ++failures;
        std::fprintf(stderr, "FAIL id=%d: %s (got %lld, expected %lld)\n", id, label,
                     static_cast<long long>(actual), static_cast<long long>(expected));
    }
}

template <typename Function>
void expect_invalid(Function&& function, const char* label, int id = -1) {
    ++checks;
    try {
        function();
    } catch (const std::exception&) {
        return;
    } catch (...) {
        ++failures;
        std::fprintf(stderr, "FAIL id=%d: %s (non-standard exception)\n", id, label);
        return;
    }
    ++failures;
    std::fprintf(stderr, "FAIL id=%d: %s (no exception)\n", id, label);
}

using Block = rd_pixels::detail::Block16;

std::uint32_t hash_bytes(const std::uint8_t* data, std::size_t size) {
    std::uint32_t hash = 2166136261u;
    for (std::size_t i = 0; i < size; ++i)
        hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

std::uint32_t hash_plane(const rd_pixels::Plane& plane) {
    std::uint32_t hash = 2166136261u;
    for (int y = 0; y < plane.height; ++y)
        for (int x = 0; x < plane.width; ++x)
            hash = (hash ^ plane.at(x, y)) * 16777619u;
    return hash;
}

std::uint32_t hash_coefficients(const x264_rd::MbState& mb) {
    std::uint32_t hash = 2166136261u;
    for (int block = 0; block < 48; ++block)
        for (int i = 0; i < 16; ++i)
            hash = (hash ^ static_cast<std::uint32_t>(mb.luma4[0][block][i])) * 16777619u;
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < 8; ++i)
            hash = (hash ^ static_cast<std::uint32_t>(mb.chroma_dc[channel][i])) * 16777619u;
    return hash;
}

// Compare only coefficients that x264 entropy coding can observe.  The C
// transform scratch buffers retain stale values in zero-NNZ blocks; those
// bytes are not part of the encoded macroblock and must not affect this hash.
std::uint32_t hash_semantic_coefficients(const x264_rd::MbState& mb) {
    std::uint32_t hash = 2166136261u;
    for (int block = 0; block < 48; ++block) {
        if (mb.nnz[x264_rd::cache_index(x264_rd::scan8(block))] == 0)
            continue;
        for (int i = 0; i < 16; ++i)
            hash = (hash ^ static_cast<std::uint32_t>(mb.luma4[0][block][i])) * 16777619u;
    }
    for (int channel = 0; channel < 2; ++channel) {
        if (mb.nnz[x264_rd::cache_index(x264_rd::scan8(x264_rd::CHROMA_DC + channel))] == 0)
            continue;
        const int coefficient_count = 8 >> mb.chroma_v_shift();
        for (int i = 0; i < coefficient_count; ++i)
            hash = (hash ^ static_cast<std::uint32_t>(mb.chroma_dc[channel][i])) * 16777619u;
    }
    return hash;
}

std::uint32_t hash_cabac(const x264_rd::CabacState& state) {
    std::uint32_t hash = 2166136261u;
    for (int i = 0; i < 460; ++i)
        hash = (hash ^ state.state[i]) * 16777619u;
    return hash;
}

rd_pixels::Plane pattern_plane(int width, int height, int seed) {
    rd_pixels::Plane plane(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            plane.at(x, y) = static_cast<std::uint8_t>((seed + 17*x + 31*y + 7*x*y) % 256);
    return plane;
}

rd_pixels::P16Input make_fixture() {
    rd_pixels::P16Input input;
    input.source_y = pattern_plane(16, 16, 3);
    input.source_u = pattern_plane(8, 8, 9);
    input.source_v = pattern_plane(8, 8, 17);

    rd_pixels::Reference ref0;
    ref0.y = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 11), 8);
    ref0.u = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 23), 8);
    ref0.v = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 29), 8);
    rd_pixels::Reference ref1;
    ref1.y = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 47), 8);
    ref1.u = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 53), 8);
    ref1.v = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 59), 8);
    input.references = {ref0, ref1};
    input.reference = 1;
    input.mv = {5, -3};
    input.mvp = {1, 1};
    input.qp = 26;
    return input;
}

OracleBlock to_c_oracle(const Block& block) {
    OracleBlock result{};
    std::copy(block.begin(), block.end(), result.v);
    return result;
}

void expect_block_equal(const Block& actual, const OracleBlock& expected,
                        const char* label, int id) {
    ++checks;
    if (!std::equal(actual.begin(), actual.end(), expected.v)) {
        ++failures;
        std::fprintf(stderr, "FAIL id=%d: %s\n", id, label);
        for (int i = 0; i < 16; ++i) {
            if (actual[i] != expected.v[i])
                std::fprintf(stderr, "  index %d: C++=%d C=%d\n", i, actual[i], expected.v[i]);
        }
    }
}

void check_primitive_case(const Block& input, int qp, bool chroma, int id) {
    const Block cpp_dct = rd_pixels::detail::dct4x4_oracle(input);
    const OracleBlock c_input = to_c_oracle(input);
    OracleBlock c_dct{};
    rd_pixels_c_dct4x4(&c_input, &c_dct);
    expect_block_equal(cpp_dct, c_dct, "C oracle DCT4x4", id);

    const Block cpp_idct = rd_pixels::detail::idct4x4_oracle(cpp_dct);
    OracleBlock c_idct{};
    rd_pixels_c_idct4x4(&c_dct, &c_idct);
    expect_block_equal(cpp_idct, c_idct, "C oracle IDCT4x4", id);

    const Block cpp_scan = rd_pixels::detail::scan4_oracle(cpp_dct);
    OracleBlock c_scan{};
    rd_pixels_c_scan4(&c_dct, &c_scan);
    expect_block_equal(cpp_scan, c_scan, "C oracle scan4", id);

    Block cpp_quant = cpp_dct;
    OracleBlock c_quant = c_dct;
    const bool cpp_nz = rd_pixels::detail::quant4x4_oracle(cpp_quant, qp, chroma);
    const int c_nz = rd_pixels_c_quant4x4(&c_quant, qp, chroma ? 1 : 0);
    expect_eq(cpp_nz ? 1 : 0, c_nz, "C oracle quant nonzero", id);
    expect_block_equal(cpp_quant, c_quant, "C oracle quant4x4", id);

    rd_pixels::detail::dequant4x4_oracle(cpp_quant, qp, chroma);
    rd_pixels_c_dequant4x4(&c_quant, qp, chroma ? 1 : 0);
    expect_block_equal(cpp_quant, c_quant, "C oracle dequant4x4", id);

    const int cpp_score = rd_pixels::detail::decimate_score_oracle(cpp_scan.data(), 16);
    const int c_score = rd_pixels_c_decimate_score(c_scan.v, 16);
    expect_eq(cpp_score, c_score, "C oracle decimate score", id);
}

void test_c_oracle_primitives() {
    const int qps[] = {0, 1, 6, 12, 24, 26, 30, 51};
    int id = 100;
    for (int pattern = 0; pattern < 6; ++pattern) {
        Block input{};
        for (int i = 0; i < 16; ++i)
            input[i] = ((pattern * 53 + i * 29 + 17) % 511) - 255;
        for (int qp : qps) {
            check_primitive_case(input, qp, false, id++);
            check_primitive_case(input, qp, true, id++);
        }
    }
}

void check_mc_case(const rd_pixels::Plane& reference, rd_pixels::MV mv,
                   bool chroma, int id) {
    const int size = chroma ? 8 : 16;
    rd_pixels::Plane cpp_destination(size, size);
    if (chroma)
        rd_pixels::detail::mc_chroma_oracle(reference, mv, cpp_destination);
    else
        rd_pixels::detail::mc_luma_oracle(reference, mv, cpp_destination);
    std::vector<std::uint8_t> c_destination(size * size, 0);
    if (chroma)
        rd_pixels_c_mc_chroma(reference.pixels.data(), reference.width, reference.height,
                              reference.stride, reference.padding, mv.x, mv.y,
                              c_destination.data());
    else
        rd_pixels_c_mc_luma(reference.pixels.data(), reference.width, reference.height,
                            reference.stride, reference.padding, mv.x, mv.y,
                            c_destination.data());
    ++checks;
    bool equal = true;
    for (int y = 0; y < size && equal; ++y)
        for (int x = 0; x < size; ++x) {
            if (cpp_destination.at(x, y) != c_destination[y * size + x]) {
                equal = false;
                std::fprintf(stderr, "FAIL id=%d: C oracle MC at %d,%d got %d expected %d\n",
                             id, x, y, cpp_destination.at(x, y), c_destination[y * size + x]);
                break;
            }
        }
    if (!equal)
        ++failures;
}

void test_c_oracle_mc() {
    const rd_pixels::Plane luma = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 71), 8);
    const rd_pixels::Plane chroma = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 83), 8);
    const rd_pixels::MV mvs[] = {
        {0,0}, {4,0}, {-4,0}, {1,0}, {-1,0}, {2,2}, {-2,-2},
        {3,3}, {-3,-3}, {5,-3}, {7,7}, {-7,-7}, {15,-15}, {-15,15}
    };
    int id = 1000;
    for (rd_pixels::MV mv : mvs) {
        check_mc_case(luma, mv, false, id++);
        check_mc_case(chroma, mv, true, id++);
    }
}

void check_rd_rounding(const rd_pixels::P16RdResult& result, int id) {
    std::int64_t expected_bit_cost = 0;
    if (result.mode == rd_pixels::EntropyMode::Cavlc) {
        expected_bit_cost = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(result.cavlc.bits) *
             static_cast<std::uint64_t>(result.lambda2) + 128) >> 8);
        expect_eq(result.rd.bits, result.cavlc.bits, "selected CAVLC bit count", id);
    } else {
        expected_bit_cost = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(result.cabac.f8_bits_encoded) *
             static_cast<std::uint64_t>(result.lambda2) + 32768) >> 16);
        expect_eq(result.rd.f8_bits, result.cabac.f8_bits_encoded,
                  "selected CABAC fixed-point bit count", id);
    }
    expect_eq(result.rd.bit_cost, expected_bit_cost, "independent RD bit rounding", id);
    const std::int64_t expected_cost = std::min<std::int64_t>(
        result.ssd + expected_bit_cost, x264_rd::COST_MAX);
    expect_eq(result.rd.cost, expected_cost, "SSD plus entropy bit cost", id);
}

void test_pattern_golden() {
    const rd_pixels::P16Input input = make_fixture();
    const auto cavlc = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    const auto cabac = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cabac);
    const int id = 2000;

    expect_eq(cavlc.cbp_luma, 15, "pattern CBP luma", id);
    expect_eq(cavlc.cbp_chroma, 2, "pattern CBP chroma", id);
    expect_eq(cavlc.mb.cbp, 1583, "pattern packed CBP/NNZ", id);
    expect_eq(cavlc.chroma_qp, 26, "pattern chroma QP", id);
    expect_eq(cavlc.lambda2, 5851, "pattern lambda2", id);
    expect_eq(cavlc.ssd_luma, 8056, "pattern luma SSD", id);
    expect_eq(cavlc.ssd_chroma_u, 1661, "pattern U SSD", id);
    expect_eq(cavlc.ssd_chroma_v, 2087, "pattern V SSD", id);
    expect_eq(cavlc.ssd, 11804, "pattern total SSD with no-psy offset", id);
    expect_eq(hash_plane(cavlc.prediction.y), 0xe2df0587u, "pattern prediction Y hash", id);
    expect_eq(hash_plane(cavlc.prediction.u), 0x597178aau, "pattern prediction U hash", id);
    expect_eq(hash_plane(cavlc.prediction.v), 0xabdd3bfeu, "pattern prediction V hash", id);
    expect_eq(hash_plane(cavlc.reconstructed_y), 0x18e4394fu, "pattern reconstruction Y hash", id);
    expect_eq(hash_plane(cavlc.reconstructed_u), 0x73c4f5bcu, "pattern reconstruction U hash", id);
    expect_eq(hash_plane(cavlc.reconstructed_v), 0xd4506cb8u, "pattern reconstruction V hash", id);
    expect_eq(hash_coefficients(cavlc.mb), 0x3b12c073u, "pattern coefficient hash", id);
    expect_eq(cavlc.cavlc.bits, 2226, "pattern CAVLC bits", id);
    expect_eq(cavlc.cavlc.bit_length, 2226, "pattern CAVLC unaligned length", id);
    expect_eq(cavlc.cavlc.bytes.size(), 279, "pattern CAVLC byte count", id);
    expect_eq(hash_bytes(cavlc.cavlc.bytes.data(), cavlc.cavlc.bytes.size()),
              0xd4bbe324u, "pattern CAVLC RBSP hash", id);
    expect_eq(cabac.cabac.f8_bits_encoded, 612808, "pattern CABAC f8 bits", id);
    expect_eq(hash_cabac(cabac.cabac), 0xbdba1b64u, "pattern CABAC state hash", id);
    expect_eq(cavlc.rd.cost, 62680, "pattern CAVLC RD cost", id);
    expect_eq(cabac.rd.cost, 66515, "pattern CABAC RD cost", id);
    expect(!cavlc.luma_decimated && !cavlc.chroma_dc_only && !cavlc.chroma_early_terminated,
           "pattern takes full residual path", id);
    check_rd_rounding(cavlc, id);
    check_rd_rounding(cabac, id);
    expect_eq(hash_plane(cabac.reconstructed_y), hash_plane(cavlc.reconstructed_y),
              "entropy mode does not change reconstruction", id);
    expect_eq(cabac.ssd, cavlc.ssd, "entropy mode does not change SSD", id);
}

rd_pixels::P16Input make_zero_fixture() {
    rd_pixels::P16Input input = make_fixture();
    const auto prediction = rd_pixels::motion_compensate_p16(input);
    input.source_y = prediction.y;
    input.source_u = prediction.u;
    input.source_v = prediction.v;
    return input;
}

void test_zero_and_early_chroma() {
    const auto zero_cavlc = rd_pixels::produce_p16_rd(
        make_zero_fixture(), rd_pixels::EntropyMode::Cavlc);
    const auto zero_cabac = rd_pixels::produce_p16_rd(
        make_zero_fixture(), rd_pixels::EntropyMode::Cabac);
    const int id = 3000;
    expect_eq(zero_cavlc.cbp_luma, 0, "zero residual CBP luma", id);
    expect_eq(zero_cavlc.cbp_chroma, 0, "zero residual CBP chroma", id);
    expect_eq(zero_cavlc.mb.cbp, 0, "zero residual packed CBP", id);
    expect_eq(zero_cavlc.ssd, 0, "zero residual measured SSD", id);
    expect_eq(hash_plane(zero_cavlc.reconstructed_y), hash_plane(zero_cavlc.prediction.y),
              "zero residual reconstruction Y", id);
    expect_eq(hash_coefficients(zero_cavlc.mb), 0x3f07b505u, "zero residual coefficient hash", id);
    expect_eq(zero_cavlc.cavlc.bits, 17, "zero residual CAVLC bits", id);
    expect_eq(zero_cabac.cabac.f8_bits_encoded, 5501, "zero residual CABAC f8 bits", id);
    expect_eq(zero_cavlc.rd.cost, 389, "zero residual CAVLC RD", id);
    expect_eq(zero_cabac.rd.cost, 491, "zero residual CABAC RD", id);
    expect(zero_cavlc.chroma_early_terminated, "zero residual exercises chroma early termination", id);
    check_rd_rounding(zero_cavlc, id);
    check_rd_rounding(zero_cabac, id);

    // Constant residuals exercise the early chroma DC-only path and a case
    // where the reconstructed planes happen to equal the source exactly.
    rd_pixels::P16Input input = make_fixture();
    input.reference = 0;
    input.mv = {0, 0};
    input.qp = 26;
    input.references[0].y = rd_pixels::Plane(32, 32, 8, 100);
    input.references[0].u = rd_pixels::Plane(16, 16, 8, 120);
    input.references[0].v = rd_pixels::Plane(16, 16, 8, 140);
    input.source_y = rd_pixels::Plane(16, 16, 0, 103);
    input.source_u = rd_pixels::Plane(8, 8, 0, 123);
    input.source_v = rd_pixels::Plane(8, 8, 0, 137);
    const auto dc = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    expect_eq(dc.cbp_luma, 15, "constant residual CBP luma", id + 10);
    expect_eq(dc.cbp_chroma, 1, "constant residual DC-only chroma CBP", id + 10);
    expect_eq(dc.ssd, 0, "constant residual exact reconstruction SSD", id + 10);
    expect_eq(dc.cavlc.bits, 99, "constant residual CAVLC bits", id + 10);
    expect_eq(dc.rd.cost, 2263, "constant residual CAVLC RD", id + 10);
    expect(dc.chroma_dc_only && dc.chroma_early_terminated,
           "constant residual takes early DC-only path", id + 10);
}

void test_qp_decimation_and_determinism() {
    const rd_pixels::P16Input input = make_fixture();
    rd_pixels::P16Input high = input;
    high.qp = 51;
    const auto high_result = rd_pixels::produce_p16_rd(high, rd_pixels::EntropyMode::Cavlc);
    const int id = 4000;
    expect_eq(high_result.chroma_qp, 39, "QP51 chroma QP mapping", id);
    expect_eq(high_result.cbp_luma, 8, "QP51 luma decimation CBP", id);
    expect_eq(high_result.cbp_chroma, 2, "QP51 chroma CBP", id);
    expect_eq(high_result.mb.cbp, 1576, "QP51 packed CBP/NNZ", id);
    expect_eq(high_result.ssd, 2214290, "QP51 measured SSD", id);
    expect_eq(high_result.cavlc.bits, 391, "QP51 CAVLC bits", id);
    expect_eq(high_result.rd.cost, 5097054, "QP51 CAVLC RD", id);
    expect(high_result.luma_decimated, "QP51 exercises luma decimation", id);
    check_rd_rounding(high_result, id);

    const int qps[] = {0, 1, 6, 12, 18, 24, 26, 30, 39, 51};
    for (int qp : qps) {
        rd_pixels::P16Input current = input;
        current.qp = qp;
        const auto first = rd_pixels::produce_p16_rd(current, rd_pixels::EntropyMode::Cavlc);
        const auto second = rd_pixels::produce_p16_rd(current, rd_pixels::EntropyMode::Cavlc);
        expect_eq(first.ssd, second.ssd, "deterministic SSD", id + qp);
        expect_eq(first.cavlc.bits, second.cavlc.bits, "deterministic CAVLC", id + qp);
        expect_eq(hash_plane(first.reconstructed_y), hash_plane(second.reconstructed_y),
                  "deterministic reconstruction", id + qp);
        expect_eq(hash_coefficients(first.mb), hash_coefficients(second.mb),
                  "deterministic coefficients", id + qp);
    }
}

void test_initial_nnz_state() {
    rd_pixels::P16Input input = make_fixture();
    const auto baseline = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);

    // Model the first macroblock's unavailable left/top NNZ cache.  Current
    // MB entries are deliberately poisoned too: the pixel encoder must clear
    // them before producing its own 0/1 NNZ state.
    const int top_bases[] = {
        x264_rd::scan8(0) - 8, x264_rd::scan8(16) - 8, x264_rd::scan8(32) - 8
    };
    for (int base : top_bases)
        for (int j = 0; j < 4; ++j)
            input.initial_nnz[x264_rd::cache_index(base + j)] = 0x80;
    const int left_scans[] = {
        x264_rd::scan8(0) - 1, x264_rd::scan8(2) - 1,
        x264_rd::scan8(8) - 1, x264_rd::scan8(10) - 1,
        x264_rd::scan8(16) - 1, x264_rd::scan8(18) - 1,
        x264_rd::scan8(32) - 1, x264_rd::scan8(34) - 1
    };
    for (int scan : left_scans)
        input.initial_nnz[x264_rd::cache_index(scan)] = 0x80;
    input.initial_nnz[x264_rd::cache_index(x264_rd::scan8(0))] = 0x80;
    input.initial_nnz[x264_rd::cache_index(x264_rd::scan8(x264_rd::LUMA_DC))] = 0x80;

    const auto cavlc = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    const auto cabac = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cabac);
    const int id = 5500;
    expect_eq(cavlc.cavlc.bits, 2208, "initial NNZ CAVLC context bits", id);
    expect(cavlc.cavlc.bits != baseline.cavlc.bits,
           "initial NNZ changes CAVLC context selection", id);
    expect_eq(cabac.cabac.f8_bits_encoded, 612808, "initial NNZ CABAC golden", id);
    expect_eq(cavlc.ssd, baseline.ssd, "initial NNZ does not change pixels", id);
    expect(cavlc.mb.nnz[x264_rd::cache_index(x264_rd::scan8(0))] != 0x80,
           "current luma NNZ is cleared", id);
    expect(cavlc.mb.nnz[x264_rd::cache_index(x264_rd::scan8(x264_rd::LUMA_DC))] != 0x80,
           "current DC NNZ is cleared", id);
}

void test_initial_mb_and_cabac_state() {
    rd_pixels::P16Input input = make_fixture();
    x264_rd::MbState initial;
    initial.nnz = input.initial_nnz;
    initial.cbp_left = 1573;
    initial.cbp_top = -1;
    initial.last_qp = input.qp - 1;
    initial.last_dqp = 1;
    initial.prev_mb_type = x264_rd::P_L0;
    initial.prev_cbp = 1573;

    const int left = x264_rd::scan8(0) - 1;
    const int top = x264_rd::scan8(0) - 8;
    initial.ref[0][x264_rd::cache_index(left)] = 0;
    initial.ref[0][x264_rd::cache_index(top)] = 1;
    initial.ref[1][x264_rd::cache_index(left)] = -2;
    initial.ref[1][x264_rd::cache_index(top)] = -2;
    initial.mvd_cache[0][2*x264_rd::cache_index(left) + 0] = 12;
    initial.mvd_cache[0][2*x264_rd::cache_index(left) + 1] = 4;
    initial.mvd_cache[0][2*x264_rd::cache_index(top) + 0] = 3;
    initial.mvd_cache[0][2*x264_rd::cache_index(top) + 1] = 2;
    input.initial_mb = initial;

    // Use a different valid P context to prove that the optional state, not
    // a fresh context initialized from input.qp, reaches the writer.
    x264_rd::CabacState initial_cabac;
    initial_cabac.init_context(x264_rd::SLICE_TYPE_P, input.qp + 1, 1, false);
    input.initial_cabac = initial_cabac;

    const auto result = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cabac);
    x264_rd::MbState expected_mb = result.mb;
    const auto expected = x264_rd::macroblock_size_cabac(expected_mb, initial_cabac);
    const int id = 5600;
    expect_eq(result.mb.cbp_left, initial.cbp_left, "initial CBP left preserved", id);
    expect_eq(result.mb.cbp_top, initial.cbp_top, "initial CBP top preserved", id);
    expect_eq(result.mb.last_qp, initial.last_qp, "initial last QP preserved", id);
    expect_eq(result.mb.last_dqp, initial.last_dqp, "initial last DQP preserved", id);
    expect_eq(result.mb.prev_mb_type, initial.prev_mb_type, "initial previous type preserved", id);
    expect_eq(result.mb.prev_cbp, initial.prev_cbp, "initial previous CBP preserved", id);
    expect_eq(result.mb.ref[0][x264_rd::cache_index(left)], 0, "initial left ref preserved", id);
    expect_eq(result.mb.ref[0][x264_rd::cache_index(top)], 1, "initial top ref preserved", id);
    expect_eq(result.mb.mvd_cache[0][2*x264_rd::cache_index(left)], 12,
              "initial MVD cache preserved before writer", id);
    expect_eq(result.mb.qp, input.qp, "current QP comes from candidate", id);
    expect_eq(result.mb.mvd[0][0][0], input.mv.x - input.mvp.x,
              "current MVD comes from candidate", id);
    expect_eq(result.cabac.f8_bits_encoded, expected.f8_bits_encoded,
              "initial CABAC state reaches writer", id);
    expect_eq(hash_cabac(result.cabac), hash_cabac(expected),
              "initial CABAC context bytes reach writer", id);
    expect_eq(result.rd.f8_bits, expected.f8_bits_encoded,
              "selected CABAC RD uses initial state", id);
}

void test_references_and_profile() {
    rd_pixels::P16Input input = make_fixture();
    const int id = 5000;
    expect_eq(rd_pixels::kSubme, 6, "subme=6 profile", id);
    // --no-psy clears b_psy and selects offset 256.  --psy-rd 0:0 alone does
    // not clear b_psy in this snapshot and must not be used as this oracle.
    expect_eq(rd_pixels::kNoPsyChromaLambda2Offset, 256, "no-psy chroma offset", id);
    expect_eq(rd_pixels::kP16Profile.psy_enabled, 0, "profile psy disabled", id);
    // subme=6 is below the snapshot's subme>=9 deblock-RDO condition.
    expect_eq(rd_pixels::kP16Profile.deblock_rdo, 0, "profile deblock RDO disabled", id);
    expect_eq(rd_pixels::kP16Profile.weighted_prediction, 0, "profile weighted prediction disabled", id);
    expect_eq(rd_pixels::kP16Profile.transform_8x8, 0, "profile 4x4 transform", id);

    const auto second = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    expect_eq(second.mb.fref[0], 2, "two-reference count", id);
    expect_eq(second.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))], 1,
              "selected second reference cache", id);
    expect_eq(second.mb.mvd[0][0][0], 4, "MVD x", id);
    expect_eq(second.mb.mvd[0][0][1], -4, "MVD y", id);

    input.reference = 0;
    const auto first = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    expect(hash_plane(first.prediction.y) != hash_plane(second.prediction.y),
           "reference selection changes real pixels", id);
    expect_eq(first.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))], 0,
              "selected first reference cache", id);

    rd_pixels::Reference reference2;
    reference2.y = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 71), 8);
    reference2.u = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 83), 8);
    reference2.v = rd_pixels::make_edge_replicated(pattern_plane(16, 16, 97), 8);
    input.references.push_back(reference2);
    input.reference = 2;
    const auto third = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    expect_eq(third.mb.fref[0], 3, "three-reference count", id);
    expect_eq(third.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))], 2,
              "selected third reference cache", id);
    expect(hash_plane(third.prediction.y) != hash_plane(first.prediction.y) &&
           hash_plane(third.prediction.y) != hash_plane(second.prediction.y),
           "third reference changes real pixels", id);
    const auto third_cabac = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cabac);
    expect_eq(third_cabac.mb.fref[0], 3, "three-reference CABAC count", id);
    expect_eq(third_cabac.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))], 2,
              "third reference CABAC cache", id);

    input.references.resize(1);
    input.reference = 0;
    const auto one = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cabac);
    expect_eq(one.mb.fref[0], 1, "one-reference count", id);

    static constexpr int expected_chroma_qp[52] = {
        0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,
        29,30,31,32,32,33,34,34,35,35,36,36,37,37,37,38,38,38,39,39,39,39
    };
    for (int qp = 0; qp <= 51; ++qp)
        expect_eq(rd_pixels::chroma_qp_for_luma_qp(qp), expected_chroma_qp[qp],
                  "chroma QP mapping table", id + qp);
}

template <std::size_t N>
rd_pixels::Plane plane_from_array(const std::uint8_t (&data)[N], int width, int height) {
    rd_pixels::Plane plane(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            plane.at(x, y) = data[y * width + x];
    return plane;
}

rd_pixels::IntraInput make_mb0_intra_input(rd_pixels::IntraType type) {
    rd_pixels::IntraInput input;
    input.source_y = plane_from_array(kMb0SourceY, 16, 16);
    input.source_u = plane_from_array(kMb0SourceU, 8, 8);
    input.source_v = plane_from_array(kMb0SourceV, 8, 8);
    input.prediction_y = rd_pixels::Plane(16, 16, 0, 128);
    input.prediction_u = rd_pixels::Plane(8, 8, 0, 128);
    input.prediction_v = rd_pixels::Plane(8, 8, 0, 128);
    input.type = type;
    input.qp = 19;
    input.intra16x16_pred_mode = 6;
    input.chroma_pred_mode = 6;
    if (type == rd_pixels::IntraType::I4x4) {
        const int bx[16] = {0,1,0,1,2,3,2,3,0,1,0,1,2,3,2,3};
        const int by[16] = {0,0,1,1,0,0,1,1,2,2,3,3,2,2,3,3};
        for (int block = 0; block < 16; ++block) {
            input.intra4x4_pred[block] = kMb0I4Predicted[block];
            input.intra4x4_mode[block] = kMb0I4Actual[block];
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x)
                    input.prediction_y.at(bx[block] * 4 + x, by[block] * 4 + y) =
                        static_cast<std::uint8_t>(kMb0I4Prediction[block][y * 4 + x]);
        }
    }
    return input;
}

void test_intra_mb0_oracle() {
    const int id = 5200;
    for (auto mode : {rd_pixels::EntropyMode::Cavlc, rd_pixels::EntropyMode::Cabac}) {
        const auto i16 = rd_pixels::produce_intra_rd(
            make_mb0_intra_input(rd_pixels::IntraType::I16x16), mode);
        expect_eq(i16.ssd_luma, 198, "MB0 I16 luma SSD", id);
        expect_eq(i16.ssd_chroma_u, 55, "MB0 I16 U SSD", id + 1);
        expect_eq(i16.ssd_chroma_v, 55, "MB0 I16 V SSD", id + 2);
        expect_eq(i16.ssd, 308, "MB0 I16 total SSD", id + 3);
        expect_eq(i16.cbp_luma, 15, "MB0 I16 CBP luma", id + 4);
        expect_eq(i16.cbp_chroma, 2, "MB0 I16 CBP chroma", id + 5);
        expect_eq(hash_semantic_coefficients(i16.mb), kMb0I16CoefficientHash,
                  "MB0 I16 semantic coefficient hash", id + 6);
        if (mode == rd_pixels::EntropyMode::Cavlc) {
            expect_eq(i16.cavlc.bits, 854, "MB0 I16 CAVLC bits", id + 7);
            expect_eq(i16.rd.bit_cost, 3873, "MB0 I16 CAVLC bit cost", id + 8);
            expect_eq(i16.rd.cost, 4181, "MB0 I16 CAVLC RD", id + 9);
        } else {
            expect_eq(i16.cabac.f8_bits_encoded, 170910, "MB0 I16 CABAC f8", id + 10);
            expect_eq(i16.rd.bit_cost, 3028, "MB0 I16 CABAC bit cost", id + 11);
            expect_eq(i16.rd.cost, 3336, "MB0 I16 CABAC RD", id + 12);
        }

        const auto input = make_mb0_intra_input(rd_pixels::IntraType::I4x4);
        const auto i4 = rd_pixels::produce_intra_rd(input, mode);
        expect_eq(i4.ssd_luma, 268, "MB0 I4 luma SSD", id + 20);
        expect_eq(i4.ssd_chroma_u, 55, "MB0 I4 U SSD", id + 21);
        expect_eq(i4.ssd_chroma_v, 55, "MB0 I4 V SSD", id + 22);
        expect_eq(i4.ssd, 378, "MB0 I4 total SSD", id + 23);
        expect_eq(i4.cbp_luma, 15, "MB0 I4 CBP luma", id + 24);
        expect_eq(i4.cbp_chroma, 2, "MB0 I4 CBP chroma", id + 25);
        expect_eq(hash_semantic_coefficients(i4.mb), kMb0I4CoefficientHash,
                  "MB0 I4 semantic coefficient hash", id + 26);
        if (mode == rd_pixels::EntropyMode::Cavlc) {
            expect_eq(i4.cavlc.bits, 759, "MB0 I4 CAVLC bits", id + 27);
            expect_eq(i4.rd.bit_cost, 3442, "MB0 I4 CAVLC bit cost", id + 28);
            expect_eq(i4.rd.cost, 3820, "MB0 I4 CAVLC RD", id + 29);
        } else {
            expect_eq(i4.cabac.f8_bits_encoded, 137007, "MB0 I4 CABAC f8", id + 30);
            expect_eq(i4.rd.bit_cost, 2427, "MB0 I4 CABAC bit cost", id + 31);
            expect_eq(i4.rd.cost, 2805, "MB0 I4 CABAC RD", id + 32);
        }
        expect(i4.rd.cost < i16.rd.cost, "MB0 RD selects I4 over I16", id + 33);
        const auto repeat = rd_pixels::produce_intra_rd(input, mode);
        expect_eq(hash_semantic_coefficients(repeat.mb), hash_semantic_coefficients(i4.mb),
                  "MB0 I4 deterministic coefficients", id + 34);
        expect_eq(repeat.rd.cost, i4.rd.cost, "MB0 I4 deterministic RD", id + 35);
    }
}

void test_skip_probe() {
    const int id = 5100;
    rd_pixels::P16Input zero;
    zero.source_y = rd_pixels::Plane(16, 16, 0, 40);
    zero.source_u = rd_pixels::Plane(8, 8, 0, 80);
    zero.source_v = rd_pixels::Plane(8, 8, 0, 90);
    rd_pixels::Reference ref0;
    ref0.y = rd_pixels::make_edge_replicated(rd_pixels::Plane(32, 32, 0, 40), 8);
    ref0.u = rd_pixels::make_edge_replicated(rd_pixels::Plane(16, 16, 0, 80), 8);
    ref0.v = rd_pixels::make_edge_replicated(rd_pixels::Plane(16, 16, 0, 90), 8);
    zero.references = {ref0};
    zero.reference = 0;
    zero.qp = 26;

    const auto skipped = rd_pixels::probe_p16_skip(zero, {0, 0});
    expect(skipped.skip, "zero residual probes as P-skip", id);
    expect_eq(skipped.luma_decimate, 0, "zero residual luma score", id + 1);
    expect_eq(skipped.chroma_ssd[0], 0, "zero residual U SSD", id + 2);
    expect_eq(skipped.chroma_ssd[1], 0, "zero residual V SSD", id + 3);

    rd_pixels::P16Input luma_bad = zero;
    luma_bad.source_y = pattern_plane(16, 16, 3);
    const auto rejected_luma = rd_pixels::probe_p16_skip(luma_bad, {0, 0});
    expect(!rejected_luma.skip, "large luma residual rejects skip", id + 4);
    expect(rejected_luma.luma_decimate >= 6 ||
           rejected_luma.chroma_dc_nonzero[0] || rejected_luma.chroma_dc_nonzero[1] ||
           rejected_luma.chroma_decimate[0] >= 7 || rejected_luma.chroma_decimate[1] >= 7,
           "luma rejection has a canonical threshold diagnostic", id + 5);

    rd_pixels::P16Input chroma_bad = zero;
    chroma_bad.source_u = pattern_plane(8, 8, 9);
    chroma_bad.source_v = pattern_plane(8, 8, 17);
    const auto rejected_chroma = rd_pixels::probe_p16_skip(chroma_bad, {0, 0});
    expect(!rejected_chroma.skip, "large chroma residual rejects skip", id + 6);
    expect((rejected_chroma.chroma_ssd[0] > 0 || rejected_chroma.chroma_ssd[1] > 0) &&
           (rejected_chroma.chroma_dc_nonzero[0] || rejected_chroma.chroma_dc_nonzero[1] ||
            rejected_chroma.chroma_decimate[0] >= 7 || rejected_chroma.chroma_decimate[1] >= 7),
           "chroma rejection retains the measured early-exit diagnostic", id + 7);

    // The probe is always reference-zero, independently of input.reference.
    rd_pixels::Reference other = ref0;
    other.y = rd_pixels::make_edge_replicated(rd_pixels::Plane(32, 32, 0, 200), 8);
    other.u = rd_pixels::make_edge_replicated(rd_pixels::Plane(16, 16, 0, 200), 8);
    other.v = rd_pixels::make_edge_replicated(rd_pixels::Plane(16, 16, 0, 200), 8);
    zero.references.push_back(other);
    zero.reference = 1;
    const auto ref0_only = rd_pixels::probe_p16_skip(zero, {0, 0});
    expect(ref0_only.skip, "probe ignores candidate reference and uses ref0", id + 8);
}

} // namespace

int main() {
    try {
        test_c_oracle_primitives();
        test_c_oracle_mc();
        test_pattern_golden();
        test_zero_and_early_chroma();
        test_qp_decimation_and_determinism();
        test_initial_nnz_state();
        test_initial_mb_and_cabac_state();
        test_references_and_profile();
        test_skip_probe();
        test_intra_mb0_oracle();
        // Invalid-input checks are kept separate so a fixture error cannot be
        // mistaken for a successful boundary test.
        rd_pixels::P16Input input = make_fixture();
        input.references.clear();
        expect_invalid([&] { rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc); },
                       "empty references rejected", 6000);
        input = make_fixture();
        input.references.push_back(input.references[0]);
        input.references.push_back(input.references[0]);
        expect_invalid([&] { rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc); },
                       "four references rejected", 6001);
        input = make_fixture();
        input.reference = 2;
        expect_invalid([&] { rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc); },
                       "reference index rejected", 6002);
        input = make_fixture();
        input.qp = 52;
        expect_invalid([&] { rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc); },
                       "QP upper bound rejected", 6003);
        input = make_fixture();
        input.source_y = rd_pixels::Plane(15, 16);
        expect_invalid([&] { rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc); },
                       "source dimensions rejected", 6004);
        input = make_fixture();
        input.references[1].y = rd_pixels::Plane(16, 16);
        input.mv = {4, 0};
        expect_invalid([&] { rd_pixels::motion_compensate_p16(input); },
                       "missing reference border rejected", 6005);
        expect_invalid([] { rd_pixels::chroma_qp_for_luma_qp(-1); },
                       "negative chroma QP rejected", 6006);
        expect_invalid([] { rd_pixels::chroma_qp_for_luma_qp(52); },
                       "large chroma QP rejected", 6007);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "rd_pixels_cpu fatal exception: %s\n", error.what());
        return 2;
    }

    if (failures) {
        std::printf("rd_pixels_cpu: FAIL checks=%d failures=%d\n", checks, failures);
        return 1;
    }
    std::printf("rd_pixels_cpu: PASS checks=%d failures=0 groups=9\n", checks);
    return 0;
}
