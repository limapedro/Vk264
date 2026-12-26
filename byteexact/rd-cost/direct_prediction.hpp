#pragma once

// Progressive B-direct MV prediction primitives from x264 common/mvpred.c.
// This is a CPU reference component; the Vulkan encoder can reuse the same
// rules once it has per-reference MV/ref history.

#include <array>
#include <cstdint>

#include "rd_cost.hpp"

namespace x264_direct {

struct MV {
    int x = 0;
    int y = 0;
};

inline bool operator==(MV a, MV b) { return a.x == b.x && a.y == b.y; }
inline bool operator!=(MV a, MV b) { return !(a == b); }

struct Neighbor {
    int ref = -2; // -1 intra, -2 unavailable, >=0 reference index
    MV mv{};
};

struct CollocatedMb {
    int mb_type = x264_rd::I_16x16;
    int partition = x264_rd::D_16x16;
    // Reference indices per 8x8 quadrant, for L0 and L1.
    std::array<std::array<int, 4>, 2> ref8;
    // Motion vectors per 4x4 block in raster order, for L0 and L1.
    std::array<std::array<MV, 16>, 2> mv{};

    CollocatedMb();
};

struct SpatialInput {
    Neighbor left[2];
    Neighbor top[2];
    Neighbor top_right[2];
    Neighbor top_left[2];
    bool has_left = false;
    bool has_top = false;
    bool has_top_right = false;
    CollocatedMb col;
};

struct SpatialResult {
    bool available = true;
    int partition = x264_rd::D_16x16;
    std::array<int, 16> ref[2]{};
    std::array<MV, 16> mv[2]{};
};

// Port of mb_predict_mv_direct16x16_spatial(..., b_interlaced=0).
// Neighbour and collocated arrays use the same ref/MV conventions as x264.
// The result contains one ref/MV pair per 4x4 luma block.
SpatialResult predict_spatial(const SpatialInput& input);

struct TemporalInput {
    CollocatedMb col;
    // x264 map_col_to_list0, indexed by collocated L0 ref + 2.  Valid
    // indices cover -2..15; negative mapped values make direct prediction
    // unavailable for that region.  No implicit list remapping is done.
    std::array<int, 18> col_to_list0;
    // x264 dist_scale_factor for each current list0 reference (0..15).
    std::array<int, 16> dist_scale_factor;

    TemporalInput();
};

using TemporalResult = SpatialResult;

// Port of mb_predict_mv_direct16x16_temporal for progressive frames.
// The caller supplies the exact list0 mapping and distance scale factors;
// this function performs x264's MV scaling, rounding, and L1 derivation.
TemporalResult predict_temporal(const TemporalInput& input);

} // namespace x264_direct
