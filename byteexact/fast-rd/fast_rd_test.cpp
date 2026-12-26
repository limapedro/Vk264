#include "fast_rd.hpp"

#include <algorithm>
#include <cstddef>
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

void expect_mv(fast_search::MV actual, fast_search::MV expected,
               const char* label, int id = -1) {
    expect(actual == expected, label, id);
}

int absolute(int value) {
    return value < 0 ? -value : value;
}

// Analytic, deterministic costs.  Distortion and MV cost are search inputs;
// ssd is a separate explicit input for the RD adapter, not a pixel SSD
// implementation.
class SyntheticModel final : public fast_search::CostModel {
public:
    int distortion(int ref, fast_search::MV mv,
                   fast_search::Metric metric) override {
        const fast_search::MV target = target_for(ref);
        const int dx = absolute(mv.x - target.x);
        const int dy = absolute(mv.y - target.y);
        if (metric == fast_search::Metric::Sad)
            return 3 * (dx + dy) + 7 + 5 * ref;
        return 2 * (dx * dx + dy * dy) + (dx + dy) + 11 + 3 * ref;
    }

    int motionCost(int ref, fast_search::MV mv,
                   fast_search::MV mvp) override {
        (void)ref;
        return 2 * (absolute(mv.x - mvp.x) + absolute(mv.y - mvp.y));
    }

    std::int64_t ssd(int ref, fast_search::MV mv) const {
        const fast_search::MV target = target_for(ref);
        const std::int64_t dx = mv.x - target.x;
        const std::int64_t dy = mv.y - target.y;
        return 100000 + 1009 * ref + 37 * dx * dx + 41 * dy * dy +
               11 * (dx < 0 ? -dx : dx) + 11 * (dy < 0 ? -dy : dy);
    }

private:
    fast_search::MV target_for(int ref) const {
        if (ref == 0)
            return {4, -4};
        if (ref == 1)
            return {0, 0};
        if (ref == 2)
            return {-3, 5};
        throw std::invalid_argument("synthetic model reference domain");
    }
};

fast_search::RefInput make_ref_input(int ref) {
    fast_search::RefInput input;
    input.ref = ref;
    input.mvp = {0, 0};
    input.refCost = ref == 0 ? 3 : 0;
    if (ref == 0)
        input.predictors = {fast_search::MV{4, -4}, fast_search::MV{0, 0}};
    else
        input.predictors = {fast_search::MV{4, 4}};
    input.minFull = {-8, -8};
    input.maxFull = {8, 8};
    input.minQpel = {-32, -32};
    input.maxQpel = {31, 31};
    return input;
}

// Separate fixture constructor for the oracle.  It intentionally does not
// call the production state adapter.
x264_rd::MbState reference_p16_state(const fast_search::RefInput& input,
                                     const fast_search::RefResult& candidate,
                                     int reference_count, int qp) {
    x264_rd::MbState mb;
    mb.slice_type = x264_rd::SLICE_TYPE_P;
    mb.mb_type = x264_rd::P_L0;
    mb.partition = x264_rd::D_16x16;
    mb.fref[0] = reference_count;
    mb.fref[1] = 1;
    mb.qp = qp;
    mb.last_qp = qp;
    mb.last_dqp = 0;
    mb.cbp_luma = 0;
    mb.cbp_chroma = 0;
    mb.cbp = 0;
    mb.cbp_left = -1;
    mb.cbp_top = -1;
    for (int block = 0; block < 16; ++block)
        mb.ref[0][x264_rd::cache_index(x264_rd::scan8(block))] = candidate.ref;
    mb.mvd[0][0][0] = candidate.mv.x - input.mvp.x;
    mb.mvd[0][0][1] = candidate.mv.y - input.mvp.y;
    return mb;
}

