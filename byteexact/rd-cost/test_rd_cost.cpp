#include "rd_cost.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <utility>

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
        std::fprintf(stderr, "FAIL id=%d: %s (got %lld, expected %lld)\n",
                     id, label, static_cast<long long>(actual),
                     static_cast<long long>(expected));
    }
}

template <typename Function>
void expect_invalid(Function&& function, const char* label) {
    ++checks;
    try {
        function();
    } catch (const std::invalid_argument&) {
        return;
    } catch (...) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s (wrong exception type)\n", label);
        return;
    }
    ++failures;
    std::fprintf(stderr, "FAIL: %s (no exception)\n", label);
}

void initialise_intra_predictors(x264_rd::MbState& mb) {
    mb.intra4x4_cache.fill(-1);
    for (int i = 0; i < 16; ++i)
        mb.intra4x4_cache[x264_rd::cache_index(x264_rd::scan8(i))] = 0;
    const int fix[13] = {-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 2, 2, 2};
    for (int i = 0; i < 16; ++i) {
        int a = mb.intra4x4_cache[x264_rd::cache_index(x264_rd::scan8(i) - 1)];
        int b = mb.intra4x4_cache[x264_rd::cache_index(x264_rd::scan8(i) - 8)];
        int m = std::min(fix[a + 1], fix[b + 1]);
        mb.intra4x4_pred[i] = m < 0 ? 2 : m;
    }
    mb.intra4x4_mode.fill(0);
    mb.analyse_inter_psub8x8 = true;
}

x264_rd::MbState make_header_mb(
    int slice, int type, int part, int cbp_l, int cbp_c, int qp, int last_qp,
    int fref0, int fref1, int transform, int pps_transform,
    int sub0, int sub1, int sub2, int sub3, int intra16, int chroma) {
    x264_rd::MbState mb;
    mb.slice_type = slice;
    mb.mb_type = type;
    mb.partition = part;
    mb.cbp_luma = cbp_l;
    mb.cbp_chroma = cbp_c;
    mb.cbp = (cbp_c << 4) | cbp_l;
    mb.qp = qp;
    mb.last_qp = last_qp;
    mb.fref[0] = fref0;
    mb.fref[1] = fref1;
    mb.transform_8x8 = transform != 0;
    mb.pps_transform_8x8_mode = pps_transform != 0;
    mb.sub_partition[0] = sub0;
    mb.sub_partition[1] = sub1;
    mb.sub_partition[2] = sub2;
    mb.sub_partition[3] = sub3;
    mb.intra16x16_pred_mode = intra16;
    mb.chroma_pred_mode = chroma;
    mb.cbp_left = mb.cbp_top = -1;
    initialise_intra_predictors(mb);
    return mb;
}

struct EntropyObservation {
    int cavlc_bits = 0;
    std::int64_t cabac_f8 = 0;
    std::uint32_t cabac_hash = 0;
    std::uint32_t nnz_hash = 0;
};

std::uint32_t cabac_hash(const x264_rd::CabacState& state, int count = 460) {
    std::uint32_t hash = 2166136261u;
    for (int i = 0; i < count; ++i)
        hash = (hash ^ state.state[i]) * 16777619u;
    return hash;
}

EntropyObservation observe_entropy(x264_rd::MbState& mb, bool hash_nnz = false) {
    EntropyObservation result;
    x264_rd::CavlcResult cavlc = x264_rd::macroblock_size_cavlc(mb, false);
    result.cavlc_bits = cavlc.bits;
    x264_rd::CabacState cabac;
    cabac.init_context(mb.slice_type, mb.qp, 0, false);
    x264_rd::CabacState output = x264_rd::macroblock_size_cabac(mb, std::move(cabac));
    result.cabac_f8 = output.f8_bits_encoded;
    result.cabac_hash = cabac_hash(output);
    if (hash_nnz) {
        std::uint32_t hash = 2166136261u;
        for (int i = 0; i < 51; ++i) {
            int value = mb.nnz[x264_rd::cache_index(x264_rd::scan8(i))];
            hash = (hash ^ static_cast<std::uint32_t>(value)) * 16777619u;
        }
        result.nnz_hash = hash;
    }
    return result;
}

