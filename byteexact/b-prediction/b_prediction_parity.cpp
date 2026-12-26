#include "../harness/parity_harness.hpp"
#include "../../src/reference_lists.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr std::uint32_t W = 2, H = 2, MB = W * H, REFS = 2, TARGET = 3;
constexpr std::uint32_t MATCH_STRIDE = 9, HISTORY_STRIDE = 36;
constexpr std::uint32_t LIST0_FLAG = 1u << 16u;
constexpr std::uint32_t LIST1_FLAG = 1u << 17u;
constexpr std::uint32_t EXPLICIT_FLAG = 1u << 18u;
constexpr std::uint32_t NO_REF = 1u << 19u;

struct MV { int x = 0, y = 0; };

std::uint32_t bMotionBase() {
    const std::uint32_t vectorEntries = (10u + REFS) * MB;
    const std::uint32_t historyWords = (REFS + 2u) * MB * HISTORY_STRIDE;
    const std::uint32_t directWords = MB * HISTORY_STRIDE;
    return vectorEntries + (historyWords + directWords) / 4u;
}

struct Fixture {
    std::vector<std::uint32_t> motion = std::vector<std::uint32_t>(4 * (bMotionBase() + MATCH_STRIDE * MB), 0);
    std::vector<std::uint32_t> aux = std::vector<std::uint32_t>(16 + MB + x264_reference::x264ReferenceMetadataWords, 0);
    std::vector<std::uint32_t> output = std::vector<std::uint32_t>(MB, 0);
};

void setMatch(Fixture& f, std::uint32_t entry, MV mv, std::uint32_t mode) {
    const std::uint32_t base = 4 * entry;
    f.motion.at(base) = static_cast<std::uint32_t>(mv.x);
    f.motion.at(base + 1) = static_cast<std::uint32_t>(mv.y);
    f.motion.at(base + 2) = 0;
    f.motion.at(base + 3) = mode;
}

void setL0(Fixture& f, std::uint32_t slot, int ref, MV mv, bool enabled = true) {
    std::uint32_t mode = (enabled ? LIST0_FLAG : NO_REF) |
                         ((static_cast<std::uint32_t>(ref) & 15u) << 1u);
    if (slot == 0) mode |= EXPLICIT_FLAG;
    setMatch(f, MATCH_STRIDE * TARGET + slot, mv, mode);
}

void setL1(Fixture& f, std::uint32_t slot, int ref, MV mv, bool enabled = true) {
    const std::uint32_t mode = (enabled ? LIST1_FLAG : NO_REF) |
                               ((static_cast<std::uint32_t>(ref) & 15u) << 1u);
    setMatch(f, bMotionBase() + MATCH_STRIDE * TARGET + slot, mv, mode);
}

void setShape(Fixture& f, std::uint32_t shape) {
    const std::uint32_t index = 4 * (MATCH_STRIDE * TARGET) + 3;
    f.motion.at(index) = (f.motion.at(index) & ~(3u << 12u)) | (shape << 12u);
}

Fixture makeFixture() {
    Fixture f;
    const std::uint32_t meta = 16 + MB;
    f.aux[meta] = 1;       // list0 count
    f.aux[meta + 1] = 1;   // list1 count
    f.aux[meta + 2] = 2;   // list0 ref0 -> reconstruction slot 2
    f.aux[meta + 2 + 16] = 5; // list1 ref0 -> reconstruction slot 5
    f.aux[meta + 68] = 32; // implicit bipred weight for ref0/ref0
    f.aux[7] = 3;          // current B history slot
    f.aux[8] = 1;          // enable motion history
    return f;
}

struct Options {
    std::uint32_t plane = 0, blockX = 0, blockY = 0;
    std::uint32_t partitioned = 0, shape = 0, x = 1, y = 2;
};

std::uint32_t runCase(byteexact::Gpu& gpu, const char* spv, Fixture& f, const Options& o = {}) {
    std::vector<std::uint32_t> push{W, H, REFS, 1, o.plane, o.blockX, o.blockY,
                                    o.partitioned, o.shape, o.x, o.y};
    std::vector<std::vector<std::uint32_t>> buffers{f.motion, f.aux, f.output};
    gpu.run(spv, buffers, push, 1);
    f.motion = std::move(buffers[0]);
    f.aux = std::move(buffers[1]);
    f.output = std::move(buffers[2]);
    return f.output.at(TARGET);
}

int predicted(std::uint32_t address, MV mv, int plane, int x, int y) {
    return std::clamp(static_cast<int>(address) + mv.x * 3 + mv.y * 5 + plane * 11 + x + 2 * y, 0, 255);
}

int checks = 0, failures = 0;
void expect(std::uint32_t actual, int expected, const char* label) {
    ++checks;
    if (actual != static_cast<std::uint32_t>(expected)) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s (actual=%u expected=%d)\n", label, actual, expected);
    }
}
void expectTrue(bool condition, const char* label) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", label);
    }
}

std::uint32_t historyBase(std::uint32_t slot, std::uint32_t mb) {
    return 4 * ((10u + REFS) * MB) + (slot * MB + mb) * HISTORY_STRIDE;
}
std::uint32_t packMv(MV mv) {
    return (static_cast<std::uint32_t>(mv.x) & 65535u) |
           ((static_cast<std::uint32_t>(mv.y) & 65535u) << 16u);
}
MV unpackMv(std::uint32_t value) {
    const int x = static_cast<int>(value & 65535u);
    const int y = static_cast<int>((value >> 16u) & 65535u);
    return {x >= 32768 ? x - 65536 : x, y >= 32768 ? y - 65536 : y};
}
bool sameMv(MV a, MV b) { return a.x == b.x && a.y == b.y; }

