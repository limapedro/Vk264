#include "fast_rd_pixels.hpp"
#include "c_oracle.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void expect(bool condition, const char* label, int id = -1) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL id=%d: %s\n", id, label);
    }
}

void expect_eq(std::int64_t actual, std::int64_t expected,
               const char* label, int id = -1) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr, "FAIL id=%d: %s (got %lld, expected %lld)\n",
                     id, label, static_cast<long long>(actual),
                     static_cast<long long>(expected));
    }
}

template <typename Function>
void expect_invalid(Function&& function, const char* label, int id = -1) {
    ++g_checks;
    try {
        function();
    } catch (const std::exception&) {
        return;
    } catch (...) {
        ++g_failures;
        std::fprintf(stderr, "FAIL id=%d: %s (non-standard exception)\n",
                     id, label);
        return;
    }
    ++g_failures;
    std::fprintf(stderr, "FAIL id=%d: %s (no exception)\n", id, label);
}

int absolute(int value) { return value < 0 ? -value : value; }

rd_pixels::Plane pattern_plane(int width, int height, int seed) {
    rd_pixels::Plane plane(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            plane.at(x, y) = static_cast<std::uint8_t>(
                (seed + 17 * x + 31 * y + 7 * x * y) % 256);
    return plane;
}

std::vector<std::uint8_t> visible_bytes(const rd_pixels::Plane& plane) {
    std::vector<std::uint8_t> result;
    result.reserve(static_cast<std::size_t>(plane.width * plane.height));
    for (int y = 0; y < plane.height; ++y)
        for (int x = 0; x < plane.width; ++x)
            result.push_back(plane.at(x, y));
    return result;
}

// Independent unpacked 4x4 Hadamard oracle.  It intentionally does not use
// the packed-lane implementation in fast_rd_pixels.cpp.
int naive_satd_4x4(const rd_pixels::Plane& source,
                   const rd_pixels::Plane& prediction, int ox, int oy) {
    int b[16];
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            b[row * 4 + col] = static_cast<int>(source.at(ox + col, oy + row)) -
                               static_cast<int>(prediction.at(ox + col, oy + row));
    for (int row = 0; row < 4; ++row) {
        const int a0 = b[row * 4 + 0];
        const int a1 = b[row * 4 + 1];
        const int a2 = b[row * 4 + 2];
        const int a3 = b[row * 4 + 3];
        b[row * 4 + 0] = a0 + a1 + a2 + a3;
        b[row * 4 + 1] = a0 - a1 + a2 - a3;
        b[row * 4 + 2] = a0 + a1 - a2 - a3;
        b[row * 4 + 3] = a0 - a1 - a2 + a3;
    }
    int magnitude = 0;
    for (int col = 0; col < 4; ++col) {
        const int a0 = b[col];
        const int a1 = b[4 + col];
        const int a2 = b[8 + col];
        const int a3 = b[12 + col];
        magnitude += absolute(a0 + a1 + a2 + a3) +
                     absolute(a0 - a1 + a2 - a3) +
                     absolute(a0 + a1 - a2 - a3) +
                     absolute(a0 - a1 - a2 + a3);
    }
    return magnitude >> 1;
}

int naive_satd_16x16(const rd_pixels::Plane& source,
                     const rd_pixels::Plane& prediction) {
    int sum = 0;
    for (int y = 0; y < 16; y += 4)
        for (int x = 0; x < 16; x += 4)
            sum += naive_satd_4x4(source, prediction, x, y);
    return sum;
}

void expect_metric_case(const rd_pixels::Plane& source,
                        const rd_pixels::Plane& prediction, int id) {
    const std::vector<std::uint8_t> s = visible_bytes(source);
    const std::vector<std::uint8_t> p = visible_bytes(prediction);
    const int sad = fast_rd_pixels::sad_p16(source, prediction);
    const int satd = fast_rd_pixels::satd_p16(source, prediction);
    expect_eq(sad, fast_rd_pixels_c_sad16(s.data(), 16, p.data(), 16),
              "SAD C oracle", id);
    expect_eq(satd, fast_rd_pixels_c_satd16(s.data(), 16, p.data(), 16),
              "SATD C oracle", id);
    expect_eq(satd, naive_satd_16x16(source, prediction),
              "SATD independent unpacked oracle", id);
}

rd_pixels::P16Input make_golden_fixture() {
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

// Larger explicit borders allow the complete search candidate cloud without
// relying on implicit frame-edge expansion.
rd_pixels::P16Input make_search_fixture() {
    rd_pixels::P16Input input = make_golden_fixture();
    rd_pixels::Reference ref0;
    ref0.y = rd_pixels::make_edge_replicated(pattern_plane(64, 64, 11), 32);
    ref0.u = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 23), 16);
    ref0.v = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 29), 16);
    rd_pixels::Reference ref1;
    ref1.y = rd_pixels::make_edge_replicated(pattern_plane(64, 64, 47), 32);
    ref1.u = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 53), 16);
    ref1.v = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 59), 16);
    rd_pixels::Reference ref2;
    ref2.y = rd_pixels::make_edge_replicated(pattern_plane(64, 64, 71), 32);
    ref2.u = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 83), 16);
    ref2.v = rd_pixels::make_edge_replicated(pattern_plane(32, 32, 89), 16);
    input.references = {ref0, ref1, ref2};
    input.reference = 0;
    input.mv = {0, 0};
    input.mvp = {0, 0};
    return input;
}