void check_header_case(
    int id, int slice, int type, int part, int cbp_l, int cbp_c, int qp, int last_qp,
    int fref0, int fref1, int transform, int pps_transform,
    int sub0, int sub1, int sub2, int sub3, int intra16, int chroma,
    int expected_cavlc, std::int64_t expected_cabac, std::uint32_t expected_hash) {
    try {
        x264_rd::MbState mb = make_header_mb(
            slice, type, part, cbp_l, cbp_c, qp, last_qp, fref0, fref1,
            transform, pps_transform, sub0, sub1, sub2, sub3, intra16, chroma);
        EntropyObservation got = observe_entropy(mb);
        expect_eq(got.cavlc_bits, expected_cavlc, "header CAVLC bits", id);
        expect_eq(got.cabac_f8, expected_cabac, "header CABAC f8 bits", id);
        expect_eq(got.cabac_hash, expected_hash, "header CABAC state hash", id);
    } catch (const std::exception& error) {
        expect(false, error.what(), id);
    }
}

void run_header_suite() {
#include "test_header_cases.inc"
}

void set_nnz(x264_rd::MbState& mb, int idx, int value) {
    mb.nnz[x264_rd::cache_index(x264_rd::scan8(idx))] = value;
}

void apply_residual_pattern(x264_rd::MbState& mb, int pattern) {
    mb.cbp_luma = 0;
    mb.cbp_chroma = 0;
    switch (pattern) {
        case 1:
            mb.luma4[0][0][0] = 1; set_nnz(mb, 0, 1); mb.cbp_luma = 1; break;
        case 2:
            mb.luma4[0][0][0] = -1; set_nnz(mb, 0, 1); mb.cbp_luma = 1; break;
        case 3:
            mb.luma4[0][0][0] = 2; mb.luma4[0][0][3] = -1; mb.luma4[0][0][15] = 1;
            set_nnz(mb, 0, 3); mb.cbp_luma = 1; break;
        case 4:
            mb.luma4[0][0][0] = 1; mb.luma4[0][0][1] = -2;
            mb.luma4[0][0][2] = 3; mb.luma4[0][0][15] = -1;
            set_nnz(mb, 0, 4); mb.cbp_luma = 1; break;
        case 5:
            for (int i = 0; i < 16; ++i) mb.luma4[0][0][i] = (i & 1) ? -(i + 1) : (i + 1);
            set_nnz(mb, 0, 16); mb.cbp_luma = 1; break;
        case 6:
            mb.cbp_luma = 15;
            mb.luma16_dc[0][0] = 1; mb.luma16_dc[0][15] = -2; set_nnz(mb, x264_rd::LUMA_DC, 2);
            mb.luma4[0][0][1] = 1; mb.luma4[0][0][15] = -1; set_nnz(mb, 0, 2); break;
        case 7:
            mb.cbp_chroma = 1;
            mb.chroma_dc[0][0] = 1; mb.chroma_dc[0][3] = -1; set_nnz(mb, x264_rd::CHROMA_DC, 2);
            mb.chroma_dc[1][0] = -2; set_nnz(mb, x264_rd::CHROMA_DC + 1, 1); break;
        case 8:
            mb.cbp_chroma = 2;
            mb.chroma_dc[0][0] = 1; mb.chroma_dc[0][3] = -1; set_nnz(mb, x264_rd::CHROMA_DC, 2);
            mb.chroma_dc[1][0] = -2; set_nnz(mb, x264_rd::CHROMA_DC + 1, 1);
            mb.luma4[0][16][1] = 1; mb.luma4[0][16][3] = -2; set_nnz(mb, 16, 2);
            mb.luma4[0][32][1] = 3; set_nnz(mb, 32, 1); break;
        case 9:
            mb.cbp_luma = 1; mb.transform_8x8 = true; mb.pps_transform_8x8_mode = true;
            mb.luma8[0][0][0] = 1; mb.luma8[0][0][5] = -2; mb.luma8[0][0][63] = 1;
            set_nnz(mb, 0, 1); break;
        case 10:
            mb.cbp_luma = 1; mb.transform_8x8 = true; mb.pps_transform_8x8_mode = true;
            mb.luma8[0][0][0] = 1; mb.luma8[0][0][1] = 2; mb.luma8[0][0][4] = -1;
            mb.luma8[0][0][17] = 3; mb.luma8[0][0][63] = -1; set_nnz(mb, 0, 1); break;
        case 11:
            mb.cbp_luma = 2; mb.luma4[0][5][0] = 1; mb.luma4[0][5][15] = -1;
            set_nnz(mb, 5, 2); break;
        case 12:
            mb.cbp_luma = 1; mb.luma4[0][0][0] = 1000; mb.luma4[0][0][1] = -1000;
            mb.luma4[0][0][15] = 1; set_nnz(mb, 0, 3); break;
        default:
            throw std::invalid_argument("invalid residual fixture pattern");
    }
    mb.cbp = (mb.cbp_chroma << 4) | mb.cbp_luma;
}

