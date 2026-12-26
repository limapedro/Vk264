#include "fast_rd_pixels.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace fast_rd_pixels {
namespace {

void require(bool condition, const char* message) {
    if (!condition)
        throw std::invalid_argument(message);
}

void require_p16_planes(const rd_pixels::Plane& source,
                        const rd_pixels::Plane& prediction) {
    require(source.width == 16 && source.height == 16 &&
            prediction.width == 16 && prediction.height == 16,
            "P16 metrics require 16x16 visible planes");
}

std::uint32_t plane_difference(const rd_pixels::Plane& source,
                               const rd_pixels::Plane& prediction,
                               int x, int y) {
    const int difference = static_cast<int>(source.at(x, y)) -
                           static_cast<int>(prediction.at(x, y));
    // The vendored kernel casts the signed pixel difference to sum2_t before
    // shifting the second packed lane.  Unsigned arithmetic is intentional.
    return static_cast<std::uint32_t>(difference);
}

void hadamard4(std::uint32_t& d0, std::uint32_t& d1,
               std::uint32_t& d2, std::uint32_t& d3,
               std::uint32_t s0, std::uint32_t s1,
               std::uint32_t s2, std::uint32_t s3) {
    const std::uint32_t t0 = s0 + s1;
    const std::uint32_t t1 = s0 - s1;
    const std::uint32_t t2 = s2 + s3;
    const std::uint32_t t3 = s2 - s3;
    d0 = t0 + t2;
    d2 = t0 - t2;
    d1 = t1 + t3;
    d3 = t1 - t3;
}

std::uint32_t abs2(std::uint32_t a) {
    // BITS_PER_SUM is 16 for the pinned 8-bit build (sum_t=uint16_t).
    const std::uint32_t s = ((a >> 15) & 0x10001u) * 0xffffu;
    return (a + s) ^ s;
}

int satd_8x4(const rd_pixels::Plane& source,
             const rd_pixels::Plane& prediction, int x, int y) {
    std::uint32_t tmp[4][4] = {};
    std::uint32_t sum = 0;
    for (int row = 0; row < 4; ++row) {
        const std::uint32_t a0 =
            plane_difference(source, prediction, x, y + row) +
            (plane_difference(source, prediction, x + 4, y + row) << 16);
        const std::uint32_t a1 =
            plane_difference(source, prediction, x + 1, y + row) +
            (plane_difference(source, prediction, x + 5, y + row) << 16);
        const std::uint32_t a2 =
            plane_difference(source, prediction, x + 2, y + row) +
            (plane_difference(source, prediction, x + 6, y + row) << 16);
        const std::uint32_t a3 =
            plane_difference(source, prediction, x + 3, y + row) +
            (plane_difference(source, prediction, x + 7, y + row) << 16);
        hadamard4(tmp[row][0], tmp[row][1], tmp[row][2], tmp[row][3],
                  a0, a1, a2, a3);
    }
    for (int column = 0; column < 4; ++column) {
        std::uint32_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
        hadamard4(a0, a1, a2, a3,
                  tmp[0][column], tmp[1][column],
                  tmp[2][column], tmp[3][column]);
        sum += abs2(a0) + abs2(a1) + abs2(a2) + abs2(a3);
    }
    // This is the C expression (((sum_t)sum) + (sum>>16)) >> 1.
    const std::uint32_t low = static_cast<std::uint16_t>(sum);
    return static_cast<int>((low + (sum >> 16)) >> 1);
}

// x264_lambda_tab[0..51] from common/tables.c.  This is deliberately not the
// lambda2 table used by rd_cost_mb_from_ssd.
constexpr int kLambdaTab[52] = {
     1,  1,  1,  1,  1,  1,  1,  1,
     1,  1,  1,  1,  1,  1,  1,  1,
     2,  2,  2,  2,  3,  3,  3,  4,
     4,  4,  5,  6,  6,  7,  8,  9,
    10, 11, 13, 14, 16, 18, 20, 23,
    25, 29, 32, 36, 40, 45, 51, 57,
    64, 72, 81, 91
};

int checked_mvd_component(std::int64_t mvd, int qp, int mv_range) {
    require(qp >= 0 && qp <= 51, "x264 MVD QP must be in 0..51");
    require(mv_range > 0 &&
            mv_range <= std::numeric_limits<int>::max() / 8,
            "x264 mv_range is outside the standalone table domain");
    const std::int64_t limit = 8LL * static_cast<std::int64_t>(mv_range);
    require(mvd >= -limit && mvd <= limit,
            "MVD component is outside the x264 cost_mv table");

    const std::uint32_t magnitude = static_cast<std::uint32_t>(
        mvd < 0 ? -mvd : mvd);
    // analyse.c init_costs: logs[0]=0.718f and
    // logs[i]=log2f(i+1)*2.0f+1.718f.  Keep float operations and the final
    // truncation/rounding in the same order as the C expression.
    const float log_value = magnitude == 0
        ? 0.718f
        : std::log2(static_cast<float>(magnitude + 1)) * 2.0f + 1.718f;
    const int lambda = kLambdaTab[qp];
    const int cost = static_cast<int>(
        static_cast<float>(lambda) * log_value + 0.5f);
    return std::min(cost, 65535);
}

fast_rd::P16RdInput make_legacy_input(const PixelRdInput& input,
                                      std::int64_t ssd) {
    fast_rd::P16RdInput result;
    result.search_input = input.search_input;
    result.candidate = input.candidate;
    result.reference_count = input.reference_count;
    result.ssd = ssd;
    result.qp = input.pixels.qp;
    result.use_cabac = input.mode == rd_pixels::EntropyMode::Cabac;
    result.early_terminate = input.early_terminate;
    result.satd = input.satd;
    result.existing_rd16x16 = input.existing_rd16x16;
    return result;
}

void validate_pixel_rd_input(const PixelRdInput& input) {
    require(input.reference_count >= 1 && input.reference_count <= 3,
            "P16 reference_count must be one to three");
    require(input.pixels.references.size() ==
            static_cast<std::size_t>(input.reference_count),
            "pixel references and reference_count must agree");
    require(input.candidate.ref == input.search_input.ref,
            "candidate and search reference must agree");
    require(input.candidate.ref == input.pixels.reference,
            "candidate and pixel reference must agree");
    require(input.candidate.ref >= 0 &&
            input.candidate.ref < input.reference_count,
            "candidate reference is out of range");
    require(input.candidate.mv == to_search_mv(input.pixels.mv),
            "candidate and pixel MV must agree");
    require(input.search_input.mvp == to_search_mv(input.pixels.mvp),
            "search and pixel MVP must agree");
}

} // namespace