void checkBiHistory(const Fixture& f) {
    const std::uint32_t base = historyBase(3, TARGET);
    expect(f.motion.at(base) & 255u, 16, "B_BI_BI history type");
    expect((f.motion.at(base) >> 8u) & 255u, 16, "B_BI_BI history partition");
    expect(f.motion.at(base + 1), 0, "B_BI_BI L0 refs");
    expect(f.motion.at(base + 2), 0, "B_BI_BI L1 refs");
    expectTrue(sameMv(unpackMv(f.motion.at(base + 3)), {4, 8}), "B_BI_BI L0 MV");
    expectTrue(sameMv(unpackMv(f.motion.at(base + 3 + 16)), {-4, -8}), "B_BI_BI L1 MV");
}

void checkL1History(const Fixture& f) {
    const std::uint32_t base = historyBase(3, TARGET);
    expect(f.motion.at(base) & 255u, 12, "B_L1_L1 history type");
    expect((f.motion.at(base) >> 8u) & 255u, 16, "B_L1_L1 history partition");
    expect(f.motion.at(base + 1), 0xffffffffu, "B_L1_L1 unavailable L0 refs");
    expect(f.motion.at(base + 2), 0, "B_L1_L1 L1 refs");
    expectTrue(sameMv(unpackMv(f.motion.at(base + 3)), {0, 0}), "B_L1_L1 zero L0 MV");
    expectTrue(sameMv(unpackMv(f.motion.at(base + 3 + 16)), {-4, 12}), "B_L1_L1 L1 MV");
}

void runCases(byteexact::Gpu& gpu, const char* spv) {
    {
        auto f = makeFixture();
        setL0(f, 0, 0, {4, -8});
        setL1(f, 0, 0, {0, 0}, false);
        expect(runCase(gpu, spv, f), predicted(2, {4, -8}, 0, 1, 2), "B L0-only");
    }
    {
        auto f = makeFixture();
        setL0(f, 0, -1, {0, 0}, false);
        setL1(f, 0, 0, {-4, 12});
        const std::uint32_t actual = runCase(gpu, spv, f);
        expect(actual, predicted(5, {-4, 12}, 0, 1, 2), "B L1-only appended region");
        checkL1History(f);
    }
    {
        auto f = makeFixture();
        setL0(f, 0, 0, {4, 8});
        setL1(f, 0, 0, {-4, -8});
        f.aux[16 + MB + 68] = 48;
        const int p0 = predicted(2, {4, 8}, 0, 1, 2);
        const int p1 = predicted(5, {-4, -8}, 0, 1, 2);
        const std::uint32_t actual = runCase(gpu, spv, f);
        expect(actual, std::clamp((p0 * 48 + p1 * 16 + 32) >> 6, 0, 255), "B bipred weight");
        checkBiHistory(f);
    }
    {
        auto f = makeFixture();
        setL0(f, 0, 0, {4, 8});
        setL1(f, 0, -1, {0, 0}, false);
        expect(runCase(gpu, spv, f), predicted(2, {4, 8}, 0, 1, 2), "invalid L1 falls back to L0");
    }
    {
        auto f = makeFixture();
        setL0(f, 0, -1, {0, 0}, false);
        setL1(f, 0, -1, {0, 0}, false);
        expect(runCase(gpu, spv, f), 128, "invalid lists use DC-128 fallback");
    }
    {
        auto f = makeFixture();
        setL0(f, 0, 0, {100, 100}, false);
        setL1(f, 0, 0, {100, 100}, false);
        setL0(f, 4, 0, {4, 8});
        setL1(f, 4, 0, {-4, -8});
        f.aux[16 + MB + 68] = 32;
        setShape(f, 1);
        Options o; o.partitioned = 1; o.shape = 1; o.blockX = 2; o.blockY = 2;
        const int p0 = predicted(2, {4, 8}, 0, 1, 2);
        const int p1 = predicted(5, {-4, -8}, 0, 1, 2);
        const std::uint32_t actual = runCase(gpu, spv, f, o);
        expect(actual, (p0 + p1 + 1) >> 1, "B_8x8 partition slot");
        const std::uint32_t base = historyBase(3, TARGET);
        expect(f.motion.at(base) & 255u, 17, "B_8x8 history type");
        expect((f.motion.at(base) >> 8u) & 255u, 13, "B_8x8 history partition");
        expect(f.motion.at(base + 1), 0x00ffffffu, "B_8x8 unavailable quadrant refs");
        expect(f.motion.at(base + 2), 0x00ffffffu, "B_8x8 unavailable L1 quadrant refs");
        expectTrue(sameMv(unpackMv(f.motion.at(base + 3 + 10)), {4, 8}), "B_8x8 L0 quadrant MV");
        expectTrue(sameMv(unpackMv(f.motion.at(base + 3 + 16 + 10)), {-4, -8}), "B_8x8 L1 quadrant MV");
    }
    {
        auto f = makeFixture();
        setL0(f, 6, 0, {4, -8});
        setL1(f, 6, 0, {-4, 12}, false);
        setShape(f, 2);
        Options o; o.plane = 1; o.partitioned = 1; o.shape = 2; o.blockX = 1; o.blockY = 1;
        expect(runCase(gpu, spv, f, o), predicted(2, {4, -8}, 1, 1, 2), "chroma 16x8 partition slot");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: b_prediction_parity <shader.spv>\n");
        return 2;
    }
    try {
        byteexact::Gpu gpu;
        runCases(gpu, argv[1]);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "b-prediction harness error: %s\n", error.what());
        return 2;
    }
    std::printf("b-prediction: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