x264_rd::MbState make_residual_mb(int pattern) {
    x264_rd::MbState mb;
    mb.slice_type = pattern == 6 ? x264_rd::SLICE_TYPE_I : x264_rd::SLICE_TYPE_P;
    mb.mb_type = pattern == 6 ? x264_rd::I_16x16
        : (pattern == 9 || pattern == 10) ? x264_rd::P_8x8 : x264_rd::P_L0;
    mb.partition = (pattern == 9 || pattern == 10) ? x264_rd::D_8x8 : x264_rd::D_16x16;
    mb.sub_partition.fill(x264_rd::D_L0_8x8);
    mb.qp = 26;
    mb.last_qp = 24;
    mb.last_dqp = 0;
    mb.fref[0] = mb.fref[1] = 1;
    mb.intra16x16_pred_mode = 2;
    mb.chroma_pred_mode = 1;
    mb.cbp_left = mb.cbp_top = -1;
    initialise_intra_predictors(mb);
    apply_residual_pattern(mb, pattern);
    return mb;
}

void check_residual_case(
    int id, int pattern, int expected_cavlc, std::int64_t expected_cabac,
    std::uint32_t expected_hash, std::uint32_t expected_nnz_hash) {
    try {
        x264_rd::MbState mb = make_residual_mb(pattern);
        EntropyObservation got = observe_entropy(mb, true);
        expect_eq(got.cavlc_bits, expected_cavlc, "residual CAVLC bits", id);
        expect_eq(got.cabac_f8, expected_cabac, "residual CABAC f8 bits", id);
        expect_eq(got.cabac_hash, expected_hash, "residual CABAC state hash", id);
        expect_eq(got.nnz_hash, expected_nnz_hash, "residual nnz hash", id);
    } catch (const std::exception& error) {
        expect(false, error.what(), id);
    }
}

void run_residual_suite() {
#include "test_residual_cases.inc"
}

x264_rd::MbState rd_fixture() {
    // Header golden case 0: I_4x4, 4:2:0, QP 26, no residual coefficients.
    return make_header_mb(2, 0, 16, 0, 0, 26, 26, 1, 1, 0, 0,
                          3, 3, 3, 3, 2, 1);
}

void test_golomb_and_lambda() {
    expect_eq(x264_rd::bs_size_ue(0), 1, "ue(0)");
    expect_eq(x264_rd::bs_size_ue(1), 3, "ue(1)");
    expect_eq(x264_rd::bs_size_ue(2), 3, "ue(2)");
    expect_eq(x264_rd::bs_size_ue(3), 5, "ue(3)");
    expect_eq(x264_rd::bs_size_ue(8), 7, "ue(8)");
    expect_eq(x264_rd::bs_size_ue_big(255), 17, "ue_big(255)");
    expect_eq(x264_rd::bs_size_ue_big(256), 17, "ue_big(256)");
    expect_eq(x264_rd::bs_size_ue_big(1023), 21, "ue_big(1023)");
    expect_eq(x264_rd::bs_size_se(0), 1, "se(0)");
    expect_eq(x264_rd::bs_size_se(1), 3, "se(1)");
    expect_eq(x264_rd::bs_size_se(-1), 3, "se(-1)");
    expect_eq(x264_rd::bs_size_se(2), 5, "se(2)");
    expect_eq(x264_rd::bs_size_se(-2), 5, "se(-2)");
    expect_eq(x264_rd::bs_size_se(128), 17, "se(128)");
    expect_eq(x264_rd::bs_size_te(1, 123), 1, "te(1,123)");
    expect_eq(x264_rd::bs_size_te(2, 3), 5, "te(2,3)");
    expect_invalid([] { (void)x264_rd::bs_size_ue(255); }, "ue table domain");
    expect_invalid([] { (void)x264_rd::bs_size_te(2, 255); }, "te table domain");

    for (int qp = 0; qp <= 81; ++qp)
        expect_eq(x264_rd::lambda2_for_qp(qp), x264_rd_tables::lambda2_tab[qp],
                  "lambda2 table", qp);
    expect_eq(x264_rd::lambda2_for_qp(-10), x264_rd_tables::lambda2_tab[0], "lambda2 low clamp");
    expect_eq(x264_rd::lambda2_for_qp(100), x264_rd_tables::lambda2_tab[81], "lambda2 high clamp");
}

