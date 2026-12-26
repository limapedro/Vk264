// Strict core-164 MB 1 replay for the 194x130 six-frame parity fixture.
// The embedded planes and cache state come from instrumented reference runs
// whose streams matched SHA-256 9513379c... (CAVLC) and 89ea4140... (CABAC).
// The I4 chroma planes are captured immediately before x264_mb_encode_chroma;
// the earlier pre-RD debug buffer contains the preceding I16 reconstruction.
#include "rd_pixels.hpp"
#include "rd_cost.hpp"
#include "intra_mb1_fixture.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace rd_pixels;



using namespace intra_mb1_fixture;

static int failures = 0;
static void check(bool condition, const char* label, const char* name, int type) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL %s type=%d: %s\n", name, type, label);
    }
}

static void run_case(const char* name, const Capture& capture, EntropyMode mode,
                     int expected_i16_cost, int expected_i4_cost,
                     int expected_i16_bit_cost, int expected_i4_bit_cost) {
    for (int type = 0; type < 2; ++type) {
        const IntraType intra_type = type == 0 ? IntraType::I16x16 : IntraType::I4x4;
        const auto result = produce_intra_rd(make_input(capture, intra_type), mode);
        const int expected_cost = type == 0 ? expected_i16_cost : expected_i4_cost;
        const int expected_bits = type == 0 ? expected_i16_bit_cost : expected_i4_bit_cost;
        const int expected_ssd = type == 0 ? 177 : 280;
        std::printf("%s type=%d ssd=%lld cbp=%d/%d cavlc_bits=%d cavlc_rd_bits=%lld "
                    "cabac_f8=%lld rd_bits=%lld rd_bit_cost=%lld rd_cost=%d\n",
                    name, type, static_cast<long long>(result.ssd), result.cbp_luma,
                    result.cbp_chroma, result.cavlc.bits,
                    static_cast<long long>(result.cavlc.bit_length),
                    static_cast<long long>(result.cabac.f8_bits_encoded),
                    static_cast<long long>(result.rd.f8_bits),
                    static_cast<long long>(result.rd.bit_cost), result.rd.cost);
        check(result.ssd == expected_ssd, "SSD", name, type);
        check(result.cbp_luma == 15 && result.cbp_chroma == 2, "CBP", name, type);
        check(result.rd.bit_cost == expected_bits, "RD bit cost", name, type);
        check(result.rd.cost == expected_cost, "RD cost", name, type);
    }
}

int main() {
    run_case("cavlc", make_cavlc(), EntropyMode::Cavlc, 3538, 3568, 3361, 3288);
    run_case("cabac", make_cabac(), EntropyMode::Cabac, 2618, 2498, 2441, 2218);
    if (failures) {
        std::fprintf(stderr, "FAILURES=%d\n", failures);
        return 1;
    }
    std::printf("MB1 replay PASS\n");
    return 0;
}