// Independent arithmetic oracle for the analyse.c gate.  It is kept separate
// from fast_rd::p16_rd_gate so the boundary tests compare two implementations.
fast_rd::P16GateResult reference_gate(const fast_rd::P16GateInput& input) {
    fast_rd::P16GateResult result;
    result.threshold = input.early_terminate
        ? input.satd * 5 / 4 + 1
        : x264_rd::COST_MAX;
    result.rd16x16 = input.existing_rd16x16;
    result.evaluate_rd16x16 =
        input.existing_rd16x16 == x264_rd::COST_MAX &&
        (!input.early_terminate ||
         input.me16_cost <= input.satd * 3 / 2);
    if (input.cost16x8 < result.threshold)
        result.rd16x8 = input.supplied_rd16x8;
    if (input.cost8x16 < result.threshold)
        result.rd8x16 = input.supplied_rd8x16;
    if (input.cost8x8 < result.threshold)
        result.rd8x8 = input.supplied_rd8x8;
    return result;
}

void check_gate_equal(const fast_rd::P16GateResult& actual,
                      const fast_rd::P16GateResult& expected, int id) {
    expect_eq(actual.threshold, expected.threshold, "gate threshold", id);
    expect(actual.evaluate_rd16x16 == expected.evaluate_rd16x16,
           "gate P16 evaluation decision", id);
    expect_eq(actual.rd16x16, expected.rd16x16, "gate P16 cost", id);
    expect_eq(actual.rd16x8, expected.rd16x8, "gate 16x8 cost", id);
    expect_eq(actual.rd8x16, expected.rd8x16, "gate 8x16 cost", id);
    expect_eq(actual.rd8x8, expected.rd8x8, "gate 8x8 cost", id);
}

void check_selection(int rd16, int rd16x8, int rd8x16, int rd8x8,
                     int expected_type, int expected_partition,
                     int expected_cost, int id) {
    const fast_rd::P16InterSelection selected =
        fast_rd::select_p16_inter_rd(rd16, rd16x8, rd8x16, rd8x8);
    expect_eq(selected.mb_type, expected_type, "selection macroblock type", id);
    expect_eq(selected.partition, expected_partition, "selection partition", id);
    expect_eq(selected.cost, expected_cost, "selection cost", id);
}

void test_gate_and_selection() {
    // satd=100 gives P16 limit 150 and shared threshold 126.
    fast_rd::P16GateInput boundary;
    boundary.satd = 100;
    boundary.early_terminate = true;
    boundary.me16_cost = 150;
    fast_rd::P16GateResult gate = fast_rd::p16_rd_gate(boundary);
    expect(gate.evaluate_rd16x16, "P16 <= 3/2 boundary evaluates", 1);
    expect_eq(gate.threshold, 126, "early threshold arithmetic", 1);

    boundary.me16_cost = 151;
    gate = fast_rd::p16_rd_gate(boundary);
    expect(!gate.evaluate_rd16x16, "P16 above 3/2 boundary is gated", 2);

    boundary.me16_cost = 0;
    boundary.existing_rd16x16 = 456;
    gate = fast_rd::p16_rd_gate(boundary);
    expect(!gate.evaluate_rd16x16, "existing P16 RD suppresses evaluation", 3);
    expect_eq(gate.rd16x16, 456, "existing P16 RD is preserved", 3);

    boundary.existing_rd16x16 = x264_rd::COST_MAX;
    boundary.cost16x8 = 126;
    boundary.supplied_rd16x8 = 777;
    gate = fast_rd::p16_rd_gate(boundary);
    expect_eq(gate.rd16x8, x264_rd::COST_MAX,
              "partition cost equal to threshold is gated", 4);
    boundary.cost16x8 = 125;
    gate = fast_rd::p16_rd_gate(boundary);
    expect_eq(gate.rd16x8, 777, "partition cost below threshold is used", 4);

    boundary.early_terminate = false;
    boundary.me16_cost = 1000000;
    gate = fast_rd::p16_rd_gate(boundary);
    expect(gate.evaluate_rd16x16, "disabled early termination evaluates P16", 5);
    expect_eq(gate.threshold, x264_rd::COST_MAX,
              "disabled early termination threshold", 5);

    // Deterministic comparison against the independent gate oracle.
    for (int i = 0; i < 24; ++i) {
        fast_rd::P16GateInput input;
        input.satd = 80 + i * 7;
        input.early_terminate = (i & 1) != 0;
        input.me16_cost = (i % 4 == 0) ? input.satd * 3 / 2
            : (i % 4 == 1) ? input.satd * 3 / 2 + 1 : 100 + i * 31;
        input.existing_rd16x16 = (i % 6 == 0) ? 4000 + i : x264_rd::COST_MAX;
        const int threshold = input.early_terminate
            ? input.satd * 5 / 4 + 1 : x264_rd::COST_MAX;
        input.cost16x8 = threshold == x264_rd::COST_MAX
            ? 1000 + i : threshold + (i % 3) - 1;
        input.cost8x16 = threshold == x264_rd::COST_MAX
            ? 2000 + i : threshold + ((i + 1) % 3) - 1;
        input.cost8x8 = threshold == x264_rd::COST_MAX
            ? 3000 + i : threshold + ((i + 2) % 3) - 1;
        input.supplied_rd16x8 = 5000 + i;
        input.supplied_rd8x16 = 6000 + i;
        input.supplied_rd8x8 = 7000 + i;
        check_gate_equal(fast_rd::p16_rd_gate(input), reference_gate(input), 100 + i);
    }

    check_selection(100, 100, x264_rd::COST_MAX, x264_rd::COST_MAX,
                    x264_rd::P_L0, x264_rd::D_16x16, 100, 200);
    check_selection(100, 99, x264_rd::COST_MAX, x264_rd::COST_MAX,
                    x264_rd::P_L0, x264_rd::D_16x8, 99, 201);
    check_selection(100, x264_rd::COST_MAX, 99, x264_rd::COST_MAX,
                    x264_rd::P_L0, x264_rd::D_8x16, 99, 202);
    check_selection(100, x264_rd::COST_MAX, x264_rd::COST_MAX, 99,
                    x264_rd::P_8x8, x264_rd::D_8x8, 99, 203);
    check_selection(100, 100, 100, 100,
                    x264_rd::P_L0, x264_rd::D_16x16, 100, 204);
}