void test_cabac_copy_and_rd_cost() {
    x264_rd::MbState mb = rd_fixture();
    x264_rd::CabacState initial;
    initial.init_context(mb.slice_type, mb.qp, 0, false);
    x264_rd::CabacState before = initial;
    x264_rd::CabacState output = x264_rd::macroblock_size_cabac(mb, initial);
    expect(initial.f8_bits_encoded == before.f8_bits_encoded, "CABAC caller f8 unchanged");
    expect(initial.state == before.state, "CABAC caller contexts unchanged");
    expect_eq(output.f8_bits_encoded, 10882, "CABAC copy result f8");
    expect_eq(cabac_hash(output), 3048363823u, "CABAC copy result hash");

    constexpr int lambda = 1000;
    constexpr std::int64_t ssd = 12345;
    x264_rd::MbState cavlc_mb = rd_fixture();
    x264_rd::CavlcResult cavlc = x264_rd::macroblock_size_cavlc(cavlc_mb, false);
    x264_rd::MbState cavlc_rd_mb = rd_fixture();
    x264_rd::CabacState unused;
    x264_rd::RdCostResult cavlc_rd = x264_rd::rd_cost_mb_from_ssd(
        cavlc_rd_mb, unused, lambda, ssd, false);
    std::int64_t cavlc_bit_cost = (static_cast<std::int64_t>(cavlc.bits) * lambda + 128) >> 8;
    expect_eq(cavlc_rd.bits, cavlc.bits, "rd_cost CAVLC bits");
    expect_eq(cavlc_rd.bit_cost, cavlc_bit_cost, "rd_cost CAVLC rounding");
    expect_eq(cavlc_rd.cost, std::min<std::int64_t>(ssd + cavlc_bit_cost, x264_rd::COST_MAX),
              "rd_cost CAVLC total");

    x264_rd::MbState cabac_rd_mb = rd_fixture();
    x264_rd::CabacState rd_initial;
    rd_initial.init_context(cabac_rd_mb.slice_type, cabac_rd_mb.qp, 0, false);
    x264_rd::CabacState rd_before = rd_initial;
    x264_rd::RdCostResult cabac_rd = x264_rd::rd_cost_mb_from_ssd(
        cabac_rd_mb, rd_initial, lambda, ssd, true);
    std::int64_t cabac_bit_cost = (10882 * static_cast<std::int64_t>(lambda) + 32768) >> 16;
    expect_eq(cabac_rd.f8_bits, 10882, "rd_cost CABAC f8 bits");
    expect_eq(cabac_rd.bit_cost, cabac_bit_cost, "rd_cost CABAC rounding");
    expect_eq(cabac_rd.cost, std::min<std::int64_t>(ssd + cabac_bit_cost, x264_rd::COST_MAX),
              "rd_cost CABAC total");
    expect(rd_initial.f8_bits_encoded == rd_before.f8_bits_encoded &&
           rd_initial.state == rd_before.state, "rd_cost CABAC copy semantics");
}

