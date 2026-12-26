#include "fast_rd.hpp"

#include <stdexcept>

namespace fast_rd {

P16GateResult p16_rd_gate(const P16GateInput& input) {
    P16GateResult result;

    // analyse.c:2549.  The multiplication is kept in the same integer
    // expression as the C reference for the reachable x264 cost domain.
    result.threshold = input.early_terminate
        ? input.satd * 5 / 4 + 1
        : x264_rd::COST_MAX;

    // analyse.c:2552-2558.  An existing RD result suppresses reevaluation;
    // otherwise early termination uses the <= 3/2 SATD gate.
    result.rd16x16 = input.existing_rd16x16;
    result.evaluate_rd16x16 =
        input.existing_rd16x16 == x264_rd::COST_MAX &&
        (!input.early_terminate ||
         input.me16_cost <= input.satd * 3 / 2);

    // The remaining gates are arithmetic only here.  Their RD values are
    // explicit inputs, and a cost equal to the threshold is gated off.
    result.rd16x8 = input.cost16x8 < result.threshold
        ? input.supplied_rd16x8
        : x264_rd::COST_MAX;
    result.rd8x16 = input.cost8x16 < result.threshold
        ? input.supplied_rd8x16
        : x264_rd::COST_MAX;
    result.rd8x8 = input.cost8x8 < result.threshold
        ? input.supplied_rd8x8
        : x264_rd::COST_MAX;
    return result;
}

P16InterSelection select_p16_inter_rd(int rd16x16, int rd16x8,
                                      int rd8x16, int rd8x8) {
    P16InterSelection result;
    result.cost = rd16x16;

    // This is the inter-only selection sequence at analyse.c:3210-3215.
    // Strict < is intentional: exact ties keep the earlier partition.
    if (rd16x8 < result.cost) {
        result.cost = rd16x8;
        result.partition = x264_rd::D_16x8;
    }
    if (rd8x16 < result.cost) {
        result.cost = rd8x16;
        result.partition = x264_rd::D_8x16;
    }
    if (rd8x8 < result.cost) {
        result.cost = rd8x8;
        result.mb_type = x264_rd::P_8x8;
        result.partition = x264_rd::D_8x8;
    }
    return result;
}

x264_rd::MbState make_p16_mb_state(const fast_search::RefInput& input,
                                   const fast_search::RefResult& candidate,
                                   int reference_count, int qp) {
    if (reference_count < 1 || reference_count > 3)
        throw std::invalid_argument("P16 reference_count must be one to three");
    if (candidate.ref != input.ref)
        throw std::invalid_argument("P16 candidate reference does not match input");
    if (candidate.ref < 0 || candidate.ref >= reference_count)
        throw std::invalid_argument("P16 candidate reference is out of range");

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

    // P16 has one reference for the whole macroblock.  Populate the current
    // 4x4 reference rectangle; neighbour entries remain the deterministic
    // zero defaults supplied by MbState.
    for (int block = 0; block < 16; ++block)
        mb.ref[0][x264_rd::cache_index(x264_rd::scan8(block))] = candidate.ref;

    // The entropy writers consume the whole-P16 MVD at block zero.  MVD is
    // MV minus the supplied quarter-pel predictor, not the MV itself.
    mb.mvd[0][0][0] = candidate.mv.x - input.mvp.x;
    mb.mvd[0][0][1] = candidate.mv.y - input.mvp.y;
    return mb;
}

P16RdResult evaluate_p16_rd(const P16RdInput& input) {
    if (input.ssd < 0)
        throw std::invalid_argument("P16 SSD must be nonnegative");

    P16RdResult result;
    P16GateInput gate_input;
    gate_input.me16_cost = input.candidate.costInclRef;
    gate_input.satd = input.satd;
    gate_input.early_terminate = input.early_terminate;
    gate_input.existing_rd16x16 = input.existing_rd16x16;
    result.gate = p16_rd_gate(gate_input);

    // Do not construct a MbState or initialise an entropy context on a gated
    // path.  This also keeps the gate useful with externally supplied costs.
    if (!result.gate.evaluate_rd16x16)
        return result;

    result.mb = make_p16_mb_state(input.search_input, input.candidate,
                                  input.reference_count, input.qp);
    result.lambda2 = x264_rd::lambda2_for_qp(input.qp);

    x264_rd::CabacState cabac;
    if (input.use_cabac)
        cabac.init_context(x264_rd::SLICE_TYPE_P, input.qp, 0, false);

    result.rd = x264_rd::rd_cost_mb_from_ssd(
        result.mb, cabac, result.lambda2, input.ssd, input.use_cabac);
    result.evaluated = true;
    result.gate.rd16x16 = result.rd.cost;
    return result;
}

} // namespace fast_rd