fast_search::RefInput make_ref_input(int ref) {
    fast_search::RefInput input;
    input.ref = ref;
    input.mvp = {0, 0};
    input.refCost = ref == 0 ? 3 : 0;
    input.minFull = {-8, -8};
    input.maxFull = {8, 8};
    input.minQpel = {-32, -32};
    input.maxQpel = {31, 31};
    return input;
}

fast_rd_pixels::PixelRdInput make_direct_rd_input(
    const rd_pixels::P16Input& pixels, rd_pixels::EntropyMode mode) {
    fast_rd_pixels::PixelRdInput input;
    input.pixels = pixels;
    input.search_input = make_ref_input(pixels.reference);
    input.search_input.mvp = fast_rd_pixels::to_search_mv(pixels.mvp);
    input.search_input.refCost = 3;
    input.candidate.ref = pixels.reference;
    input.candidate.mv = fast_rd_pixels::to_search_mv(pixels.mv);
    input.candidate.costExclRef = 100;
    input.candidate.costInclRef = 103;
    input.candidate.costMv = fast_rd_pixels::x264_motion_cost(
        pixels.qp, input.candidate.mv, input.search_input.mvp, 32);
    input.reference_count = static_cast<int>(pixels.references.size());
    input.mode = mode;
    input.early_terminate = false;
    input.satd = 100;
    return input;
}

void test_pixel_metrics() {
    rd_pixels::Plane source = pattern_plane(16, 16, 3);
    rd_pixels::Plane inverse = source;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x)
            inverse.at(x, y) = static_cast<std::uint8_t>(255 - source.at(x, y));
    expect_eq(fast_rd_pixels::sad_p16(source, inverse), 32662,
              "pattern SAD golden", 1);
    expect_eq(fast_rd_pixels::satd_p16(source, inverse), 53832,
              "pattern SATD golden", 1);
    expect_metric_case(source, inverse, 1);

    rd_pixels::Plane zero(16, 16, 0, 0);
    rd_pixels::Plane one(16, 16, 0, 1);
    expect_eq(fast_rd_pixels::sad_p16(zero, one), 256,
              "constant SAD golden", 2);
    expect_eq(fast_rd_pixels::satd_p16(zero, one), 128,
              "constant SATD golden", 2);
    expect_metric_case(zero, one, 2);
    expect_metric_case(source, source, 3);

    std::uint32_t random = 1;
    for (int test = 0; test < 40; ++test) {
        rd_pixels::Plane a(16, 16);
        rd_pixels::Plane b(16, 16);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                random = random * 1664525u + 1013904223u;
                a.at(x, y) = static_cast<std::uint8_t>(random >> 24);
                random = random * 1664525u + 1013904223u;
                if (test % 3 == 0)
                    b.at(x, y) = static_cast<std::uint8_t>(255 - (random >> 24));
                else if (test % 3 == 1)
                    b.at(x, y) = static_cast<std::uint8_t>((x + y) & 1 ? 255 : 0);
                else
                    b.at(x, y) = static_cast<std::uint8_t>(random >> 24);
            }
        }
        expect_metric_case(a, b, 10 + test);
    }

    const rd_pixels::P16Input base = make_golden_fixture();
    fast_rd_pixels::PixelCostModel model(base, 32);
    const fast_search::MV mvs[] = {
        {0, 0}, {5, -3}, {-3, 2}, {1, 0}, {-1, -1}
    };
    int id = 100;
    for (int ref = 0; ref < 2; ++ref) {
        for (fast_search::MV mv : mvs) {
            const rd_pixels::P16Input candidate = fast_rd_pixels::make_pixel_candidate(
                base, ref, mv, fast_rd_pixels::to_search_mv(base.mvp));
            const rd_pixels::P16Prediction prediction =
                rd_pixels::motion_compensate_p16(candidate);
            const std::vector<std::uint8_t> s = visible_bytes(base.source_y);
            const std::vector<std::uint8_t> p = visible_bytes(prediction.y);
            expect_eq(model.distortion(ref, mv, fast_search::Metric::Sad),
                      fast_rd_pixels_c_sad16(s.data(), 16, p.data(), 16),
                      "MC-backed search SAD", id++);
            expect_eq(model.distortion(ref, mv, fast_search::Metric::Satd),
                      fast_rd_pixels_c_satd16(s.data(), 16, p.data(), 16),
                      "MC-backed search SATD", id++);
        }
    }
}

