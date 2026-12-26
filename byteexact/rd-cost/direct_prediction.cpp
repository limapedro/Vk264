#include "direct_prediction.hpp"

#include <algorithm>
#include <climits>
#include <cstdlib>

namespace x264_direct {
namespace {

bool is_intra(int type) {
    return type == x264_rd::I_4x4 || type == x264_rd::I_8x8 ||
           type == x264_rd::I_16x16 || type == x264_rd::I_PCM;
}

MV median(MV a, MV b, MV c) {
    return {
        std::min(std::max(a.x, b.x), std::max(std::min(a.x, b.x), c.x)),
        std::min(std::max(a.y, b.y), std::max(std::min(a.y, b.y), c.y)),
    };
}

int minimum_ref(const Neighbor& a, const Neighbor& b, const Neighbor& c) {
    // x264 deliberately compares these as unsigned values: negative intra /
    // unavailable markers lose to every nonnegative reference index.
    const unsigned value = std::min({static_cast<unsigned>(a.ref),
                                     static_cast<unsigned>(b.ref),
                                     static_cast<unsigned>(c.ref)});
    return value > static_cast<unsigned>(INT_MAX) ? -1 : static_cast<int>(value);
}

Neighbor top_right_or_left(const SpatialInput& input, int list) {
    if (input.has_top_right && input.top_right[list].ref != -2)
        return input.top_right[list];
    return input.top_left[list];
}

void predict_neighbour(const Neighbor& a, const Neighbor& b, const Neighbor& c,
                       int& out_ref, MV& out_mv) {
    const int ref = minimum_ref(a, b, c);
    if (ref < 0) {
        out_ref = -1;
        out_mv = {};
        return;
    }
    const int count = int(a.ref == ref) + int(b.ref == ref) + int(c.ref == ref);
    out_ref = ref;
    if (count > 1) {
        out_mv = median(a.mv, b.mv, c.mv);
    } else if (a.ref == ref) {
        out_mv = a.mv;
    } else if (b.ref == ref) {
        out_mv = b.mv;
    } else if (c.ref == ref) {
        out_mv = c.mv;
    } else if (b.ref == -2 && c.ref == -2 && a.ref != -2) {
        out_mv = a.mv;
    } else {
        out_mv = median(a.mv, b.mv, c.mv);
    }
}

void fill_constant(std::array<int, 16>& refs, std::array<MV, 16>& mvs,
                   int ref, MV mv) {
    refs.fill(ref);
    mvs.fill(mv);
}

int region_block(int x8, int y8, int x, int y) {
    return (2 * y8 + y) * 4 + 2 * x8 + x;
}

void zero_region(SpatialResult& result, int list, int x8, int y8,
                 int width, int height) {
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x)
            result.mv[list][region_block(x8, y8, x, y)] = {};
    }
}

void set_region(SpatialResult& result, int list, int x8, int y8,
                int width, int height, int ref, MV mv) {
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int block = region_block(x8, y8, x, y);
            result.ref[list][block] = ref;
            result.mv[list][block] = mv;
        }
    }
}

// x264 uses an arithmetic right shift on its supported compilers.  Spell out
// floor division so the CPU reference has the same result for negative values
// on every compiler.
int shift_right_8(int value) {
    const std::int64_t wide = value;
    if (wide >= 0)
        return static_cast<int>(wide / 256);
    return static_cast<int>(-((-wide + 255) / 256));
}

bool valid_partition(int partition) {
    return partition >= x264_rd::D_8x8 && partition <= x264_rd::D_16x16;
}

} // namespace

CollocatedMb::CollocatedMb() {
    for (auto& list : ref8) list.fill(-1);
}

TemporalInput::TemporalInput() {
    // Keep unavailable mappings explicit.  Callers must install the actual
    // x264 list remapping for reordered/B-pyramid reference lists.
    col_to_list0.fill(-2);
    col_to_list0[1] = -1; // collocated ref -1
    dist_scale_factor.fill(256);
}

