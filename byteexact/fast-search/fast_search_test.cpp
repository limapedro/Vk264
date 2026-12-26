#include "fast_search.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using fast_search::CostModel;
using fast_search::Eval;
using fast_search::MeState;
using fast_search::Metric;
using fast_search::MV;
using fast_search::MultiResult;
using fast_search::Phase;
using fast_search::RefInput;
using fast_search::RefResult;
using fast_search::SearchOptions;
using fast_search::Trace;

int g_checks = 0;
int g_failures = 0;

MV V(int x, int y) { return {x, y}; }

void check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

class LambdaModel final : public CostModel {
public:
    using Distortion = std::function<int(int, MV, Metric)>;
    using Motion = std::function<int(int, MV, MV)>;

    explicit LambdaModel(Distortion distortion, Motion motion = {})
        : distortion_(std::move(distortion)), motion_(std::move(motion)) {}

    int distortion(int ref, MV mv, Metric metric) override {
        return distortion_(ref, mv, metric);
    }

    int motionCost(int ref, MV mv, MV mvp) override {
        return motion_ ? motion_(ref, mv, mvp) : 0;
    }

private:
    Distortion distortion_;
    Motion motion_;
};

int countPhase(const Trace& trace, int ref, Phase phase) {
    return static_cast<int>(std::count_if(trace.begin(), trace.end(), [&](const Eval& e) {
        return e.ref == ref && e.phase == phase;
    }));
}

bool hasEval(const Trace& trace, int ref, Phase phase, MV mv, Metric metric) {
    return std::any_of(trace.begin(), trace.end(), [&](const Eval& e) {
        return e.ref == ref && e.phase == phase && e.mv == mv && e.metric == metric;
    });
}

void expectEval(const Trace& trace, std::size_t index, Phase phase, MV mv,
                Metric metric, int direction) {
    CHECK(index < trace.size());
    if (index >= trace.size())
        return;
    const Eval& e = trace[index];
    CHECK(e.phase == phase);
    CHECK(e.mv == mv);
    CHECK(e.metric == metric);
    CHECK(e.direction == direction);
    CHECK(e.ref == 0);
}

void testIterationRowAndFinalRefCost() {
    CHECK(fast_search::kSubme6 == 6);
    CHECK(fast_search::kFinalHpelIterations == 0);
    CHECK(fast_search::kFinalQpelIterations == 0);
    CHECK(fast_search::kInSearchHpelIterations == 2);
    CHECK(fast_search::kInSearchQpelIterations == 2);

    RefInput input;
    input.ref = 1;
    input.refCost = 50;
    input.mvp = V(3, -2);
    LambdaModel model([](int, MV, Metric) { return 1; },
                      [](int, MV, MV) { return 17; });
    MeState state;
    state.mv = V(7, -5);
    state.cost = 1234; // winner cost including refCost
    state.costMv = 99;
    Trace trace;
    MeState result = fast_search::finalRefineQpelP16(input, state, model, &trace);

    CHECK(result.mv == V(7, -5)); // unchanged MV with nonzero refCost
    CHECK(result.cost == 1184);   // 1234 - 50: P16 subtracts i_ref_cost
    CHECK(result.costMv == 17);
    CHECK(trace.empty());
}