fast_rd::P16RdInput make_rd_input(const fast_search::RefInput& input,
                                  const fast_search::RefResult& candidate,
                                  int reference_count,
                                  const SyntheticModel& model, bool use_cabac) {
    fast_rd::P16RdInput result;
    result.search_input = input;
    result.candidate = candidate;
    result.reference_count = reference_count;
    result.ssd = model.ssd(candidate.ref, candidate.mv);
    result.qp = 26;
    result.use_cabac = use_cabac;
    result.early_terminate = false;
    result.satd = 100000;
    return result;
}

void check_rd_against_reference(const fast_rd::P16RdInput& input,
                                const fast_rd::P16RdResult& actual, int id) {
    expect(actual.evaluated, "RD candidate was evaluated", id);
    if (!actual.evaluated)
        return;

    x264_rd::MbState reference_mb = reference_p16_state(
        input.search_input, input.candidate, input.reference_count, input.qp);
    const int lambda2 = x264_rd::lambda2_for_qp(input.qp);
    expect_eq(actual.lambda2, lambda2, "RD lambda2 connection", id);
    expect_eq(actual.mb.mb_type, x264_rd::P_L0, "RD P_L0 state", id);
    expect_eq(actual.mb.partition, x264_rd::D_16x16, "RD D_16x16 state", id);
    expect_eq(actual.mb.fref[0], input.reference_count, "RD reference count", id);
    expect_eq(actual.mb.qp, input.qp, "RD QP state", id);
    expect_eq(actual.mb.ref[0][x264_rd::cache_index(x264_rd::scan8(0))],
              input.candidate.ref, "RD reference cache", id);
    expect_eq(actual.mb.mvd[0][0][0],
              input.candidate.mv.x - input.search_input.mvp.x,
              "RD MVD x", id);
    expect_eq(actual.mb.mvd[0][0][1],
              input.candidate.mv.y - input.search_input.mvp.y,
              "RD MVD y", id);

    x264_rd::CabacState initial;
    if (input.use_cabac)
        initial.init_context(x264_rd::SLICE_TYPE_P, input.qp, 0, false);

    std::int64_t expected_bit_cost = 0;
    if (input.use_cabac) {
        const x264_rd::CabacState expected_cabac =
            x264_rd::macroblock_size_cabac(reference_mb, initial);
        const std::int64_t expected_f8 = expected_cabac.f8_bits_encoded;
        expected_bit_cost = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(expected_f8) *
             static_cast<std::uint64_t>(lambda2) + 32768) >> 16);
        expect_eq(actual.rd.f8_bits, expected_f8, "CABAC f8 bit connection", id);
        expect_eq(actual.rd.bits, 0, "CABAC CAVLC bits are zero", id);
    } else {
        const x264_rd::CavlcResult expected_cavlc =
            x264_rd::macroblock_size_cavlc(reference_mb, false);
        expected_bit_cost = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(expected_cavlc.bits) *
             static_cast<std::uint64_t>(lambda2) + 128) >> 8);
        expect_eq(actual.rd.bits, expected_cavlc.bits, "CAVLC bit connection", id);
        expect_eq(actual.rd.f8_bits, 0, "CAVLC CABAC bits are zero", id);
    }

    expect_eq(actual.rd.bit_cost, expected_bit_cost, "independent RD bit rounding", id);
    const std::int64_t expected_cost = std::min<std::int64_t>(
        input.ssd + expected_bit_cost, x264_rd::COST_MAX);
    expect_eq(actual.rd.cost, expected_cost, "explicit SSD plus bit cost", id);
    expect_eq(actual.gate.rd16x16, actual.rd.cost, "gate receives measured P16 RD", id);
}