void test_skip_and_clamping() {
    const int types[2] = {x264_rd::P_SKIP, x264_rd::B_SKIP};
    const int lambdas[7] = {0, 1, 127, 128, 255, 256, 1000};
    for (int type : types) {
        x264_rd::MbState mb;
        mb.slice_type = type == x264_rd::P_SKIP ? x264_rd::SLICE_TYPE_P : x264_rd::SLICE_TYPE_B;
        mb.mb_type = type;
        x264_rd::CabacState initial;
        initial.init_context(mb.slice_type, 26, 0, false);
        x264_rd::CabacState before = initial;
        for (int lambda : lambdas) {
            std::int64_t ssd = 1000 + lambda;
            x264_rd::RdCostResult result = x264_rd::rd_cost_mb_from_ssd(
                mb, initial, lambda, ssd, false);
            std::int64_t expected_bits = (static_cast<std::int64_t>(lambda) + 128) >> 8;
            expect_eq(result.bit_cost, expected_bits, "skip one-lambda rounding", type);
            expect_eq(result.cost, std::min<std::int64_t>(ssd + expected_bits, x264_rd::COST_MAX),
                      "skip RD total", type);
            expect_eq(result.bits, 0, "skip has no CAVLC payload", type);
            expect_eq(result.f8_bits, 0, "skip has no CABAC payload", type);
        }
        expect(initial.state == before.state && initial.f8_bits_encoded == before.f8_bits_encoded,
               "skip leaves CABAC input unchanged", type);
    }

    x264_rd::MbState mb;
    mb.slice_type = x264_rd::SLICE_TYPE_P;
    mb.mb_type = x264_rd::P_SKIP;
    x264_rd::CabacState cabac;
    x264_rd::RdCostResult clamped = x264_rd::rd_cost_mb_from_ssd(
        mb, cabac, 256 * 20, x264_rd::COST_MAX - 10, false);
    expect_eq(clamped.bit_cost, 20, "clamp fixture bit cost");
    expect_eq(clamped.cost, x264_rd::COST_MAX, "RD cost upper clamp");
    x264_rd::RdCostResult zero = x264_rd::rd_cost_mb_from_ssd(mb, cabac, 0, 0, false);
    expect_eq(zero.cost, 0, "zero RD cost");
}

void test_cavlc_emission_and_overflow() {
    x264_rd::MbState mb = rd_fixture();
    x264_rd::CavlcResult emitted = x264_rd::macroblock_size_cavlc(mb, true);
    expect_eq(emitted.bits, 46, "emitted fixture CAVLC bits");
    expect_eq(emitted.bit_length, emitted.bits - emitted.overflow_penalty,
              "emitted bit length accounting");
    expect_eq(static_cast<std::int64_t>(emitted.bytes.size()), (emitted.bit_length + 7) / 8,
              "emitted byte count");

    x264_rd::MbState overflow_mb;
    overflow_mb.slice_type = x264_rd::SLICE_TYPE_P;
    overflow_mb.mb_type = x264_rd::P_L0;
    overflow_mb.partition = x264_rd::D_16x16;
    overflow_mb.cbp_luma = 1;
    overflow_mb.cbp = 1;
    overflow_mb.qp = 26;
    overflow_mb.last_qp = 24;
    overflow_mb.fref[0] = overflow_mb.fref[1] = 1;
    overflow_mb.profile_idc = 66; // Main profile: RDO_SKIP_BS overflow penalty path.
    overflow_mb.luma4[0][0][0] = 100000;
    set_nnz(overflow_mb, 0, 1);
    x264_rd::CavlcResult overflow = x264_rd::macroblock_size_cavlc(overflow_mb, true);
    expect_eq(overflow.overflow_penalty, 2000, "non-high-profile CAVLC overflow penalty");
    expect_eq(overflow.bits, overflow.bit_length + overflow.overflow_penalty,
              "overflow penalty excluded from emitted bits");
}

void test_invalid_domains() {
    x264_rd::MbState skip;
    skip.mb_type = x264_rd::P_SKIP;
    expect_invalid([&] { (void)x264_rd::macroblock_size_cavlc(skip); }, "CAVLC skip rejection");
    x264_rd::MbState pcm;
    pcm.mb_type = x264_rd::I_PCM;
    expect_invalid([&] { (void)x264_rd::macroblock_size_cabac(pcm, x264_rd::CabacState{}); },
                   "CABAC PCM rejection");
    x264_rd::MbState valid;
    expect_invalid([&] { (void)x264_rd::partition_size_cavlc(valid, -1, x264_rd::PIXEL_16x16); },
                   "partition index domain");
    x264_rd::CabacState cabac;
    expect_invalid([&] { cabac.init_context(x264_rd::SLICE_TYPE_P, x264_rd::QP_MAX_SPEC + 1, 0, false); },
                   "CABAC QP domain");
    expect_invalid([&] { cabac.init_context(x264_rd::SLICE_TYPE_P, 26, 3, false); },
                   "CABAC model domain");
}

} // namespace

int main() {
    try {
        run_header_suite();
        run_residual_suite();
        test_golomb_and_lambda();
        test_cabac_copy_and_rd_cost();
        test_skip_and_clamping();
        test_cavlc_emission_and_overflow();
        test_invalid_domains();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "fatal test exception: %s\n", error.what());
        return 2;
    }
    std::printf("rd-cost CPU tests: %d checks, %d failures\n", checks, failures);
    if (failures) {
        std::printf("FAIL\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
