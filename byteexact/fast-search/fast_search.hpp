// Standalone CPU reference for the x264 subme=6 P16 motion-search schedule.
//
// This unit deliberately models scheduling and cost arithmetic, not pixel MC.
// A CostModel supplies distortion and MV-cost values; all MVs passed to it are
// quarter-pel MVs.  See README.md for the boundary with the macroblock RD layer.

#ifndef BYTEEXACT_FAST_SEARCH_HPP
#define BYTEEXACT_FAST_SEARCH_HPP

#include <limits>
#include <vector>

namespace fast_search {

constexpr int kCostMax = 1 << 28;
constexpr int kSubme6 = 6;

// subpel_iterations[6] in encoder/me.c is {0, 0, 2, 2}.  The first
// pair is used by x264_me_refine_qpel; the second pair is used inside
// x264_me_search_ref.
constexpr int kFinalHpelIterations = 0;
constexpr int kFinalQpelIterations = 0;
constexpr int kInSearchHpelIterations = 2;
constexpr int kInSearchQpelIterations = 2;

struct MV {
    int x = 0;
    int y = 0;
};

inline bool operator==(MV a, MV b) { return a.x == b.x && a.y == b.y; }
inline bool operator!=(MV a, MV b) { return !(a == b); }
inline MV operator+(MV a, MV b) { return {a.x + b.x, a.y + b.y}; }
inline MV operator-(MV a, MV b) { return {a.x - b.x, a.y - b.y}; }
inline MV operator*(MV a, int scale) { return {a.x * scale, a.y * scale}; }

enum class Metric {
    Sad,
    Satd,
};

// Phases are recorded in Trace so tests can verify candidate order, not just
// the final MV.  direction is the candidate index within the current diamond;
// it is -1 for non-diamond evaluations.
enum class Phase {
    Predictor,
    RoundedPredictor,
    Zero,
    FullHex,
    SquareRefine,
    HalfPel,
    SatdReseed,
    QuarterPel,
    FinalRefine,
};

struct Eval {
    int ref = 0;
    MV mv;
    Metric metric = Metric::Sad;
    Phase phase = Phase::Predictor;
    int direction = -1;
};

using Trace = std::vector<Eval>;

// The cost model is the only pixel/MC boundary in this unit.
//   distortion(ref, mv, metric): luma P16 distortion at a quarter-pel MV.
//   motionCost(ref, mv, mvp):    lambda*MVD cost for mv relative to mvp.
// Full-pel HEX calls distortion with full_pel_mv * 4, just as the C code's
// p_fref_w addressing does.  No reference-cost term is included here.
class CostModel {
public:
    virtual ~CostModel() = default;
    virtual int distortion(int ref, MV mv, Metric metric) = 0;
    virtual int motionCost(int ref, MV mv, MV mvp) = 0;
};

struct RefInput {
    int ref = 0;
    MV mvp;                         // quarter-pel predictor
    std::vector<MV> predictors;     // extra quarter-pel predictors, excluding mvp
    int refCost = 0;
    // mbcmp_init selects SATD for subpel refinement when subme>1.  The
    // standalone fixture can also request SAD; keep that distinction explicit.
    bool useSatd = true;

    // x264's mv_limit_fpel and mv_min_spel/mv_max_spel limits are supplied
    // explicitly; this unit does not derive macroblock-border limits.
    MV minFull{-8, -8};
    MV maxFull{8, 8};
    MV minQpel{-32, -32};
    MV maxQpel{31, 31};
};

struct SearchOptions {
    int meRange = 16;               // HEX range; x264 fast default
    // Like a->b_early_terminate, this enables the shared threshold only when
    // more than one reference is being searched by searchP16.
    bool earlyTerminate = true;
};

// A per-reference result before the analyse.c winner loop.  costExclRef is
// m.cost immediately after x264_me_search_ref; costInclRef is the value after
// the caller adds m.i_ref_cost.  On an early threshold exit, costMv retains
// the input state's value, matching refine_subpel's early return (x264 does
// not need that field on this path).
struct RefResult {
    int ref = 0;
    MV mv;
    int costExclRef = kCostMax;
    int costInclRef = kCostMax;
    int costMv = 0;
    bool earlyExit = false;
};

// Multi-reference P16 result.  bestRef is the zero-based position in inputs
// (normally the reference index), and bestCost includes the winning reference
// cost, so it is the value compared by analyse.c's strict '<' winner loop.
struct MultiResult {
    std::vector<RefResult> refs;
    int bestRef = -1;
    MV bestMv;
    int bestCost = std::numeric_limits<int>::max();
    int bestCostMv = 0;
    int threshold = std::numeric_limits<int>::max();
};

// State passed to the standalone final-refine helper.  For a winner from
// searchP16, cost is bestCost (including refCost), as in analyse.c.
struct MeState {
    MV mv;
    int cost = kCostMax;
    int costMv = 0;
};

// Run one complete subme=6 P16 HEX search for one reference.  halfpelThreshold
// is the ref-cost-adjusted shared threshold, or nullptr for a single-ref /
// disabled early-termination path.  The returned cost excludes refCost.
RefResult searchRefP16(const RefInput& input, CostModel& model,
                       int* halfpelThreshold, Trace* trace = nullptr,
                       int meRange = 16);

// Run the ordered one- to three-reference P16 loop from
// mb_analyse_inter_p16x16, including ref-cost threshold adjustment and the
// strict-< cross-reference winner selection.  No macroblock RD is performed.
MultiResult searchP16(const std::vector<RefInput>& inputs, CostModel& model,
                      const SearchOptions& options = {}, Trace* trace = nullptr);

// Isolated in-search refinement entry point, useful for integrators and tests.
// It applies the subme=6 {2,2} in-search row to the supplied state.  state.cost
// excludes refCost; threshold, when non-null, must already have refCost
// subtracted by the caller.
RefResult refineSubpelP16(const RefInput& input, MeState state, CostModel& model,
                          int* halfpelThreshold, Trace* trace = nullptr);

// Standalone equivalent of x264_me_refine_qpel for P16 at subme=6.
// The input state.cost includes refCost.  PIXEL_16x16=0 <= PIXEL_8x8=3, so
// refCost is subtracted before the {0,0} refine epilogue.  There are no
// distortion evaluations and MV is unchanged; the resulting cost excludes
// refCost, and costMv is refreshed by refine_subpel's normal epilogue.  This
// helper is not the mandatory macroblock RD layer used by x264 fast P slices.
MeState finalRefineQpelP16(const RefInput& input, MeState state, CostModel& model,
                           Trace* trace = nullptr);

} // namespace fast_search

#endif // BYTEEXACT_FAST_SEARCH_HPP