int sad_p16(const rd_pixels::Plane& source,
            const rd_pixels::Plane& prediction) {
    require_p16_planes(source, prediction);
    int sum = 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const int difference = static_cast<int>(source.at(x, y)) -
                                   static_cast<int>(prediction.at(x, y));
            sum += difference < 0 ? -difference : difference;
        }
    }
    return sum;
}

int satd_p16(const rd_pixels::Plane& source,
             const rd_pixels::Plane& prediction) {
    require_p16_planes(source, prediction);
    // PIXEL_SATD_C(16,16,x264_pixel_satd_8x4), including its exact block
    // composition order.  Each call is the packed 8-bit scalar C kernel.
    int sum = satd_8x4(source, prediction, 0, 0);
    sum += satd_8x4(source, prediction, 0, 4);
    sum += satd_8x4(source, prediction, 8, 0);
    sum += satd_8x4(source, prediction, 8, 4);
    sum += satd_8x4(source, prediction, 0, 8);
    sum += satd_8x4(source, prediction, 0, 12);
    sum += satd_8x4(source, prediction, 8, 8);
    sum += satd_8x4(source, prediction, 8, 12);
    return sum;
}

int x264_lambda_for_qp(int qp) {
    require(qp >= 0 && qp <= 51, "x264 lambda QP must be in 0..51");
    return kLambdaTab[qp];
}

int x264_mvd_component_cost(int qp, int mvd, int mv_range) {
    return checked_mvd_component(mvd, qp, mv_range);
}

int x264_motion_cost(int qp, fast_search::MV mv, fast_search::MV mvp,
                     int mv_range) {
    const std::int64_t dx = static_cast<std::int64_t>(mv.x) - mvp.x;
    const std::int64_t dy = static_cast<std::int64_t>(mv.y) - mvp.y;
    return checked_mvd_component(dx, qp, mv_range) +
           checked_mvd_component(dy, qp, mv_range);
}

rd_pixels::MV to_rd_mv(fast_search::MV mv) {
    return {mv.x, mv.y};
}

fast_search::MV to_search_mv(rd_pixels::MV mv) {
    return {mv.x, mv.y};
}

rd_pixels::P16Input make_pixel_candidate(const rd_pixels::P16Input& base,
                                         int reference, fast_search::MV mv,
                                         fast_search::MV mvp) {
    require(reference >= 0 &&
            reference < static_cast<int>(base.references.size()),
            "pixel candidate reference is out of range");
    rd_pixels::P16Input result = base;
    result.reference = reference;
    result.mv = to_rd_mv(mv);
    result.mvp = to_rd_mv(mvp);
    return result;
}

PixelCostModel::PixelCostModel(const rd_pixels::P16Input& input, int mv_range)
    : input_(input), mv_range_(mv_range) {
    require(!input_.references.empty() && input_.references.size() <= 3,
            "PixelCostModel supports one to three references");
    require(mv_range_ > 0 &&
            mv_range_ <= std::numeric_limits<int>::max() / 8,
            "PixelCostModel mv_range is outside the table domain");
}

int PixelCostModel::distortion(int ref, fast_search::MV mv,
                               fast_search::Metric metric) {
    require(ref >= 0 && ref < static_cast<int>(input_.references.size()),
            "PixelCostModel reference is out of range");
    const rd_pixels::P16Input candidate = make_pixel_candidate(
        input_, ref, mv, to_search_mv(input_.mvp));
    const rd_pixels::P16Prediction prediction =
        rd_pixels::motion_compensate_p16(candidate);
    if (metric == fast_search::Metric::Sad)
        return sad_p16(input_.source_y, prediction.y);
    if (metric == fast_search::Metric::Satd)
        return satd_p16(input_.source_y, prediction.y);
    throw std::invalid_argument("unknown P16 distortion metric");
}

