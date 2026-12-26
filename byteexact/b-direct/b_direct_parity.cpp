#include "../harness/parity_harness.hpp"
#include "../../src/reference_lists.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr std::uint32_t W = 3, H = 2, MB = W * H, REFS = 2, SLOTS = REFS + 2;
constexpr std::uint32_t VECTOR_ENTRIES = MB * (10 + REFS);
constexpr std::uint32_t HISTORY_WORDS = SLOTS * MB * 36;
constexpr std::uint32_t TOTAL_WORDS = 4 * VECTOR_ENTRIES + HISTORY_WORDS + MB * 36;

struct MV { int x = 0, y = 0; };
using Refs = std::array<std::array<int, 4>, 2>;
using Mvs = std::array<std::array<MV, 16>, 2>;

struct MbData {
    int type = 4, partition = 16;
    Refs refs{};
    Mvs mvs{};
};

MbData constantMb(int type, int partition, int ref0, MV mv0, int ref1, MV mv1) {
    MbData d;
    d.type = type;
    d.partition = partition;
    for (int list = 0; list < 2; ++list) {
        d.refs[list].fill(list == 0 ? ref0 : ref1);
        d.mvs[list].fill(list == 0 ? mv0 : mv1);
    }
    return d;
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

std::uint32_t historyBase(std::uint32_t slot, std::uint32_t mb) {
    return 4u * VECTOR_ENTRIES + (slot * MB + mb) * 36u;
}
std::uint32_t directBase(std::uint32_t mb) {
    return 4u * VECTOR_ENTRIES + HISTORY_WORDS + mb * 36u;
}

void setWord(std::vector<std::uint32_t>& words, std::uint32_t index, std::uint32_t value) {
    words.at(index) = value;
}
std::uint32_t getWord(const std::vector<std::uint32_t>& words, std::uint32_t index) {
    return words.at(index);
}

void setMb(std::vector<std::uint32_t>& words, std::uint32_t slot, std::uint32_t mb,
           const MbData& d) {
    const std::uint32_t base = historyBase(slot, mb);
    setWord(words, base, static_cast<std::uint32_t>(d.type) |
           (static_cast<std::uint32_t>(d.partition) << 8u));
    for (int list = 0; list < 2; ++list) {
        std::uint32_t refWord = 0;
        for (int q = 0; q < 4; ++q)
            refWord |= (static_cast<std::uint32_t>(d.refs[list][q]) & 255u) << (8u * q);
        setWord(words, base + 1u + list, refWord);
        for (int block = 0; block < 16; ++block)
            setWord(words, base + 3u + list * 16u + block, packMv(d.mvs[list][block]));
    }
    setWord(words, base + 35u, 0u);
}

struct Fixture {
    std::vector<std::uint32_t> motion = std::vector<std::uint32_t>(TOTAL_WORDS, 0);
    std::vector<std::uint32_t> aux = std::vector<std::uint32_t>(
        16 + MB + x264_reference::x264ReferenceMetadataWords, 0);
};

Fixture makeFixture(bool spatial) {
    Fixture f;
    for (std::uint32_t mb = 0; mb < MB; ++mb) {
        setMb(f.motion, 2, mb, constantMb(8, 16, 0, {0, 0}, 1, {0, 0}));
        setMb(f.motion, 1, mb, constantMb(4, 16, 1, {0, 0}, 1, {0, 0}));
    }
    f.aux[5] = 1; // collocated slot
    f.aux[7] = 2; // current history slot
    f.aux[8] = 1;
    f.aux[10] = spatial ? 1u : 0u;

    x264_reference::PictureReferenceInfo info;
    info.list[0].count = 1;
    info.list[0].entries[0].slot = 0;
    info.list[0].entries[0].poc = 0;
    info.list[1].count = 1;
    info.list[1].entries[0].slot = 1;
    info.list[1].entries[0].poc = 8;
    info.colToList0[2] = 0;
    info.temporalScale[0] = 128;
    const auto packed = x264_reference::packPictureReferenceInfo(info);
    std::copy(packed.begin(), packed.end(), f.aux.begin() + 16 + MB);
    return f;
}

void setNeighbours(Fixture& f, bool zeroFlag) {
    const MV left0 = zeroFlag ? MV{8, 8} : MV{4, 8};
    const MV top0 = zeroFlag ? MV{8, 8} : MV{10, 12};
    const MV tr0 = zeroFlag ? MV{8, 8} : MV{20, 24};
    const MV left1 = zeroFlag ? MV{12, 12} : MV{1, 2};
    const MV top1 = zeroFlag ? MV{12, 12} : MV{3, 4};
    const MV tr1 = zeroFlag ? MV{12, 12} : MV{5, 6};
    setMb(f.motion, 2, 3, constantMb(8, 16, 0, left0, 1, left1)); // left
    setMb(f.motion, 2, 1, constantMb(8, 16, 0, top0, 1, top1));  // top
    setMb(f.motion, 2, 2, constantMb(8, 16, 0, tr0, 1, tr1));    // top-right
    setMb(f.motion, 2, 0, constantMb(8, 16, 0, {100, 100}, 1, {7, 8}));
}

struct Expected {
    bool available = true;
    int partition = 16;
    std::array<std::array<int, 16>, 2> refs{};
    std::array<std::array<MV, 16>, 2> mvs{};
};

Expected constantExpected(int ref0, MV mv0, int ref1, MV mv1) {
    Expected e;
    for (int list = 0; list < 2; ++list) {
        e.refs[list].fill(list == 0 ? ref0 : ref1);
        e.mvs[list].fill(list == 0 ? mv0 : mv1);
    }
    return e;
}

int checks = 0, failures = 0;
void expect(bool condition, const char* label) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", label);
    }
}