void test_state_and_entropy() {
    SyntheticModel model;
    const fast_search::RefInput input = make_ref_input(0);
    fast_search::RefResult candidate;
    candidate.ref = input.ref;
    candidate.mv = {6, -2};
    candidate.costExclRef = 500;
    candidate.costInclRef = candidate.costExclRef + input.refCost;
    candidate.costMv = model.motionCost(input.ref, candidate.mv, input.mvp);

    const x264_rd::MbState state =
        fast_rd::make_p16_mb_state(input, candidate, 1, 26);
    expect_eq(state.slice_type, x264_rd::SLICE_TYPE_P, "state slice type", 300);
    expect_eq(state.mb_type, x264_rd::P_L0, "state macroblock type", 300);
    expect_eq(state.partition, x264_rd::D_16x16, "state partition", 300);
    expect_eq(state.mvd[0][0][0], 6, "state MVD x", 300);
    expect_eq(state.mvd[0][0][1], -2, "state MVD y", 300);
    expect_eq(state.ref[0][x264_rd::cache_index(x264_rd::scan8(0))], 0,
              "state reference cache", 300);

    fast_rd::P16RdInput cavlc_input =
        make_rd_input(input, candidate, 1, model, false);
    cavlc_input.ssd = 123456; // explicit, independent of search cost
    const fast_rd::P16RdResult cavlc = fast_rd::evaluate_p16_rd(cavlc_input);
    check_rd_against_reference(cavlc_input, cavlc, 301);

    fast_rd::P16RdInput cabac_input = cavlc_input;
    cabac_input.use_cabac = true;
    const fast_rd::P16RdResult cabac = fast_rd::evaluate_p16_rd(cabac_input);
    check_rd_against_reference(cabac_input, cabac, 302);

    fast_rd::P16RdInput larger_ssd = cavlc_input;
    larger_ssd.ssd += 777;
    const fast_rd::P16RdResult larger = fast_rd::evaluate_p16_rd(larger_ssd);
    expect(cavlc.evaluated && larger.evaluated, "SSD comparison evaluated", 303);
    if (cavlc.evaluated && larger.evaluated)
        expect_eq(static_cast<std::int64_t>(larger.rd.cost) - cavlc.rd.cost,
                  777, "explicit SSD changes RD by exact delta", 303);

    // A blocked gate must not construct state or initialise an entropy
    // context.  QP 99 would be invalid for CABAC initialization if evaluated.
    fast_rd::P16RdInput blocked = cavlc_input;
    blocked.early_terminate = true;
    blocked.satd = 10;
    blocked.candidate.costInclRef = 1000;
    blocked.qp = 99;
    const fast_rd::P16RdResult blocked_result = fast_rd::evaluate_p16_rd(blocked);
    expect(!blocked_result.evaluated, "blocked P16 gate skips RD", 304);
    expect_eq(blocked_result.gate.rd16x16, x264_rd::COST_MAX,
              "blocked P16 gate remains pending", 304);
}