void testRefineScheduleAndDirectionGate() {
    using Key = std::tuple<int, int, int, int>;
    std::map<Key, int> values;
    auto key = [](MV mv, Metric metric) {
        return Key(0, mv.x, mv.y, metric == Metric::Sad ? 0 : 1);
    };
    auto set = [&](MV mv, Metric metric, int value) { values[key(mv, metric)] = value; };

    // Two successful half-pel iterations: (0,0)->(0,-2)->(0,-4).
    set(V(0, -2), Metric::Sad, 100);
    set(V(0, 2), Metric::Sad, 500);
    set(V(-2, 0), Metric::Sad, 500);
    set(V(2, 0), Metric::Sad, 500);
    set(V(0, -4), Metric::Sad, 50);
    set(V(0, 0), Metric::Sad, 500);
    set(V(-2, -2), Metric::Sad, 500);
    set(V(2, -2), Metric::Sad, 500);

    // SATD reseed, then a qpel move to (0,-5), then a second qpel
    // iteration whose reverse candidate (0,-4) must be gated out.
    set(V(0, -4), Metric::Satd, 40);
    set(V(0, -5), Metric::Satd, 30);
    set(V(0, -3), Metric::Satd, 400);
    set(V(-1, -4), Metric::Satd, 400);
    set(V(1, -4), Metric::Satd, 400);
    set(V(0, -6), Metric::Satd, 400);
    set(V(-1, -5), Metric::Satd, 400);
    set(V(1, -5), Metric::Satd, 400);

    LambdaModel model([&](int, MV mv, Metric metric) {
        auto it = values.find(key(mv, metric));
        return it == values.end() ? 10000 : it->second;
    });
    RefInput input;
    input.minQpel = V(-100, -100);
    input.maxQpel = V(100, 100);
    MeState initial;
    initial.mv = V(0, 0);
    initial.cost = 10000;
    initial.costMv = 777;
    Trace trace;
    RefResult result = fast_search::refineSubpelP16(input, initial, model, nullptr, &trace);

    CHECK(result.mv == V(0, -5));
    CHECK(result.costExclRef == 30);
    CHECK(result.costInclRef == 30);
    CHECK(result.costMv == 0);
    CHECK(!result.earlyExit);
    CHECK(trace.size() == 16);

    const Phase h = Phase::HalfPel;
    const Phase q = Phase::QuarterPel;
    expectEval(trace, 0, h, V(0, -2), Metric::Sad, 0);
    expectEval(trace, 1, h, V(0, 2), Metric::Sad, 1);
    expectEval(trace, 2, h, V(-2, 0), Metric::Sad, 2);
    expectEval(trace, 3, h, V(2, 0), Metric::Sad, 3);
    expectEval(trace, 4, h, V(0, -4), Metric::Sad, 0);
    expectEval(trace, 5, h, V(0, 0), Metric::Sad, 1);
    expectEval(trace, 6, h, V(-2, -2), Metric::Sad, 2);
    expectEval(trace, 7, h, V(2, -2), Metric::Sad, 3);
    expectEval(trace, 8, Phase::SatdReseed, V(0, -4), Metric::Satd, -1);
    expectEval(trace, 9, q, V(0, -5), Metric::Satd, 0);
    expectEval(trace, 10, q, V(0, -3), Metric::Satd, 1);
    expectEval(trace, 11, q, V(-1, -4), Metric::Satd, 2);
    expectEval(trace, 12, q, V(1, -4), Metric::Satd, 3);
    expectEval(trace, 13, q, V(0, -6), Metric::Satd, 0);
    // index 14 is left, index 15 is right; the reverse (0,-4) is absent.
    expectEval(trace, 14, q, V(-1, -5), Metric::Satd, 2);
    expectEval(trace, 15, q, V(1, -5), Metric::Satd, 3);
    bool reverseQpel = false;
    for (std::size_t i = 9; i < trace.size(); ++i)
        if (trace[i].phase == Phase::QuarterPel && trace[i].mv == V(0, -4))
            reverseQpel = true;
    CHECK(!reverseQpel); // the reseed at index 8 is allowed; qpel reverse is not
    CHECK(countPhase(trace, 0, Phase::HalfPel) == 8);
    CHECK(countPhase(trace, 0, Phase::QuarterPel) == 7);
}