SpatialResult predict_spatial(const SpatialInput& input) {
    SpatialResult result;
    result.partition = input.col.partition;
    if (!valid_partition(input.col.partition)) {
        result.available = false;
        return result;
    }

    int current_ref[2] = {-1, -1};
    MV current_mv[2]{};
    for (int list = 0; list < 2; ++list) {
        const Neighbor a = input.has_left ? input.left[list] : Neighbor{};
        const Neighbor b = input.has_top ? input.top[list] : Neighbor{};
        const Neighbor c = top_right_or_left(input, list);
        predict_neighbour(a, b, c, current_ref[list], current_mv[list]);
        fill_constant(result.ref[list], result.mv[list], current_ref[list], current_mv[list]);
    }

    // If both current lists are unavailable, x264 selects ref 0 for both
    // lists and leaves the zero MVs established above.
    if (current_ref[0] < 0 && current_ref[1] < 0) {
        for (int list = 0; list < 2; ++list)
            result.ref[list].fill(0);
        return result;
    }

    // Early-out cases: zero current MVs, an intra collocated MB, or two
    // nonzero current reference indices need no col_zero_flag processing.
    if ((current_mv[0] == MV{} && current_mv[1] == MV{}) ||
        is_intra(input.col.mb_type) ||
        (current_ref[0] != 0 && current_ref[1] != 0))
        return result;

    const int partition_delta = x264_rd::D_16x16 - input.col.partition;
    const int max_i8 = partition_delta + 1;
    const int step = input.col.partition == x264_rd::D_16x8 ? 2 : 1;
    const int width = 4 >> (partition_delta & 1);
    const int height = 4 >> (partition_delta >> 1);

    for (int i8 = 0; i8 < max_i8; i8 += step) {
        const int x8 = i8 & 1;
        const int y8 = i8 >> 1;
        // Progressive layout: ypart=3*y8, b8_stride=2, b4_stride=4.
        // In a per-MB raster array this samples the lower/right 4x4 block
        // of each region, exactly as x264's global-stride indexing does.
        const int o8 = x8 + 2 * y8;
        const int o4 = 3 * x8 + 12 * y8;
        int col_list = -1;
        if (input.col.ref8[0][o8] == 0)
            col_list = 0;
        else if (input.col.ref8[0][o8] < 0 && input.col.ref8[1][o8] == 0)
            col_list = 1;
        else
            continue;

        const MV col_mv = input.col.mv[col_list][o4];
        if (std::abs(col_mv.x) > 1 || std::abs(col_mv.y) > 1) continue;
        if (current_ref[0] == 0) zero_region(result, 0, x8, y8, width, height);
        if (current_ref[1] == 0) zero_region(result, 1, x8, y8, width, height);
    }
    return result;
}

TemporalResult predict_temporal(const TemporalInput& input) {
    TemporalResult result;
    result.partition = input.col.partition;
    if (!valid_partition(input.col.partition)) {
        result.available = false;
        return result;
    }

    const int partition_delta = x264_rd::D_16x16 - input.col.partition;
    const int max_i8 = partition_delta + 1;
    const int step = input.col.partition == x264_rd::D_16x8 ? 2 : 1;
    const int width = 4 >> (partition_delta & 1);
    const int height = 4 >> (partition_delta >> 1);

    // The temporal routine initializes the complete L1 ref cache to zero.
    for (int list = 0; list < 2; ++list) result.ref[list].fill(0);

    for (int i8 = 0; i8 < max_i8; i8 += step) {
        const int x8 = i8 & 1;
        const int y8 = i8 >> 1;
        const int o8 = x8 + 2 * y8;
        const int o4 = 3 * x8 + 12 * y8;

        if (is_intra(input.col.mb_type)) {
            set_region(result, 0, x8, y8, width, height, 0, {});
            set_region(result, 1, x8, y8, width, height, 0, {});
            continue;
        }

        const int col_ref = input.col.ref8[0][o8];
        if (col_ref < -2 || col_ref >= 16) {
            result.available = false;
            return result;
        }
        const int current_ref = input.col_to_list0[col_ref + 2];
        if (current_ref < 0 || current_ref >= 16) {
            // The collocated reference is not in the current list0.
            result.available = false;
            return result;
        }

        const int scale = input.dist_scale_factor[current_ref];
        const MV col_mv = input.col.mv[0][o4];
        // Progressive yshift=1: (mv_col[1] * 2) / 2 == mv_col[1].
        const int mv_y = (col_mv.y * 2) / 2;
        const MV l0{
            shift_right_8(scale * col_mv.x + 128),
            shift_right_8(scale * mv_y + 128),
        };
        const MV l1{l0.x - col_mv.x, l0.y - col_mv.y};
        set_region(result, 0, x8, y8, width, height, current_ref, l0);
        set_region(result, 1, x8, y8, width, height, 0, l1);
    }
    return result;
}

} // namespace x264_direct
