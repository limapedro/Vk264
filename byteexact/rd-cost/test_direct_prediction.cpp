#include "direct_prediction.hpp"

#include <cstdio>

namespace {

int checks = 0;
int failures = 0;

void expect(bool condition, const char* label) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", label);
    }
}

void expect_mv(x264_direct::MV actual, int x, int y, const char* label) {
    ++checks;
    if (actual.x != x || actual.y != y) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s (got %d,%d expected %d,%d)\n",
                     label, actual.x, actual.y, x, y);
    }
}

x264_direct::SpatialInput fixture() {
    x264_direct::SpatialInput input;
    input.has_left = input.has_top = input.has_top_right = true;
    input.col.mb_type = x264_rd::P_L0;
    input.col.partition = x264_rd::D_16x16;
    for (auto& list : input.col.ref8) list.fill(1);
    return input;
}

void test_unavailable_neighbours() {
    x264_direct::SpatialInput input;
    const auto result = x264_direct::predict_spatial(input);
    expect(result.available, "unavailable direct prediction remains available");
    for (int list = 0; list < 2; ++list) {
        for (int block = 0; block < 16; ++block) {
            expect(result.ref[list][block] == 0, "unavailable neighbours select ref zero");
            expect_mv(result.mv[list][block], 0, 0, "unavailable neighbours use zero MV");
        }
    }
}

void test_neighbour_prediction() {
    auto input = fixture();
    input.left[0] = {0, {4, 8}};
    input.top[0] = {0, {10, 12}};
    input.top_right[0] = {1, {20, 24}};
    input.top_left[0] = {0, {100, 100}};
    input.left[1] = {1, {1, 2}};
    input.top[1] = {1, {3, 4}};
    input.top_right[1] = {1, {5, 6}};
    const auto result = x264_direct::predict_spatial(input);
    for (int block = 0; block < 16; ++block) {
        expect(result.ref[0][block] == 0, "L0 neighbour reference");
        expect(result.ref[1][block] == 1, "L1 neighbour reference");
        expect_mv(result.mv[0][block], 10, 12, "L0 median neighbour MV");
        expect_mv(result.mv[1][block], 3, 4, "L1 median neighbour MV");
    }
}

void test_col_zero_flag() {
    auto input = fixture();
    input.left[0] = input.top[0] = input.top_right[0] = {0, {8, 8}};
    input.left[1] = input.top[1] = input.top_right[1] = {1, {12, 12}};
    input.col.ref8[0][0] = 0;
    input.col.ref8[1][0] = 1;
    input.col.mv[0][0] = {1, -1};
    const auto result = x264_direct::predict_spatial(input);
    for (int block = 0; block < 16; ++block) {
        expect_mv(result.mv[0][block], 0, 0, "col_zero_flag clears current L0 MV");
        expect_mv(result.mv[1][block], 12, 12, "col_zero_flag preserves nonzero L1 ref MV");
    }
}

void test_col_zero_flag_uses_l1_when_l0_is_intra() {
    auto input = fixture();
    input.left[0] = input.top[0] = input.top_right[0] = {0, {8, 8}};
    input.left[1] = input.top[1] = input.top_right[1] = {0, {12, 12}};
    input.col.ref8[0][0] = -1;
    input.col.ref8[1][0] = 0;
    input.col.mv[1][0] = {1, 1};
    const auto result = x264_direct::predict_spatial(input);
    for (int block = 0; block < 16; ++block) {
        expect_mv(result.mv[0][block], 0, 0, "intra-col L0 uses col L1 zero flag for current L0");
        expect_mv(result.mv[1][block], 0, 0, "intra-col L0 uses col L1 zero flag for current L1");
    }
}

void test_partitioned_col_zero_flag() {
    auto input = fixture();
    input.col.partition = x264_rd::D_8x8;
    input.left[0] = input.top[0] = input.top_right[0] = {0, {8, 8}};
    input.left[1] = input.top[1] = input.top_right[1] = {1, {12, 12}};
    input.col.ref8[0] = {0, 1, 1, 1};
    input.col.mv[0][0] = {1, 1};
    const auto result = x264_direct::predict_spatial(input);
    expect(result.partition == x264_rd::D_8x8, "collocated partition is propagated");
    const int zero_blocks[4] = {0, 1, 4, 5};
    for (int block = 0; block < 16; ++block) {
        bool zero = false;
        for (int candidate : zero_blocks) zero |= candidate == block;
        expect_mv(result.mv[0][block], zero ? 0 : 8, zero ? 0 : 8,
                  "8x8 col_zero_flag affects only its quadrant");
        expect_mv(result.mv[1][block], 12, 12, "partitioned col_zero_flag preserves L1");
    }
}

