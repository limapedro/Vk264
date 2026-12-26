#ifndef BYTEEXACT_FAST_RD_PIXELS_HPP
#define BYTEEXACT_FAST_RD_PIXELS_HPP

// CPU-only real-pixel connection between the committed subme=6 P16 search,
// the real-pixel P16 producer, and the existing entropy/RD adapters.
//
// This is a constrained integration oracle, not a complete x264 fast preset
// encoder.  See README.md for the profile and the remaining boundaries.

#include <cstdint>
#include <vector>

#include "fast_search.hpp"
#include "fast_rd.hpp"
#include "rd_cost.hpp"
#include "rd_pixels.hpp"

namespace fast_rd_pixels {

// The committed producer currently has DCT decimation enabled and exposes no
// disable switch.  This constant makes that choice visible to integrators.
inline constexpr bool kDctDecimationEnabled = true;

// Real luma P16 metrics on two unpadded-or-padded 16x16 visible planes.  SAD
// is the scalar x264 pixel_sad_16x16 operation.  SATD is the scalar 8-bit
// x264_pixel_satd_16x16 composition of x264_pixel_satd_8x4 operations.
int sad_p16(const rd_pixels::Plane& source, const rd_pixels::Plane& prediction);
int satd_p16(const rd_pixels::Plane& source, const rd_pixels::Plane& prediction);

// x264 analyse.c init_costs uses x264_lambda_tab (not lambda2_for_qp).
// mv_range is analyse.i_mv_range for progressive video.  A component table
// entry exists for -8*mv_range .. +8*mv_range quarter-pel MVD units.  The
// harness deliberately requires the caller to supply the actual range instead
// of guessing a level-derived default.
int x264_lambda_for_qp(int qp);
int x264_mvd_component_cost(int qp, int mvd, int mv_range);
int x264_motion_cost(int qp, fast_search::MV mv, fast_search::MV mvp,
                     int mv_range);

rd_pixels::MV to_rd_mv(fast_search::MV mv);
fast_search::MV to_search_mv(rd_pixels::MV mv);

// Copy a base input and select one reference/MV/MVP for a producer or MC call.
// The base input is not modified.
rd_pixels::P16Input make_pixel_candidate(const rd_pixels::P16Input& base,
                                         int reference, fast_search::MV mv,
                                         fast_search::MV mvp);

// Adapter for fast_search::CostModel.  distortion performs real quarter-pel
// MC through rd_pixels::motion_compensate_p16 and then measures luma SAD or
// SATD.  motionCost is exactly the sum of the two x264 cost_mv table entries
// for (mv-mvp), with no reference-cost term.
class PixelCostModel final : public fast_search::CostModel {
public:
    PixelCostModel(const rd_pixels::P16Input& input, int mv_range);

    int distortion(int ref, fast_search::MV mv,
                   fast_search::Metric metric) override;
    int motionCost(int ref, fast_search::MV mv,
                   fast_search::MV mvp) override;

    int mv_range() const { return mv_range_; }
    const rd_pixels::P16Input& input() const { return input_; }

private:
    rd_pixels::P16Input input_;
    int mv_range_;
};

// All candidate fields must agree before evaluation:
//   pixels.reference == candidate.ref == search_input.ref
//   pixels.mv       == candidate.mv
//   pixels.mvp      == search_input.mvp
// pixels.references and reference_count describe the same one-to-three ordered L0
// reference set.  QP and pixel storage are validated by the producer only
// after the RD gate permits evaluation; this preserves the existing gate's
// early-return behavior.
struct PixelRdInput {
    rd_pixels::P16Input pixels;
    fast_search::RefInput search_input;
    fast_search::RefResult candidate;
    int reference_count = 1;
    rd_pixels::EntropyMode mode = rd_pixels::EntropyMode::Cavlc;

    // These are the existing fast_rd gate inputs.  satd is supplied by the
    // caller; the high-level search helper uses real inter P16 SATD because
    // this unit has no intra SATD analysis.
    bool early_terminate = true;
    int satd = 0;
    int existing_rd16x16 = x264_rd::COST_MAX;
};

struct PixelRdResult {
    // True only when the gate allowed the real producer and final RD calls.
    bool evaluated = false;

    // Gate view with the final real producer RD in rd16x16.  On a blocked
    // path this is the unchanged fast_rd gate result.
    fast_rd::P16GateResult gate;

    // Unmodified result of fast_rd::evaluate_p16_rd.  Its MbState is the
    // legacy zero-CBP/zero-residual state and its RD is compatibility-only;
    // it is never substituted for the producer-state result below.
    fast_rd::P16RdResult compatibility;

    // Real producer output, including reconstructed planes, canonical MbState,
    // measured SSD, both entropy observations, and enabled-decimation flags.
    rd_pixels::P16RdResult producer;

    // Canonical producer MbState before either entropy writer mutates a copy.
    x264_rd::MbState mb;
    std::int64_t ssd = 0;

    // Final selected-entropy RD, computed from a fresh copy of producer.mb
    // and producer.ssd through x264_rd::rd_cost_mb_from_ssd.
    x264_rd::RdCostResult rd;
};

PixelRdResult evaluate_p16_rd_pixels(const PixelRdInput& input);

// Convenience end-to-end CPU path.  refs must describe the same one-to-three
// references as pixels.references.  The search options control the existing
// subme=6 search; rd_early_terminate independently controls the RD gate so
// tests can exercise both switches explicitly.  The gate SATD is the real
// inter SATD at the winning MV, not a min with an unimplemented intra SATD.
struct PixelSearchInput {
    rd_pixels::P16Input pixels;
    std::vector<fast_search::RefInput> refs;
    fast_search::SearchOptions options;

    // Required explicitly: no level-derived i_mv_range is assumed.
    int mv_range = 0;

    rd_pixels::EntropyMode mode = rd_pixels::EntropyMode::Cavlc;
    bool rd_early_terminate = true;
    int existing_rd16x16 = x264_rd::COST_MAX;
};

struct PixelSearchResult {
    fast_search::MultiResult search;
    PixelRdResult rd;
    bool has_winner = false;
};

PixelSearchResult search_and_evaluate_p16(const PixelSearchInput& input,
                                          fast_search::Trace* trace = nullptr);

} // namespace fast_rd_pixels

#endif // BYTEEXACT_FAST_RD_PIXELS_HPP