void test_mvd_cost() {
    const int qps[] = {0, 16, 23, 26, 51};
    const int mvds[] = {-32, -17, -4, -3, -2, -1, 0, 1, 2, 3, 4, 17, 32};
    int id = 200;
    for (int qp : qps) {
        expect_eq(fast_rd_pixels::x264_lambda_for_qp(qp),
                  fast_rd_pixels_c_lambda(qp), "lambda table C oracle", id++);
        for (int mvd : mvds)
            expect_eq(fast_rd_pixels::x264_mvd_component_cost(qp, mvd, 32),
                      fast_rd_pixels_c_mvd_component(qp, mvd, 32),
                      "MVD component C oracle", id++);
    }

    const int expected_qp26[] = {32, 29, 24, 19, 4, 19, 24, 29, 32};
    for (int i = 0; i < 9; ++i)
        expect_eq(fast_rd_pixels::x264_mvd_component_cost(26, i - 4, 32),
                  expected_qp26[i], "QP26 exact MVD golden", 300 + i);
    expect_eq(fast_rd_pixels::x264_mvd_component_cost(51, 0, 32), 65,
              "QP51 zero-MVD table value", 310);
    expect_eq(fast_rd_pixels::x264_mvd_component_cost(51, 1, 32), 338,
              "QP51 one-MVD table value", 311);
    expect_eq(fast_rd_pixels::x264_motion_cost(26, {5, -3}, {1, 1}, 32), 64,
              "exact lambda*MVD sum", 312);
    expect_eq(x264_rd::lambda2_for_qp(26), 5851,
              "RD lambda2 remains distinct", 313);
    expect_eq(fast_rd_pixels::x264_lambda_for_qp(26), 5,
              "search lambda is not RD lambda2", 314);

    expect_invalid([] { fast_rd_pixels::x264_lambda_for_qp(-1); },
                   "negative lambda QP rejected", 320);
    expect_invalid([] { fast_rd_pixels::x264_lambda_for_qp(52); },
                   "large lambda QP rejected", 321);
    expect_invalid([] { fast_rd_pixels::x264_mvd_component_cost(26, 0, 0); },
                   "zero mv_range rejected", 322);
    expect_invalid([] { fast_rd_pixels::x264_mvd_component_cost(26, 257, 32); },
                   "out-of-table MVD rejected", 323);
    expect_eq(fast_rd_pixels_c_mvd_component(26, 257, 32), -1,
              "C oracle reports invalid MVD", 324);
}