void checkResult(const Fixture& f, std::uint32_t mb, const Expected& e) {
    const std::uint32_t base = directBase(mb);
    expect((getWord(f.motion, base + 35u) != 0u) == e.available, "direct availability");
    if (!e.available) return;
    expect(((getWord(f.motion, base) >> 8u) & 255u) == static_cast<std::uint32_t>(e.partition),
           "direct partition");
    for (int list = 0; list < 2; ++list) {
        const std::uint32_t refWord = getWord(f.motion, base + 1u + list);
        for (int q = 0; q < 4; ++q) {
            const int block = (q >> 1) * 8 + (q & 1) * 2;
            const int value = static_cast<int>((refWord >> (8u * q)) & 255u);
            const int ref = value >= 128 ? value - 256 : value;
            expect(ref == e.refs[list][block], "direct quadrant ref");
        }
        for (int block = 0; block < 16; ++block) {
            const MV actual = unpackMv(getWord(f.motion, base + 3u + list * 16u + block));
            expect(actual.x == e.mvs[list][block].x && actual.y == e.mvs[list][block].y,
                   "direct 4x4 MV");
        }
    }
}

void runCase(byteexact::Gpu& gpu, const char* spv, Fixture f, std::uint32_t mb,
             const Expected& expected) {
    std::vector<std::vector<std::uint32_t>> buffers{f.motion, f.aux};
    gpu.run(spv, buffers, {W, H, REFS}, 1);
    f.motion = std::move(buffers[0]);
    f.aux = std::move(buffers[1]);
    checkResult(f, mb, expected);
}

void temporalCase(byteexact::Gpu& gpu, const char* spv) {
    auto f = makeFixture(false);
    setMb(f.motion, 1, 4, constantMb(4, 16, 0, {4, -3}, 0, {0, 0}));
    runCase(gpu, spv, std::move(f), 4, constantExpected(0, {2, -1}, 0, {-2, 2}));

    f = makeFixture(false);
    setMb(f.motion, 1, 4, constantMb(4, 16, 0, {4, -3}, 0, {0, 0}));
    const auto packedOffset = 16 + MB + 34 + 2;
    f.aux[packedOffset] = static_cast<std::uint32_t>(-2);
    Expected unavailable;
    unavailable.available = false;
    runCase(gpu, spv, std::move(f), 4, unavailable);
}

void spatialCases(byteexact::Gpu& gpu, const char* spv) {
    auto f = makeFixture(true);
    setNeighbours(f, false);
    runCase(gpu, spv, std::move(f), 4, constantExpected(0, {10, 12}, 1, {3, 4}));

    f = makeFixture(true);
    setNeighbours(f, true);
    setMb(f.motion, 1, 4, constantMb(4, 16, 0, {1, 1}, 1, {0, 0}));
    runCase(gpu, spv, std::move(f), 4, constantExpected(0, {0, 0}, 1, {12, 12}));

    f = makeFixture(true);
    runCase(gpu, spv, std::move(f), 0, constantExpected(0, {0, 0}, 0, {0, 0}));
}

void temporalPartitionCase(byteexact::Gpu& gpu, const char* spv) {
    auto f = makeFixture(false);
    auto col = constantMb(4, 13, 0, {0, 0}, 0, {0, 0});
    const int sampled[4] = {0, 3, 12, 15};
    for (int q = 0; q < 4; ++q) col.mvs[0][sampled[q]] = {q + 1, q + 2};
    setMb(f.motion, 1, 4, col);
    f.aux[16 + MB + 52] = 256;

    Expected e;
    e.partition = 13;
    const int blocks[4][4] = {{0, 1, 4, 5}, {2, 3, 6, 7},
                              {8, 9, 12, 13}, {10, 11, 14, 15}};
    for (int q = 0; q < 4; ++q) {
        for (int block : blocks[q]) {
            e.refs[0][block] = e.refs[1][block] = 0;
            e.mvs[0][block] = {q + 1, q + 2};
            e.mvs[1][block] = {0, 0};
        }
    }
    runCase(gpu, spv, std::move(f), 4, e);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: b_direct_parity <shader.spv>\n");
        return 2;
    }
    try {
        byteexact::Gpu gpu;
        temporalCase(gpu, argv[1]);
        spatialCases(gpu, argv[1]);
        temporalPartitionCase(gpu, argv[1]);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "b-direct harness error: %s\n", error.what());
        return 2;
    }
    std::printf("b-direct: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