void testThreshold() {
    LambdaModel model([](int, MV mv, Metric metric) {
        if (metric == Metric::Sad)
            return 10000;
        return mv == V(0, 0) ? 1000 : 10000;
    });
    RefInput input;
    input.minQpel = V(-100, -100);
    input.maxQpel = V(100, 100);
    MeState initial;
    initial.mv = V(0, 0);
    initial.cost = 10000;
    initial.costMv = 777;

    {
        int threshold = 800;
        Trace trace;
        RefResult result = fast_search::refineSubpelP16(input, initial, model, &threshold, &trace);
        CHECK(result.earlyExit);
        CHECK(result.costExclRef == 1000);
        CHECK(result.costMv == 777); // early return does not refresh cost_mv
        CHECK(threshold == 800);
        CHECK(trace.size() == 5); // four SAD candidates plus SATD reseed
        CHECK(countPhase(trace, 0, Phase::QuarterPel) == 0);
    }
    {
        int threshold = 1100;
        Trace trace;
        RefResult result = fast_search::refineSubpelP16(input, initial, model, &threshold, &trace);
        CHECK(!result.earlyExit);
        CHECK(result.costExclRef == 1000);
        CHECK(result.costMv == 0);
        CHECK(threshold == 1000); // bcost < threshold tightens it
        CHECK(trace.size() == 9); // no HPEL move, then one qpel diamond
        CHECK(countPhase(trace, 0, Phase::QuarterPel) == 4);
    }
    {
        // (1000*7)>>3 == 875: equality does not early-exit.
        int threshold = 875;
        Trace trace;
        RefResult result = fast_search::refineSubpelP16(input, initial, model, &threshold, &trace);
        CHECK(!result.earlyExit);
        CHECK(threshold == 875);
        CHECK(countPhase(trace, 0, Phase::QuarterPel) == 4);
    }
    {
        int threshold = 874;
        Trace trace;
        RefResult result = fast_search::refineSubpelP16(input, initial, model, &threshold, &trace);
        CHECK(result.earlyExit);
        CHECK(threshold == 874);
        CHECK(countPhase(trace, 0, Phase::QuarterPel) == 0);
    }
}

void checkFullTarget(MV targetFull, Phase expectedPhase) {
    const MV targetQpel = targetFull * 4;
    LambdaModel model([&](int, MV mv, Metric metric) {
        if (mv != targetQpel)
            return 10000;
        return metric == Metric::Sad ? 0 : 100;
    });
    RefInput input;
    input.minFull = V(-4, -4);
    input.maxFull = V(4, 4);
    input.minQpel = V(-16, -16);
    input.maxQpel = V(15, 15);
    Trace trace;
    RefResult result = fast_search::searchRefP16(input, model, nullptr, &trace);
    CHECK(result.mv == targetQpel);
    CHECK(result.costExclRef == 100); // SATD reseed at the selected full-pel MV
    CHECK(result.costMv == 0);
    CHECK(!result.earlyExit);
    CHECK(hasEval(trace, 0, expectedPhase, targetQpel, Metric::Sad));
}

void testFullHexAndPredictors() {
    // (1,2) is found by the initial radius-two HEX ring.
    checkFullTarget(V(1, 2), Phase::FullHex);
    // (1,1) is not in that ring and is found by square refine.
    checkFullTarget(V(1, 1), Phase::SquareRefine);

    // A subpel extra predictor survives the full-pel epilogue when its SAD
    // cost is strictly better than the rounded full-pel search.
    LambdaModel model([](int, MV mv, Metric metric) {
        if (metric == Metric::Sad) {
            if (mv == V(1, 1)) return 0;
            if (mv == V(0, 0)) return 100;
            return 10000;
        }
        return mv == V(1, 1) ? 50 : 10000;
    });
    RefInput input;
    input.predictors = {V(1, 1)};
    input.minFull = V(-4, -4);
    input.maxFull = V(4, 4);
    input.minQpel = V(-16, -16);
    input.maxQpel = V(15, 15);
    Trace trace;
    RefResult result = fast_search::searchRefP16(input, model, nullptr, &trace);
    CHECK(result.mv == V(1, 1));
    CHECK(result.costExclRef == 50);
    CHECK(hasEval(trace, 0, Phase::Predictor, V(1, 1), Metric::Sad));
    CHECK(hasEval(trace, 0, Phase::RoundedPredictor, V(0, 0), Metric::Sad));
}

RefInput constantRef(int ref, int refCost) {
    RefInput input;
    input.ref = ref;
    input.refCost = refCost;
    input.minFull = V(0, 0);
    input.maxFull = V(0, 0);
    input.minQpel = V(-100, -100);
    input.maxQpel = V(100, 100);
    return input;
}

LambdaModel constantModel(int satd0, int satd1) {
    return LambdaModel([=](int ref, MV, Metric metric) {
        if (metric == Metric::Sad)
            return 2000 + ref * 1000;
        return ref == 0 ? satd0 : satd1;
    });
}