void check_search_reference(const rd_pixels::P16Input& base,
                            const std::vector<fast_search::RefInput>& refs,
                            fast_rd_pixels::PixelCostModel& model,
                            const fast_search::RefResult& current,
                            int id) {
    expect_eq(current.costInclRef, current.costExclRef + refs[id].refCost,
              "search reference-cost total", 400 + id);
    const rd_pixels::P16Input candidate = fast_rd_pixels::make_pixel_candidate(
        base, current.ref, current.mv, refs[id].mvp);
    const rd_pixels::P16Prediction prediction =
        rd_pixels::motion_compensate_p16(candidate);
    const std::vector<std::uint8_t> s = visible_bytes(base.source_y);
    const std::vector<std::uint8_t> p = visible_bytes(prediction.y);
    const int expected_satd =
        fast_rd_pixels_c_satd16(s.data(), 16, p.data(), 16);
    expect_eq(model.distortion(current.ref, current.mv, fast_search::Metric::Satd),
              expected_satd, "search result real SATD", 410 + id);
    if (!current.earlyExit) {
        const int motion = fast_rd_pixels::x264_motion_cost(
            base.qp, current.mv, refs[id].mvp, 32);
        expect_eq(current.costExclRef, expected_satd + motion,
                  "search final SATD plus exact MVD", 420 + id);
        expect_eq(current.costMv, motion, "search costMv refresh", 430 + id);
    }
}

void test_search_integration() {
    const rd_pixels::P16Input base = make_search_fixture();
    fast_rd_pixels::PixelCostModel model(base, 32);
    for (int count = 1; count <= 3; ++count) {
        std::vector<fast_search::RefInput> refs;
        for (int ref = 0; ref < count; ++ref)
            refs.push_back(make_ref_input(ref));
        fast_search::SearchOptions options;
        options.meRange = 4;
        options.earlyTerminate = false;
        fast_search::Trace trace;
        const fast_search::MultiResult searched =
            fast_search::searchP16(refs, model, options, &trace);
        const int id = 500 + count;
        expect(searched.bestRef >= 0, "real search returned winner", id);
        expect(!trace.empty(), "real search emitted trace", id);
        bool saw_satd = false;
        bool saw_qpel = false;
        for (const fast_search::Eval& eval : trace) {
            saw_satd = saw_satd || eval.phase == fast_search::Phase::SatdReseed;
            saw_qpel = saw_qpel || eval.phase == fast_search::Phase::QuarterPel;
        }
        expect(saw_satd && saw_qpel, "subme=6 real SATD refinement phases", id);
        for (std::size_t i = 0; i < searched.refs.size(); ++i)
            check_search_reference(base, refs, model, searched.refs[i],
                                   static_cast<int>(i));
        if (searched.bestRef >= 0) {
            const fast_search::RefResult& winner =
                searched.refs[static_cast<std::size_t>(searched.bestRef)];
            expect(winner.mv == searched.bestMv, "winner MV connection", id);
            expect_eq(searched.bestCost, winner.costInclRef,
                      "winner cost includes reference cost", id);
        }
    }

    // Identical references tie strictly in favor of the earlier input.
    rd_pixels::P16Input tied_base = base;
    tied_base.references[1] = tied_base.references[0];
    std::vector<fast_search::RefInput> tied_refs = {make_ref_input(0), make_ref_input(1)};
    tied_refs[0].refCost = 0;
    tied_refs[1].refCost = 0;
    fast_rd_pixels::PixelCostModel tied_model(tied_base, 32);
    fast_search::SearchOptions options;
    options.meRange = 4;
    options.earlyTerminate = false;
    const fast_search::MultiResult tied = fast_search::searchP16(
        tied_refs, tied_model, options);
    expect_eq(tied.bestRef, 0, "strict reference tie keeps first", 600);
    expect_eq(tied.refs[0].costInclRef, tied.refs[1].costInclRef,
              "identical reference costs tie", 601);
    tied_refs[0].refCost = 5;
    const fast_search::MultiResult weighted = fast_search::searchP16(
        tied_refs, tied_model, options);
    expect_eq(weighted.bestRef, 1, "reference cost changes winner", 602);
    expect_eq(weighted.refs[0].costInclRef - weighted.refs[0].costExclRef, 5,
              "first reference cost is outside motionCost", 603);
    expect_eq(weighted.refs[1].costInclRef - weighted.refs[1].costExclRef, 0,
              "second reference cost is outside motionCost", 604);

    // End-to-end convenience path: the winner is converted back to a real
    // producer input and its measured state/SSD drive final RD.
    fast_rd_pixels::PixelSearchInput search_input;
    search_input.pixels = base;
    search_input.refs = {make_ref_input(0), make_ref_input(1), make_ref_input(2)};
    search_input.options = options;
    search_input.mv_range = 32;
    search_input.mode = rd_pixels::EntropyMode::Cavlc;
    search_input.rd_early_terminate = false;
    fast_search::Trace end_trace;
    const fast_rd_pixels::PixelSearchResult integrated =
        fast_rd_pixels::search_and_evaluate_p16(search_input, &end_trace);
    expect(integrated.has_winner, "end-to-end search has winner", 610);
    expect(integrated.rd.evaluated, "end-to-end real RD evaluated", 611);
    expect_eq(integrated.rd.ssd, integrated.rd.producer.ssd,
              "end-to-end measured SSD connection", 612);
    expect_eq(integrated.rd.rd.cost, integrated.rd.producer.rd.cost,
              "end-to-end producer RD connection", 613);
    expect_eq(integrated.rd.gate.rd16x16, integrated.rd.rd.cost,
              "end-to-end final gate RD", 614);
    if (integrated.has_winner) {
        const fast_search::RefResult& winner =
            integrated.search.refs[static_cast<std::size_t>(integrated.search.bestRef)];
        expect_eq(integrated.rd.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))],
                  winner.ref, "end-to-end reference cache", 615);
        expect_eq(integrated.rd.mb.mvd[0][0][0],
                  winner.mv.x - search_input.refs[integrated.search.bestRef].mvp.x,
                  "end-to-end MVD x", 616);
        expect_eq(integrated.rd.mb.mvd[0][0][1],
                  winner.mv.y - search_input.refs[integrated.search.bestRef].mvp.y,
                  "end-to-end MVD y", 617);
    }
}