void test_search_integration() {
    SyntheticModel model;
    for (int reference_count = 1; reference_count <= 3; ++reference_count) {
        std::vector<fast_search::RefInput> inputs;
        for (int ref = 0; ref < reference_count; ++ref)
            inputs.push_back(make_ref_input(ref));

        fast_search::SearchOptions options;
        options.meRange = 8;
        options.earlyTerminate = false;
        fast_search::Trace trace;
        const fast_search::MultiResult searched =
            fast_search::searchP16(inputs, model, options, &trace);
        const int id = 400 + reference_count;
        expect(searched.bestRef >= 0, "search returned a winner", id);
        expect(!trace.empty(), "search emitted candidate trace", id);
        if (searched.bestRef < 0)
            continue;

        bool saw_satd_reseed = false;
        bool saw_quarter_pel = false;
        for (const fast_search::Eval& eval : trace) {
            saw_satd_reseed = saw_satd_reseed ||
                eval.phase == fast_search::Phase::SatdReseed;
            saw_quarter_pel = saw_quarter_pel ||
                eval.phase == fast_search::Phase::QuarterPel;
        }
        expect(saw_satd_reseed && saw_quarter_pel,
               "subme=6 in-search refinement trace", id);

        for (std::size_t i = 0; i < searched.refs.size(); ++i) {
            const fast_search::RefResult& current = searched.refs[i];
            expect_eq(current.costInclRef,
                      current.costExclRef + inputs[i].refCost,
                      "search reference-cost total", id);
            if (!current.earlyExit) {
                const int expected = model.distortion(
                    current.ref, current.mv, fast_search::Metric::Satd) +
                    model.motionCost(current.ref, current.mv, inputs[i].mvp);
                expect_eq(current.costExclRef, expected,
                          "search final cost invariant", id);
            }
        }

        const fast_search::RefResult& winner = searched.refs[searched.bestRef];
        expect_mv(winner.mv, searched.bestMv, "winner MV connection", id);
        expect_eq(searched.bestCost, winner.costInclRef,
                  "winner cost connection", id);

        fast_rd::P16RdInput rd_input = make_rd_input(
            inputs[searched.bestRef], winner, reference_count, model,
            reference_count >= 2);
        const fast_rd::P16RdResult rd = fast_rd::evaluate_p16_rd(rd_input);
        check_rd_against_reference(rd_input, rd, id + 10);
    }
}

void test_refine_integration() {
    SyntheticModel model;
    const fast_search::RefInput input = make_ref_input(0);
    fast_search::MeState state;
    state.mv = {4, -4};
    state.costMv = model.motionCost(input.ref, state.mv, input.mvp);
    state.cost = model.distortion(input.ref, state.mv,
                                  fast_search::Metric::Satd) + state.costMv;

    fast_search::Trace trace;
    const fast_search::RefResult refined = fast_search::refineSubpelP16(
        input, state, model, nullptr, &trace);
    expect(!trace.empty(), "isolated refinement emitted trace", 500);
    expect_eq(refined.costInclRef, refined.costExclRef + input.refCost,
              "refined reference-cost total", 500);
    if (!refined.earlyExit) {
        const int expected = model.distortion(
            refined.ref, refined.mv, fast_search::Metric::Satd) +
            model.motionCost(refined.ref, refined.mv, input.mvp);
        expect_eq(refined.costExclRef, expected, "refined final cost invariant", 500);
        expect_eq(refined.costMv,
                  model.motionCost(refined.ref, refined.mv, input.mvp),
                  "refined motion-cost refresh", 500);
    }

    fast_rd::P16RdInput rd_input =
        make_rd_input(input, refined, 1, model, true);
    rd_input.ssd = 234567; // explicit SSD for the refined candidate
    const fast_rd::P16RdResult rd = fast_rd::evaluate_p16_rd(rd_input);
    check_rd_against_reference(rd_input, rd, 501);
}

} // namespace

int main() {
    try {
        test_gate_and_selection();
        test_state_and_entropy();
        test_search_integration();
        test_refine_integration();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "fast_rd_cpu fatal exception: %s\n", error.what());
        return 2;
    }

    if (g_failures) {
        std::printf("fast_rd_cpu: FAIL checks=%d failures=%d groups=4\n",
                    g_checks, g_failures);
        return 1;
    }
    std::printf("fast_rd_cpu: PASS checks=%d failures=0 groups=4\n", g_checks);
    return 0;
}