void testMultiRefCostsAndThreshold() {
    {
        LambdaModel model = constantModel(1000, 1050);
        std::vector<RefInput> refs{constantRef(0, 100), constantRef(1, 50)};
        SearchOptions options;
        options.earlyTerminate = true;
        Trace trace;
        MultiResult result = fast_search::searchP16(refs, model, options, &trace);
        CHECK(result.refs.size() == 2);
        CHECK(result.refs[0].costExclRef == 1000);
        CHECK(result.refs[0].costInclRef == 1100);
        CHECK(result.refs[1].costExclRef == 1050);
        CHECK(result.refs[1].costInclRef == 1100);
        CHECK(result.bestRef == 0); // exact total tie keeps earliest ref
        CHECK(result.bestCost == 1100);
        CHECK(result.threshold == 1100);
        CHECK(!result.refs[0].earlyExit && !result.refs[1].earlyExit);
        CHECK(countPhase(trace, 0, Phase::QuarterPel) == 4);
        CHECK(countPhase(trace, 1, Phase::QuarterPel) == 4);
    }
    {
        LambdaModel model = constantModel(1000, 1600);
        std::vector<RefInput> refs{constantRef(0, 100), constantRef(1, 50)};
        SearchOptions options;
        options.earlyTerminate = true;
        Trace trace;
        MultiResult result = fast_search::searchP16(refs, model, options, &trace);
        CHECK(result.refs[1].earlyExit);
        CHECK(result.refs[1].costExclRef == 1600);
        CHECK(result.refs[1].costInclRef == 1650);
        CHECK(countPhase(trace, 1, Phase::QuarterPel) == 0);
        CHECK(result.bestRef == 0);
        CHECK(result.bestCost == 1100);
        CHECK(result.threshold == 1100);
    }
    {
        // With early termination disabled the threshold pointer is null,
        // so the high-cost second reference is not cut off.
        LambdaModel model = constantModel(1000, 1600);
        std::vector<RefInput> refs{constantRef(0, 100), constantRef(1, 50)};
        SearchOptions options;
        options.earlyTerminate = false;
        Trace trace;
        MultiResult result = fast_search::searchP16(refs, model, options, &trace);
        CHECK(!result.refs[1].earlyExit);
        CHECK(countPhase(trace, 1, Phase::QuarterPel) == 4);
        CHECK(result.threshold == std::numeric_limits<int>::max());
    }
}

void testSatdSelectionAndRange() {
    RefInput input;
    input.useSatd = false;
    input.minQpel = V(-100, -100);
    input.maxQpel = V(100, 100);
    LambdaModel sadOnly([](int, MV, Metric metric) {
        return metric == Metric::Sad ? 100 : 1;
    });
    MeState initial;
    initial.mv = V(0, 0);
    initial.cost = 10000;
    Trace trace;
    const RefResult refined = fast_search::refineSubpelP16(input, initial, sadOnly, nullptr, &trace);
    CHECK(!trace.empty());
    CHECK(countPhase(trace, 0, Phase::SatdReseed) == 0);
    for (const Eval& eval : trace)
        CHECK(eval.metric == Metric::Sad);
    CHECK(refined.costExclRef >= 100);

    // The optional range argument and SearchOptions must select the same HEX
    // search when used through the single-reference convenience paths.
    LambdaModel target([](int, MV mv, Metric metric) {
        if (mv == V(4, 4)) return metric == Metric::Sad ? 0 : 100;
        return 10000;
    });
    RefInput ranged;
    ranged.minFull = V(-4, -4);
    ranged.maxFull = V(4, 4);
    ranged.minQpel = V(-16, -16);
    ranged.maxQpel = V(15, 15);
    const RefResult direct = fast_search::searchRefP16(ranged, target, nullptr, nullptr, 4);
    SearchOptions options;
    options.meRange = 4;
    options.earlyTerminate = false;
    const MultiResult multi = fast_search::searchP16({ranged}, target, options);
    CHECK(direct.mv == multi.bestMv);
    CHECK(direct.costExclRef == multi.refs[0].costExclRef);
    CHECK(direct.costMv == multi.refs[0].costMv);
}

