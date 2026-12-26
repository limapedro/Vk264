#ifndef BYTEEXACT_RD_PIXELS_HPP
#define BYTEEXACT_RD_PIXELS_HPP

// CPU-only real-pixel P16 RD producer for the pinned x264-vulkan profile.
// This is a constrained oracle, not a complete x264 fast-preset encoder.

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "rd_cost.hpp"

namespace rd_pixels {

struct MV {
    int x = 0; // quarter-pel luma units
    int y = 0; // quarter-pel luma units
};

inline bool operator==(MV a, MV b) { return a.x == b.x && a.y == b.y; }

// A visible image with an explicitly allocated border.  at(x,y) uses visible
// coordinates: (0,0) is the top-left visible sample and negative coordinates
// address the border.  padding is the border width on every side.  The border
// is caller-owned data; this class never invents edge pixels.
class Plane {
public:
    int width = 0;
    int height = 0;
    int stride = 0;
    int padding = 0;
    std::vector<std::uint8_t> pixels;

    Plane() = default;
    Plane(int visible_width, int visible_height, int border = 0,
          std::uint8_t fill = 0);

    int allocated_width() const { return width + 2 * padding; }
    int allocated_height() const { return height + 2 * padding; }
    std::uint8_t at(int x, int y) const;
    std::uint8_t& at(int x, int y);
};

Plane make_plane(int width, int height, int padding = 0,
                 std::uint8_t fill = 0);

// Convenience constructor for a reference with replicated visible edges.
// The replication is explicit caller input, not an implicit x264 frame-padding
// claim.  The source must have padding == 0.
Plane make_edge_replicated(const Plane& visible, int padding);

struct Reference {
    Plane y;
    Plane u;
    Plane v;
};

struct P16Input {
    Plane source_y;                 // 16x16, padding must be zero
    Plane source_u;                 // 8x8, padding must be zero
    Plane source_v;                 // 8x8, padding must be zero
    std::vector<Reference> references; // one to three ordered L0 references
    int reference = 0;              // zero-based index into references
    MV mv;                          // quarter-pel luma MV
    MV mvp;                         // quarter-pel predicted MV, for MVD syntax
    int qp = 26;                    // fixed luma QP, 0..51

    // Optional initial non_zero_count cache, indexed by cache_index(scan8).
    // The default all-zero state preserves the standalone synthetic oracle.
    // Supply x264's 0x80 unavailable-neighbour markers (and any preceding-MB
    // history) when reproducing entropy contexts from a real frame.
    std::array<int, x264_rd::CACHE_SIZE> initial_nnz{};

    // Optional surrounding macroblock history for a non-first MB.  When
    // present, its neighbour NNZ/ref/MVD caches and QP/CBP history are copied
    // before the current P16 candidate fields are overwritten.  The scalar
    // inputs above still select the current source, reference, MV and QP.
    // If absent, the original initial_nnz/first-MB defaults are used.
    std::optional<x264_rd::MbState> initial_mb;

    // Optional CABAC context captured before this MB's RD size calculation.
    // A fresh P-slice context is used when this is absent.
    std::optional<x264_rd::CabacState> initial_cabac;
};

struct P16Prediction {
    Plane y;                        // 16x16 motion-compensated prediction
    Plane u;                        // 8x8 motion-compensated prediction
    Plane v;                        // 8x8 motion-compensated prediction
};

// Result of x264_macroblock_probe_skip for one whole P16 candidate.  The
// diagnostics are intentionally retained even on an early rejection so the
// luma/chroma threshold paths can be tested independently.
struct SkipProbeResult {
    bool skip = false;
    int luma_decimate = 0;
    std::array<std::int64_t, 2> chroma_ssd{{0, 0}};
    std::array<int, 2> chroma_decimate{{0, 0}};
    std::array<bool, 2> chroma_dc_nonzero{{false, false}};
};

// Probe reference zero at an explicit, already-clipped P-skip MV.  This is the
// scalar 8-bit 4:2:0, no-weighting, no-noise-reduction path in
// encoder/macroblock.c.  It does not perform the surrounding ME cost test or
// modify any macroblock/cache state.
SkipProbeResult probe_p16_skip(const P16Input& input, MV skip_mv);

// Motion compensation only.  It uses the scalar x264 half-pel filters and
// 4:2:0 chroma interpolation.  All referenced border samples must be present.
P16Prediction motion_compensate_p16(const P16Input& input);

// The first constrained oracle is pinned to --no-psy.  In this snapshot
// --psy-rd 0:0 alone does not clear analyse.b_psy and therefore does not select
// this offset; see README.md.
inline constexpr int kSubme = 6;
inline constexpr int kNoPsyChromaLambda2Offset = 256;
inline constexpr bool kWeightedPrediction = false;
inline constexpr bool kPsyEnabled = false;
inline constexpr bool kDeblockRdo = false;
inline constexpr bool kTransform8x8 = false;
inline constexpr bool kTrellis = false;

struct P16Profile {
    int subme = kSubme;
    int bit_depth = 8;
    int chroma_format_420 = 1;
    int weighted_prediction = 0;
    int psy_enabled = 0;
    int chroma_lambda2_offset = kNoPsyChromaLambda2Offset;
    int deblock_rdo = 0;
    int transform_8x8 = 0;
    int trellis = 0;
};

inline constexpr P16Profile kP16Profile{};

enum class EntropyMode {
    Cavlc,
    Cabac,
};

struct P16RdResult {
    P16Prediction prediction;
    Plane reconstructed_y;
    Plane reconstructed_u;
    Plane reconstructed_v;