void check_independent_rd(const fast_rd_pixels::PixelRdInput& input,
                          const fast_rd_pixels::PixelRdResult& result, int id) {
    expect(result.evaluated, "real RD evaluated", id);
    if (!result.evaluated)
        return;
    const rd_pixels::P16RdResult& producer = result.producer;
    const bool use_cabac = input.mode == rd_pixels::EntropyMode::Cabac;
    expect_eq(result.ssd, producer.ssd, "real SSD connection", id);
    expect_eq(result.rd.cost, producer.rd.cost, "producer selected RD agreement", id);
    expect_eq(result.gate.rd16x16, result.rd.cost, "final gate RD connection", id);
    expect_eq(result.mb.cbp, producer.mb.cbp, "canonical producer CBP state", id);
    expect_eq(result.mb.mvd[0][0][0], input.pixels.mv.x - input.pixels.mvp.x,
              "real state MVD x", id);
    expect_eq(result.mb.mvd[0][0][1], input.pixels.mv.y - input.pixels.mvp.y,
              "real state MVD y", id);
    expect_eq(result.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))],
              input.pixels.reference, "real state reference cache", id);

    x264_rd::MbState independent_mb = producer.mb;
    x264_rd::CabacState independent_cabac;
    if (use_cabac)
        independent_cabac.init_context(x264_rd::SLICE_TYPE_P, input.pixels.qp, 0, false);
    const x264_rd::RdCostResult independent = x264_rd::rd_cost_mb_from_ssd(
        independent_mb, independent_cabac, producer.lambda2, producer.ssd, use_cabac);
    expect_eq(result.rd.bits, independent.bits, "independent CAVLC bits", id);
    expect_eq(result.rd.f8_bits, independent.f8_bits, "independent CABAC f8 bits", id);
    expect_eq(result.rd.bit_cost, independent.bit_cost, "independent RD bit cost", id);
    expect_eq(result.rd.cost, independent.cost, "independent final RD", id);

    std::int64_t expected_bit_cost = 0;
    if (use_cabac) {
        expected_bit_cost = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(producer.cabac.f8_bits_encoded) *
             static_cast<std::uint64_t>(producer.lambda2) + 32768) >> 16);
        expect_eq(result.rd.f8_bits, producer.cabac.f8_bits_encoded,
                  "producer CABAC observation", id);
    } else {
        expected_bit_cost = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(producer.cavlc.bits) *
             static_cast<std::uint64_t>(producer.lambda2) + 128) >> 8);
        expect_eq(result.rd.bits, producer.cavlc.bits,
                  "producer CAVLC observation", id);
    }
    expect_eq(result.rd.bit_cost, expected_bit_cost, "independent entropy rounding", id);
    expect_eq(result.rd.cost, std::min<std::int64_t>(
                  producer.ssd + expected_bit_cost, x264_rd::COST_MAX),
              "SSD plus rounded bit cost", id);

    expect_eq(result.compatibility.mb.cbp_luma, 0,
              "legacy state has zero luma CBP", id);
    expect_eq(result.compatibility.mb.cbp_chroma, 0,
              "legacy state has zero chroma CBP", id);
    expect_eq(result.compatibility.gate.rd16x16, result.compatibility.rd.cost,
              "legacy gate retains zero-residual RD", id);
}