std::uint32_t hash32(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

int absolute(int x) { return x < 0 ? -x : x; }

void testDeterministicSweep() {
    LambdaModel model([](int ref, MV mv, Metric metric) {
        std::uint32_t h = hash32(static_cast<std::uint32_t>(mv.x) * 0x9e3779b1U +
                                 static_cast<std::uint32_t>(mv.y) * 0x85ebca6bU +
                                 static_cast<std::uint32_t>(ref + 1) * 0xc2b2ae35U +
                                 (metric == Metric::Satd ? 0x27d4eb2fU : 0));
        return 1 + static_cast<int>(h % 4000U) + (metric == Metric::Sad ? 500 : 0) + ref * 17;
    }, [](int ref, MV mv, MV mvp) {
        return absolute(mv.x - mvp.x) + absolute(mv.y - mvp.y) + ref * 3;
    });

    constexpr int kCases = 24;
    for (int caseIndex = 0; caseIndex < kCases; ++caseIndex) {
        std::mt19937 rng(static_cast<std::uint32_t>(0x51A7u + caseIndex * 97));
        const int refCount = caseIndex % 3 + 1;
        std::vector<RefInput> refs;
        for (int r = 0; r < refCount; ++r) {
            RefInput input;
            input.ref = r;
            input.mvp = V(static_cast<int>(rng() % 9) - 4,
                          static_cast<int>(rng() % 9) - 4);
            input.refCost = r * 7 + caseIndex % 3;
            input.minFull = V(-2, -2);
            input.maxFull = V(2, 2);
            input.minQpel = V(-8, -8);
            input.maxQpel = V(7, 7);
            input.predictors = {
                V(static_cast<int>(rng() % 13) - 6,
                  static_cast<int>(rng() % 13) - 6),
                V(static_cast<int>(rng() % 13) - 6,
                  static_cast<int>(rng() % 13) - 6),
            };
            refs.push_back(input);
        }
        SearchOptions options;
        options.meRange = 4 + (caseIndex % 3) * 4;
        options.earlyTerminate = (caseIndex & 1) != 0;
        Trace trace;
        MultiResult result = fast_search::searchP16(refs, model, options, &trace);
        CHECK(result.bestRef >= 0);
        if (result.bestRef < 0)
            continue;

        for (const RefResult& rr : result.refs) {
            const int expectedMotion = model.motionCost(rr.ref, rr.mv, refs[rr.ref].mvp);
            const int expectedCost = model.distortion(rr.ref, rr.mv, Metric::Satd) + expectedMotion;
            CHECK(rr.costExclRef == expectedCost);
            CHECK(rr.costInclRef == rr.costExclRef + refs[rr.ref].refCost);
            if (!rr.earlyExit)
                CHECK(rr.costMv == expectedMotion);
        }

        MeState winner;
        winner.mv = result.bestMv;
        winner.cost = result.bestCost;
        winner.costMv = result.bestCostMv;
        Trace finalTrace;
        MeState final = fast_search::finalRefineQpelP16(
            refs[result.bestRef], winner, model, &finalTrace);
        CHECK(finalTrace.empty());
        CHECK(final.mv == winner.mv);
        CHECK(final.cost == winner.cost - refs[result.bestRef].refCost);
        CHECK(final.costMv == model.motionCost(result.bestRef, winner.mv, refs[result.bestRef].mvp));
    }
}

} // namespace

int main() {
    try {
        testIterationRowAndFinalRefCost();
        testRefineScheduleAndDirectionGate();
        testThreshold();
        testFullHexAndPredictors();
        testMultiRefCostsAndThreshold();
        testSatdSelectionAndRange();
        testDeterministicSweep();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL exception: %s\n", error.what());
        return 2;
    }

    if (g_failures) {
        std::fprintf(stderr, "fast_search_cpu: FAIL checks=%d failures=%d\n",
                     g_checks, g_failures);
        return 1;
    }
    std::printf("fast_search_cpu: PASS checks=%d groups=6 deterministicSweepCases=24\n",
                g_checks);
    return 0;
}