    // Canonical pixel-encoded state before either entropy writer mutates a
    // copy.  Coefficients are in x264 scan order; reconstruction uses the
    // separately retained natural-order dequantized blocks internally.
    x264_rd::MbState mb;
    int cbp_luma = 0;
    int cbp_chroma = 0;
    int chroma_qp = 0;
    int lambda2 = 0;
    int chroma_lambda2_offset = kNoPsyChromaLambda2Offset;

    std::int64_t ssd_luma = 0;
    std::int64_t ssd_chroma_u = 0;
    std::int64_t ssd_chroma_v = 0;
    std::int64_t ssd = 0;

    // Diagnostics for the deterministic decimation paths, not encoder mode
    // decisions.  They make the tested branch coverage explicit.
    bool luma_decimated = false;
    bool chroma_dc_only = false;
    bool chroma_early_terminated = false;

    // Both entropy observations are supplied for side-by-side checks.  cavlc
    // contains MSB-first RBSP bits without NAL escaping when emitted by the
    // existing adapter; cabac is the temporary post-write CABAC state.
    x264_rd::CavlcResult cavlc;
    x264_rd::CabacState cabac;
    x264_rd::RdCostResult rd; // selected by the EntropyMode argument
    EntropyMode mode = EntropyMode::Cavlc;
};

// Constrained whole-macroblock intra candidates for the same pinned 8-bit
// 4:2:0, non-trellis, 4x4-transform profile.  Prediction planes are supplied
// explicitly so this unit tests encoding/RD without hiding prediction or
// neighbour-reconstruction policy.  I4x4 mode arrays use fixed mode numbers;
// I16x16 and chroma modes use raw x264 prediction mode numbers.
enum class IntraType {
    I16x16,
    I4x4,
};

struct IntraInput {
    Plane source_y;                 // 16x16, padding must be zero
    Plane source_u;                 // 8x8, padding must be zero
    Plane source_v;                 // 8x8, padding must be zero
    Plane prediction_y;             // 16x16 predicted pixels, padding zero
    Plane prediction_u;             // 8x8 predicted pixels, padding zero
    Plane prediction_v;             // 8x8 predicted pixels, padding zero
    IntraType type = IntraType::I16x16;
    int intra16x16_pred_mode = 6;   // raw x264 mode (DC_128 for no neighbours)
    int chroma_pred_mode = 6;
    std::array<int, 16> intra4x4_pred{};  // fixed predicted modes for I4x4
    std::array<int, 16> intra4x4_mode{};  // fixed actual modes for I4x4
    std::optional<x264_rd::MbState> initial_mb;
    std::optional<x264_rd::CabacState> initial_cabac;
    int qp = 19;                    // fixed luma QP, 0..51
};

// Produce one whole I16x16 or I4x4 candidate, including chroma, real
// reconstruction, measured SSD, both entropy observations, and RD.  The
// result container is the same P16RdResult layout; no inter reference or MV
// fields are used for an intra candidate.
P16RdResult produce_intra_rd(const IntraInput& input, EntropyMode mode);

// Standard 8-bit 4:2:0 luma-QP to chroma-QP mapping (chroma QP offset zero).
int chroma_qp_for_luma_qp(int qp);

// Produce one whole P16 candidate.  The result includes real reconstructed
// planes and measured SSD, then connects a fresh MbState copy to the existing
// rd-cost CAVLC/CABAC and rd_cost_mb_from_ssd implementation.  No GPU work,
// deblocking, weighted prediction, psy term, or synthetic SSD is involved.
P16RdResult produce_p16_rd(const P16Input& input, EntropyMode mode);

} // namespace rd_pixels

#endif // BYTEEXACT_RD_PIXELS_HPP