void test_real_rd() {
    const rd_pixels::P16Input golden = make_golden_fixture();
    for (int mode_index = 0; mode_index < 2; ++mode_index) {
        const rd_pixels::EntropyMode mode = mode_index == 0
            ? rd_pixels::EntropyMode::Cavlc : rd_pixels::EntropyMode::Cabac;
        const fast_rd_pixels::PixelRdInput input =
            make_direct_rd_input(golden, mode);
        const fast_rd_pixels::PixelRdResult result =
            fast_rd_pixels::evaluate_p16_rd_pixels(input);
        const int id = 700 + mode_index;
        check_independent_rd(input, result, id);
        expect_eq(result.producer.cbp_luma, 15, "real golden CBP luma", id);
        expect_eq(result.producer.cbp_chroma, 2, "real golden CBP chroma", id);
        expect_eq(result.mb.cbp, 1583, "real packed CBP/NNZ", id);
        expect_eq(result.producer.ssd_luma, 8056, "real golden luma SSD", id);
        expect_eq(result.producer.ssd_chroma_u, 1661, "real golden U SSD", id);
        expect_eq(result.producer.ssd_chroma_v, 2087, "real golden V SSD", id);
        expect_eq(result.producer.ssd, 11804, "real golden total SSD", id);
        expect_eq(result.producer.cavlc.bits, 2226, "real golden CAVLC bits", id);
        expect_eq(result.producer.cabac.f8_bits_encoded, 612808,
                  "real golden CABAC f8 bits", id);
        expect_eq(result.rd.cost, mode_index == 0 ? 62680 : 66515,
                  "real golden final RD", id);
        expect(result.compatibility.rd.cost != result.rd.cost,
               "producer RD differs from zero-residual compatibility RD", id);
        if (mode_index == 0)
            expect_eq(result.compatibility.rd.cost, 12193,
                      "legacy zero-residual CAVLC RD", id);
        expect(!result.producer.luma_decimated,
               "golden case does not take luma decimation", id);
    }

    // Zero residual is a real producer case too, not a synthetic SSD input.
    rd_pixels::P16Input zero = golden;
    const rd_pixels::P16Prediction zero_prediction =
        rd_pixels::motion_compensate_p16(zero);
    zero.source_y = zero_prediction.y;
    zero.source_u = zero_prediction.u;
    zero.source_v = zero_prediction.v;
    const fast_rd_pixels::PixelRdInput zero_input =
        make_direct_rd_input(zero, rd_pixels::EntropyMode::Cavlc);
    const fast_rd_pixels::PixelRdResult zero_result =
        fast_rd_pixels::evaluate_p16_rd_pixels(zero_input);
    check_independent_rd(zero_input, zero_result, 710);
    expect_eq(zero_result.producer.ssd, 0, "zero-residual measured SSD", 711);
    expect_eq(zero_result.producer.cavlc.bits, 17, "zero-residual CAVLC bits", 712);
    expect_eq(zero_result.rd.cost, 389, "zero-residual final RD", 713);

    // QP51 exercises the producer's enabled DCT decimation path through the
    // integration adapter; no disable option is silently introduced.
    rd_pixels::P16Input high = golden;
    high.qp = 51;
    const fast_rd_pixels::PixelRdInput high_input =
        make_direct_rd_input(high, rd_pixels::EntropyMode::Cavlc);
    const fast_rd_pixels::PixelRdResult high_result =
        fast_rd_pixels::evaluate_p16_rd_pixels(high_input);
    check_independent_rd(high_input, high_result, 720);
    expect(high_result.producer.luma_decimated, "QP51 luma decimation enabled", 721);
    expect_eq(high_result.producer.cbp_luma, 8, "QP51 decimated CBP", 722);
    expect_eq(high_result.producer.ssd, 2214290, "QP51 measured SSD", 723);
    expect_eq(high_result.rd.cost, 5097054, "QP51 final RD", 724);

    // The existing RD adapter's COST_MAX clamp is checked independently with
    // an explicit arithmetic input; this is not substituted for producer SSD.
    const rd_pixels::P16RdResult producer =
        rd_pixels::produce_p16_rd(golden, rd_pixels::EntropyMode::Cavlc);
    x264_rd::MbState clamp_mb = producer.mb;
    x264_rd::CabacState clamp_cabac;
    const x264_rd::RdCostResult clamped = x264_rd::rd_cost_mb_from_ssd(
        clamp_mb, clamp_cabac, producer.lambda2, x264_rd::COST_MAX, false);
    expect_eq(clamped.cost, x264_rd::COST_MAX, "RD COST_MAX clamp", 730);
}

