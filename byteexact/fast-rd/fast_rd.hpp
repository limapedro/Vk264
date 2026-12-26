#ifndef BYTEEXACT_FAST_RD_HPP
#define BYTEEXACT_FAST_RD_HPP

// CPU integration boundary between the committed subme=6 P16 search and the
// committed entropy/RD adapter.  This unit does not perform pixel MC, SSD
// measurement, residual encoding, or Vulkan work.

#include <cstdint>

#include "fast_search.hpp"
#include "rd_cost.hpp"

namespace fast_rd {

// Arithmetic inputs for the P16 branch of mb_analyse_p_rd and, optionally,
// the other inter-partition gates.  Costs use x264's integer cost domain.
// The partition costs are supplied by the caller; this unit does not search
// or encode those partitions.
struct P16GateInput {
    int me16_cost = x264_rd::COST_MAX; // includes the winning reference cost
    int satd = 0;                      // min(inter SATD, intra SATD)
    bool early_terminate = true;
    int existing_rd16x16 = x264_rd::COST_MAX;

    int cost16x8 = x264_rd::COST_MAX;
    int cost8x16 = x264_rd::COST_MAX;
    int cost8x8 = x264_rd::COST_MAX;

    // Already computed RD results for the optional partition gates.  Keeping
    // these as inputs makes the gating arithmetic testable without pixels.
    int supplied_rd16x8 = x264_rd::COST_MAX;
    int supplied_rd8x16 = x264_rd::COST_MAX;
    int supplied_rd8x8 = x264_rd::COST_MAX;
};

struct P16GateResult {
    int threshold = x264_rd::COST_MAX;
    bool evaluate_rd16x16 = false;

    // For P16, COST_MAX means pending when evaluate_rd16x16 is true;
    // evaluate_p16_rd replaces it with the measured RD result.  A non-COST_MAX
    // existing value is preserved when no new evaluation is requested.
    int rd16x16 = x264_rd::COST_MAX;
    int rd16x8 = x264_rd::COST_MAX;
    int rd8x16 = x264_rd::COST_MAX;
    int rd8x8 = x264_rd::COST_MAX;
};

// Pure arithmetic subset of analyse.c:2547-2619.  In particular, the P16
// evaluation comparison is <=, while the other partition gates use strict <.
P16GateResult p16_rd_gate(const P16GateInput& input);

struct P16InterSelection {
    int mb_type = x264_rd::P_L0;
    int partition = x264_rd::D_16x16;
    int cost = x264_rd::COST_MAX;
};

// The inter-only COPY2_IF_LT/COPY3_IF_LT sequence following mb_analyse_p_rd.
// All four arguments must be final RD costs (or COST_MAX for unavailable
// candidates).  Ties retain the earlier candidate.  Intra, skip, transform-RD,
// and final mode selection are intentionally outside this helper.
P16InterSelection select_p16_inter_rd(int rd16x16, int rd16x8,
                                      int rd8x16, int rd8x8);

// Build the whole-P16 syntax state needed by the entropy writers.  The
// candidate must be a result from searchP16 or refineSubpelP16 for input.
// reference_count is the number of L0 references (one to three in this unit).
// The adapter supplies ref cache, QP, CBP=0, and MVD=mv-mvp.  Neighbour
// contexts are deterministic zero/-1 defaults; no sub-block predictors are
// inferred.
x264_rd::MbState make_p16_mb_state(const fast_search::RefInput& input,
                                   const fast_search::RefResult& candidate,
                                   int reference_count, int qp);

struct P16RdInput {
    fast_search::RefInput search_input;
    fast_search::RefResult candidate;
    int reference_count = 1;

    // Explicit SSD input.  It is deliberately not derived from the search
    // SAD/SATD or MV cost by this adapter.
    std::int64_t ssd = 0;
    int qp = 26;
    bool use_cabac = false;

    bool early_terminate = true;
    int satd = 0;
    int existing_rd16x16 = x264_rd::COST_MAX;
};

struct P16RdResult {
    P16GateResult gate;
    bool evaluated = false;
    int lambda2 = 0;
    x264_rd::MbState mb;
    x264_rd::RdCostResult rd;
};

// Apply the P16 gate, then (only when allowed) connect the candidate to
// rd_cost_mb_from_ssd.  The candidate cost used by the gate is
// candidate.costInclRef, matching analyse.c's me16x16.cost after ref cost.
P16RdResult evaluate_p16_rd(const P16RdInput& input);

} // namespace fast_rd

#endif // BYTEEXACT_FAST_RD_HPP