int PixelCostModel::motionCost(int ref, fast_search::MV mv,
                               fast_search::MV mvp) {
    require(ref >= 0 && ref < static_cast<int>(input_.references.size()),
            "PixelCostModel reference is out of range");
    return x264_motion_cost(input_.qp, mv, mvp, mv_range_);
}

PixelRdResult evaluate_p16_rd_pixels(const PixelRdInput& input) {
    validate_pixel_rd_input(input);
    PixelRdResult result;

    fast_rd::P16GateInput gate_input;
    gate_input.me16_cost = input.candidate.costInclRef;
    gate_input.satd = input.satd;
    gate_input.early_terminate = input.early_terminate;
    gate_input.existing_rd16x16 = input.existing_rd16x16;
    const fast_rd::P16GateResult gate_decision =
        fast_rd::p16_rd_gate(gate_input);

    fast_rd::P16RdInput legacy = make_legacy_input(input, 0);
    if (!gate_decision.evaluate_rd16x16) {
        // Preserve the existing evaluate_p16_rd early-return observation,
        // but do not call the pixel producer on this path.
        result.compatibility = fast_rd::evaluate_p16_rd(legacy);
        result.gate = result.compatibility.gate;
        return result;
    }

    rd_pixels::P16RdResult produced =
        rd_pixels::produce_p16_rd(input.pixels, input.mode);
    legacy.ssd = produced.ssd;
    result.compatibility = fast_rd::evaluate_p16_rd(legacy);
    require(result.compatibility.evaluated,
            "allowed P16 gate unexpectedly suppressed legacy evaluation");
    result.gate = result.compatibility.gate;

    result.mb = produced.mb;
    result.ssd = produced.ssd;

    // Use a fresh canonical-state copy: CAVLC updates NNZ and CABAC consumes
    // temporary state.  The producer's own selected rd is an independent
    // observation and is checked by the tests against this explicit call.
    x264_rd::MbState final_mb = produced.mb;
    x264_rd::CabacState cabac;
    if (input.mode == rd_pixels::EntropyMode::Cabac)
        cabac.init_context(x264_rd::SLICE_TYPE_P, input.pixels.qp, 0, false);
    result.rd = x264_rd::rd_cost_mb_from_ssd(
        final_mb, cabac, produced.lambda2, produced.ssd,
        input.mode == rd_pixels::EntropyMode::Cabac);

    // The compatibility result retains its zero-residual gate value; the
    // public gate view instead reports the final real producer RD.
    result.gate.rd16x16 = result.rd.cost;
    result.producer = std::move(produced);
    result.evaluated = true;
    return result;
}

PixelSearchResult search_and_evaluate_p16(const PixelSearchInput& input,
                                          fast_search::Trace* trace) {
    require(!input.refs.empty() && input.refs.size() <= 3,
            "search_and_evaluate_p16 supports one to three references");
    require(input.pixels.references.size() == input.refs.size(),
            "search references and pixel references must agree");
    require(input.mv_range > 0 &&
            input.mv_range <= std::numeric_limits<int>::max() / 8,
            "search mv_range must be supplied explicitly");

    std::vector<bool> seen(input.refs.size(), false);
    for (std::size_t i = 0; i < input.refs.size(); ++i) {
        const int ref = input.refs[i].ref;
        require(ref >= 0 && ref < static_cast<int>(input.refs.size()),
                "search reference index is out of range");
        require(!seen[static_cast<std::size_t>(ref)],
                "search reference indices must be unique");
        seen[static_cast<std::size_t>(ref)] = true;
    }

    PixelSearchResult result;
    PixelCostModel model(input.pixels, input.mv_range);
    result.search = fast_search::searchP16(input.refs, model,
                                           input.options, trace);
    if (result.search.bestRef < 0 ||
        result.search.bestRef >= static_cast<int>(result.search.refs.size()))
        return result;

    const std::size_t best = static_cast<std::size_t>(result.search.bestRef);
    const fast_search::RefInput& search_input = input.refs[best];
    const fast_search::RefResult& candidate = result.search.refs[best];
    require(candidate.ref == search_input.ref,
            "search winner reference does not match its input");
    result.has_winner = true;

    PixelRdInput rd_input;
    rd_input.pixels = make_pixel_candidate(
        input.pixels, candidate.ref, candidate.mv, search_input.mvp);
    rd_input.search_input = search_input;
    rd_input.candidate = candidate;
    rd_input.reference_count = static_cast<int>(input.refs.size());
    rd_input.mode = input.mode;
    rd_input.early_terminate = input.rd_early_terminate;
    rd_input.satd = model.distortion(candidate.ref, candidate.mv,
                                     fast_search::Metric::Satd);
    rd_input.existing_rd16x16 = input.existing_rd16x16;
    result.rd = evaluate_p16_rd_pixels(rd_input);
    return result;
}

} // namespace fast_rd_pixels