void test_gate_behavior() {
    const rd_pixels::P16Input golden = make_golden_fixture();
    fast_rd_pixels::PixelRdInput input =
        make_direct_rd_input(golden, rd_pixels::EntropyMode::Cavlc);
    input.early_terminate = true;
    input.satd = 100;
    input.candidate.costExclRef = 147;
    input.candidate.costInclRef = 150; // exactly satd*3/2
    fast_rd_pixels::PixelRdResult result =
        fast_rd_pixels::evaluate_p16_rd_pixels(input);
    expect(result.evaluated, "P16 equality gate evaluates", 800);
    expect(result.gate.evaluate_rd16x16, "P16 equality gate flag", 801);
    expect_eq(result.gate.threshold, 126, "P16 early threshold", 802);

    // The +1 case is blocked before producer validation/entropy initialization.
    input.candidate.costExclRef = 148;
    input.candidate.costInclRef = 151;
    input.pixels.qp = 99;
    input.mode = rd_pixels::EntropyMode::Cabac;
    result = fast_rd_pixels::evaluate_p16_rd_pixels(input);
    expect(!result.evaluated, "P16 above equality gate is blocked", 803);
    expect(!result.gate.evaluate_rd16x16, "P16 blocked gate flag", 804);
    expect_eq(result.gate.rd16x16, x264_rd::COST_MAX,
              "blocked gate remains pending", 805);
    expect(!result.compatibility.evaluated,
           "blocked compatibility evaluation is early return", 806);

    input = make_direct_rd_input(golden, rd_pixels::EntropyMode::Cavlc);
    input.early_terminate = false;
    input.candidate.costExclRef = 999997;
    input.candidate.costInclRef = 1000000;
    result = fast_rd_pixels::evaluate_p16_rd_pixels(input);
    expect(result.evaluated, "disabled early termination evaluates", 810);
    expect_eq(result.gate.threshold, x264_rd::COST_MAX,
              "disabled early termination threshold", 811);

    input = make_direct_rd_input(golden, rd_pixels::EntropyMode::Cabac);
    input.early_terminate = false;
    input.existing_rd16x16 = 456;
    input.pixels.qp = 99; // would fail in the producer if it were called
    result = fast_rd_pixels::evaluate_p16_rd_pixels(input);
    expect(!result.evaluated, "existing RD suppresses producer evaluation", 812);
    expect_eq(result.gate.rd16x16, 456, "existing RD value preserved", 813);
    expect(!result.compatibility.evaluated,
           "existing RD compatibility early return", 814);

    // Strict < partition gates remain distinct from the P16 <= gate.
    fast_rd::P16GateInput partition;
    partition.satd = 100;
    partition.early_terminate = true;
    partition.cost16x8 = 126;
    partition.supplied_rd16x8 = 777;
    fast_rd::P16GateResult partition_result = fast_rd::p16_rd_gate(partition);
    expect_eq(partition_result.rd16x8, x264_rd::COST_MAX,
              "partition equality is gated", 820);
    partition.cost16x8 = 125;
    partition_result = fast_rd::p16_rd_gate(partition);
    expect_eq(partition_result.rd16x8, 777,
              "partition below threshold is used", 821);
}