void test_intra_collocated_and_invalid_partition() {
    auto input = fixture();
    input.left[0] = input.top[0] = input.top_right[0] = {0, {8, 8}};
    input.left[1] = input.top[1] = input.top_right[1] = {1, {12, 12}};
    input.col.mb_type = x264_rd::I_16x16;
    input.col.ref8[0][0] = 0;
    input.col.mv[0][0] = {1, 1};
    const auto result = x264_direct::predict_spatial(input);
    expect_mv(result.mv[0][0], 8, 8, "intra collocated MB keeps spatial L0 predictor");
    expect_mv(result.mv[1][0], 12, 12, "intra collocated MB keeps spatial L1 predictor");

    input.col.partition = 99;
    const auto invalid = x264_direct::predict_spatial(input);
    expect(!invalid.available, "invalid collocated partition is rejected");
}

x264_direct::TemporalInput temporal_fixture() {
    x264_direct::TemporalInput input;
    input.col.mb_type = x264_rd::P_L0;
    input.col.partition = x264_rd::D_16x16;
    input.col.ref8[0].fill(0);
    input.col.ref8[1].fill(0);
    for (int ref = 0; ref < 16; ++ref)
        input.col_to_list0[ref + 2] = ref;
    return input;
}

void test_temporal_scaling_and_negative_rounding() {
    auto input = temporal_fixture();
    input.dist_scale_factor[0] = 128;
    input.col.mv[0][0] = {4, -3};
    auto result = x264_direct::predict_temporal(input);
    expect(result.available, "temporal direct prediction is available");
    expect_mv(result.mv[0][0], 2, -1, "temporal L0 uses rounded scale");
    expect_mv(result.mv[1][0], -2, 2, "temporal L1 is L0 minus collocated MV");
    expect(result.ref[0][0] == 0 && result.ref[1][0] == 0,
           "temporal direct refs use mapped L0 and zero L1");

    input.col.mv[0][0] = {-3, -3};
    result = x264_direct::predict_temporal(input);
    expect_mv(result.mv[0][0], -1, -1, "negative temporal numerator rounds down");
    expect_mv(result.mv[1][0], 2, 2, "negative temporal L1 derivation");

    input.dist_scale_factor[0] = 256;
    input.col.mv[0][0] = {7, 9};
    result = x264_direct::predict_temporal(input);
    expect_mv(result.mv[0][0], 7, 9, "unity temporal scale preserves L0");
    expect_mv(result.mv[1][0], 0, 0, "unity temporal scale zeroes L1");
}

void test_temporal_reference_mapping() {
    auto input = temporal_fixture();
    input.col.ref8[0].fill(1);
    input.col_to_list0[1 + 2] = 0;
    input.dist_scale_factor[0] = 128;
    input.dist_scale_factor[1] = 256;
    input.col.mv[0][0] = {4, 4};
    const auto result = x264_direct::predict_temporal(input);
    expect(result.available, "mapped temporal reference is available");
    expect(result.ref[0][0] == 0, "temporal result uses current list0 index");
    expect_mv(result.mv[0][0], 2, 2, "temporal scale uses mapped reference");

    input.col_to_list0[1 + 2] = -2;
    const auto unavailable = x264_direct::predict_temporal(input);
    expect(!unavailable.available, "unmapped collocated reference is rejected");
}

void test_temporal_partition_sampling_and_intra() {
    auto input = temporal_fixture();
    input.col.partition = x264_rd::D_8x8;
    const int sampled[4] = {0, 3, 12, 15};
    for (int quadrant = 0; quadrant < 4; ++quadrant)
        input.col.mv[0][sampled[quadrant]] = {quadrant + 1, quadrant + 2};
    const auto result = x264_direct::predict_temporal(input);
    expect(result.available, "temporal 8x8 prediction is available");
    const int blocks[4][4] = {{0, 1, 4, 5}, {2, 3, 6, 7},
                              {8, 9, 12, 13}, {10, 11, 14, 15}};
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        for (int block : blocks[quadrant]) {
            expect_mv(result.mv[0][block], quadrant + 1, quadrant + 2,
                      "temporal 8x8 samples lower/right collocated MV");
            expect_mv(result.mv[1][block], 0, 0,
                      "temporal 8x8 L1 uses unity-scale difference");
        }
    }

    input.col.mb_type = x264_rd::I_16x16;
    input.col_to_list0.fill(-2);
    const auto intra = x264_direct::predict_temporal(input);
    expect(intra.available, "intra collocated temporal prediction remains available");
    for (int list = 0; list < 2; ++list) {
        for (int block = 0; block < 16; ++block) {
            expect(intra.ref[list][block] == 0, "intra temporal ref is zero");
            expect_mv(intra.mv[list][block], 0, 0, "intra temporal MV is zero");
        }
    }
}

} // namespace

int main() {
    test_unavailable_neighbours();
    test_neighbour_prediction();
    test_col_zero_flag();
    test_col_zero_flag_uses_l1_when_l0_is_intra();
    test_partitioned_col_zero_flag();
    test_intra_collocated_and_invalid_partition();
    test_temporal_scaling_and_negative_rounding();
    test_temporal_reference_mapping();
    test_temporal_partition_sampling_and_intra();
    std::printf("direct prediction CPU tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