void test_profile_and_validation() {
    expect(fast_rd_pixels::kDctDecimationEnabled,
           "DCT decimation choice is explicit", 900);
    expect_eq(rd_pixels::kP16Profile.subme, 6, "profile subme", 901);
    expect_eq(rd_pixels::kP16Profile.bit_depth, 8, "profile bit depth", 902);
    expect_eq(rd_pixels::kP16Profile.chroma_format_420, 1, "profile 4:2:0", 903);
    expect_eq(rd_pixels::kP16Profile.weighted_prediction, 0,
              "profile no weighted prediction", 904);
    expect_eq(rd_pixels::kP16Profile.psy_enabled, 0, "profile no psy", 905);
    expect_eq(rd_pixels::kP16Profile.chroma_lambda2_offset, 256,
              "profile no-psy chroma offset", 906);
    expect_eq(rd_pixels::kP16Profile.deblock_rdo, 0, "profile no deblock RDO", 907);
    expect_eq(rd_pixels::kP16Profile.transform_8x8, 0, "profile 4x4 transform", 908);
    expect_eq(rd_pixels::kP16Profile.trellis, 0, "profile no trellis", 909);

    const rd_pixels::P16Input base = make_golden_fixture();
    const rd_pixels::P16Input candidate = fast_rd_pixels::make_pixel_candidate(
        base, 0, {2, 3}, {1, -1});
    expect_eq(base.reference, 1, "candidate creation leaves base reference", 910);
    expect_eq(base.mv.x, 5, "candidate creation leaves base MV", 911);
    expect_eq(candidate.reference, 0, "candidate reference selection", 912);
    expect_eq(candidate.mv.x, 2, "candidate MV x conversion", 913);
    expect_eq(candidate.mv.y, 3, "candidate MV y conversion", 914);
    expect_eq(candidate.mvp.x, 1, "candidate MVP x conversion", 915);
    expect_eq(candidate.mvp.y, -1, "candidate MVP y conversion", 916);

    fast_rd_pixels::PixelRdInput mismatch =
        make_direct_rd_input(base, rd_pixels::EntropyMode::Cavlc);
    mismatch.candidate.mv = {0, 0};
    expect_invalid([&] { fast_rd_pixels::evaluate_p16_rd_pixels(mismatch); },
                   "candidate/pixel MV mismatch rejected", 920);
    mismatch = make_direct_rd_input(base, rd_pixels::EntropyMode::Cavlc);
    mismatch.search_input.mvp = {0, 0};
    expect_invalid([&] { fast_rd_pixels::evaluate_p16_rd_pixels(mismatch); },
                   "candidate/search MVP mismatch rejected", 921);
    mismatch = make_direct_rd_input(base, rd_pixels::EntropyMode::Cavlc);
    mismatch.reference_count = 1;
    expect_invalid([&] { fast_rd_pixels::evaluate_p16_rd_pixels(mismatch); },
                   "reference count mismatch rejected", 922);

    fast_rd_pixels::PixelCostModel model(base, 32);
    expect_invalid([&] { model.distortion(2, {0, 0}, fast_search::Metric::Sad); },
                   "model reference bounds", 923);
    expect_invalid([&] { model.distortion(0, {0, 0},
                                         static_cast<fast_search::Metric>(99)); },
                   "model metric bounds", 924);
    expect_invalid([] {
        rd_pixels::Plane small(8, 8);
        rd_pixels::Plane large(16, 16);
        fast_rd_pixels::sad_p16(small, large);
    }, "metric plane dimensions", 925);
}

} // namespace

int main() {
    try {
        test_pixel_metrics();
        test_mvd_cost();
        test_search_integration();
        test_real_rd();
        test_gate_behavior();
        test_profile_and_validation();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "fast_rd_pixels_cpu fatal exception: %s\n", error.what());
        return 2;
    }

    if (g_failures) {
        std::printf("fast_rd_pixels_cpu: FAIL checks=%d failures=%d groups=6\n",
                    g_checks, g_failures);
        return 1;
    }
    std::printf("fast_rd_pixels_cpu: PASS checks=%d failures=0 groups=6\n",
                g_checks);
    return 0;
}
