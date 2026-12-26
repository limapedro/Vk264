// Standalone Vulkan/CPU comparison for the constrained P16 pixel producer.
// Usage: rd_pixels_gpu_test <rd_pixels_gpu.spv>
#include "../harness/parity_harness.hpp"
#include "../rd-pixels/rd_pixels.hpp"
#include "../rd-cost/rd_cost.hpp"
#include "../rd-pixels/intra_mb0_fixture.inc"
#include "../rd-pixels/intra_mb1_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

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

void expectEq(std::int64_t actual, std::int64_t expected, const char* label) {
    ++checks;
    if (actual != expected) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s (got %lld expected %lld)\n", label,
                     static_cast<long long>(actual), static_cast<long long>(expected));
    }
}

constexpr int IN_SRC_Y = 16;
constexpr int IN_SRC_U = 272;
constexpr int IN_SRC_V = 336;
constexpr int IN_REF_Y = 400;
constexpr int IN_REF_U = 2704;
constexpr int IN_REF_V = 3728;
constexpr int IN_REF2_Y = 4752;
constexpr int IN_REF2_U = 7056;
constexpr int IN_REF2_V = 8080;
constexpr int IN_WORDS = 9104;
constexpr int REF_BORDER = 8;
constexpr int REF_Y_STRIDE = 48;
constexpr int REF_C_STRIDE = 32;

constexpr int OUT_PRED_Y = 32;
constexpr int OUT_PRED_U = 288;
constexpr int OUT_PRED_V = 352;
constexpr int OUT_RECON_Y = 416;
constexpr int OUT_RECON_U = 672;
constexpr int OUT_RECON_V = 736;
constexpr int OUT_LUMA4 = 800;
constexpr int OUT_CHROMA_DC = 1568;
constexpr int OUT_NNZ = 1584;
constexpr int OUT_WORDS = 1840;
constexpr int OUT_LUMA16_DC = 1840;
constexpr int OUT_INTRA_WORDS = 1856;

rd_pixels::Plane patternPlane(int width, int height, int seed) {
    rd_pixels::Plane plane(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            plane.at(x, y) = static_cast<std::uint8_t>((seed + 17*x + 31*y + 7*x*y) % 256);
    return plane;
}

rd_pixels::P16Input makeFixture() {
    rd_pixels::P16Input input;
    input.source_y = patternPlane(16, 16, 3);
    input.source_u = patternPlane(8, 8, 9);
    input.source_v = patternPlane(8, 8, 17);
    rd_pixels::Reference ref0;
    ref0.y = rd_pixels::make_edge_replicated(patternPlane(32, 32, 11), REF_BORDER);
    ref0.u = rd_pixels::make_edge_replicated(patternPlane(16, 16, 23), REF_BORDER);
    ref0.v = rd_pixels::make_edge_replicated(patternPlane(16, 16, 29), REF_BORDER);
    rd_pixels::Reference ref1;
    ref1.y = rd_pixels::make_edge_replicated(patternPlane(32, 32, 47), REF_BORDER);
    ref1.u = rd_pixels::make_edge_replicated(patternPlane(16, 16, 53), REF_BORDER);
    ref1.v = rd_pixels::make_edge_replicated(patternPlane(16, 16, 59), REF_BORDER);
    input.references = {ref0, ref1};
    input.reference = 1;
    input.mv = {5, -3};
    input.mvp = {1, 1};
    input.qp = 26;
    return input;
}

void setFirstMbNeighbours(rd_pixels::P16Input& input) {
    const int top_bases[] = {
        x264_rd::scan8(0)-8, x264_rd::scan8(16)-8, x264_rd::scan8(32)-8
    };
    for (int base : top_bases)
        for (int j = 0; j < 4; ++j)
            input.initial_nnz[x264_rd::cache_index(base+j)] = 0x80;
    const int left_scans[] = {
        x264_rd::scan8(0)-1, x264_rd::scan8(2)-1,
        x264_rd::scan8(8)-1, x264_rd::scan8(10)-1,
        x264_rd::scan8(16)-1, x264_rd::scan8(18)-1,
        x264_rd::scan8(32)-1, x264_rd::scan8(34)-1
    };
    for (int scan : left_scans)
        input.initial_nnz[x264_rd::cache_index(scan)] = 0x80;
}

void putPlane(std::vector<std::uint32_t>& words, int base, const rd_pixels::Plane& plane,
              int visibleWidth, int visibleHeight, int border, int stride) {
    for (int y = -border; y < visibleHeight + border; ++y) {
        for (int x = -border; x < visibleWidth + border; ++x) {
            words[base + (y+border)*stride + x+border] = plane.at(x, y);
        }
    }
}

std::vector<std::uint32_t> packInput(const rd_pixels::P16Input& input) {
    std::vector<std::uint32_t> words(IN_WORDS, 0);
    words[0] = static_cast<std::uint32_t>(input.qp);
    words[1] = static_cast<std::uint32_t>(input.mv.x);
    words[2] = static_cast<std::uint32_t>(input.mv.y);
    words[3] = static_cast<std::uint32_t>(input.mvp.x);
    words[4] = static_cast<std::uint32_t>(input.mvp.y);
    putPlane(words, IN_SRC_Y, input.source_y, 16, 16, 0, 16);
    putPlane(words, IN_SRC_U, input.source_u, 8, 8, 0, 8);
    putPlane(words, IN_SRC_V, input.source_v, 8, 8, 0, 8);
    for (int r = 0; r < static_cast<int>(input.references.size()); ++r) {
        const auto& ref = input.references[r];
        const int baseY = r == 0 ? IN_REF_Y : IN_REF2_Y;
        const int baseU = r == 0 ? IN_REF_U : IN_REF2_U;
        const int baseV = r == 0 ? IN_REF_V : IN_REF2_V;
        putPlane(words, baseY, ref.y, 32, 32, REF_BORDER, REF_Y_STRIDE);
        putPlane(words, baseU, ref.u, 16, 16, REF_BORDER, REF_C_STRIDE);
        putPlane(words, baseV, ref.v, 16, 16, REF_BORDER, REF_C_STRIDE);
    }
    return words;
}

rd_pixels::Plane outputPlane(const std::vector<std::uint32_t>& words, int base,
                             int width, int height) {
    rd_pixels::Plane plane(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            plane.at(x, y) = static_cast<std::uint8_t>(words[base+y*width+x]);
    return plane;
}

bool planeEqual(const rd_pixels::Plane& a, const rd_pixels::Plane& b) {
    if (a.width != b.width || a.height != b.height) return false;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x)
            if (a.at(x,y) != b.at(x,y)) return false;
    return true;
}

std::uint32_t hashPlane(const rd_pixels::Plane& plane) {
    std::uint32_t hash = 2166136261u;
    for (int y = 0; y < plane.height; ++y)
        for (int x = 0; x < plane.width; ++x)
            hash = (hash ^ plane.at(x,y)) * 16777619u;
    return hash;
}

x264_rd::MbState gpuMbState(const rd_pixels::P16Input& input,
                            const std::vector<std::uint32_t>& out) {
    x264_rd::MbState mb = input.initial_mb ? *input.initial_mb : x264_rd::MbState{};
    mb.slice_type = x264_rd::SLICE_TYPE_P;
    mb.mb_type = x264_rd::P_L0;
    mb.partition = x264_rd::D_16x16;
    mb.fref[0] = static_cast<int>(input.references.size());
    mb.fref[1] = 1;
    for (int block = 0; block < 16; ++block)
        mb.ref[0][x264_rd::cache_index(x264_rd::scan8(block))] = input.reference;
    mb.mvd[0][0][0] = input.mv.x-input.mvp.x;
    mb.mvd[0][0][1] = input.mv.y-input.mvp.y;
    mb.qp = input.qp;
    if (!input.initial_mb) {
        mb.last_qp = input.qp;
        mb.last_dqp = 0;
        mb.cbp_left = -1;
        mb.cbp_top = -1;
    }
    mb.chroma_format = x264_rd::CHROMA_420;
    mb.profile_idc = x264_rd::PROFILE_HIGH;
    mb.transform_8x8 = false;
    mb.pps_transform_8x8_mode = false;
    if (!input.initial_mb) mb.nnz = input.initial_nnz;
    for (int i = 0; i < 51; ++i)
        mb.nnz[x264_rd::cache_index(x264_rd::scan8(i))] =
            static_cast<int>(out[OUT_NNZ+x264_rd::scan8(i)]);
    for (int block = 0; block < 48; ++block)
        for (int i = 0; i < 16; ++i)
            mb.luma4[0][block][i] = static_cast<std::int32_t>(out[OUT_LUMA4+block*16+i]);
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < 8; ++i)
            mb.chroma_dc[channel][i] = static_cast<std::int32_t>(out[OUT_CHROMA_DC+channel*8+i]);
    mb.cbp_luma = static_cast<int>(out[4]);
    mb.cbp_chroma = static_cast<int>(out[5]);
    mb.cbp = static_cast<int>(out[6]);
    return mb;
}

std::vector<std::uint32_t> runGpu(const char* spv, const rd_pixels::P16Input& input) {
    auto inputWords = packInput(input);
    std::vector<std::uint32_t> outputWords(OUT_WORDS, 0);
    // The shader does not execute its CAVLC helper, but provide storage for the
    // binding referenced by transform.glsl so the private ABI is complete.
    std::vector<std::uint32_t> codeWords(1024, 0);
    std::vector<std::vector<std::uint32_t>> buffers;
    buffers.push_back(std::move(inputWords));
    buffers.push_back(std::move(outputWords));
    buffers.push_back(std::move(codeWords));
    std::vector<std::uint32_t> push(16, 0);
    push[0] = static_cast<std::uint32_t>(input.qp);
    push[1] = static_cast<std::uint32_t>(input.mv.x);
    push[2] = static_cast<std::uint32_t>(input.mv.y);
    push[3] = static_cast<std::uint32_t>(input.mvp.x);
    push[4] = static_cast<std::uint32_t>(input.mvp.y);
    push[5] = static_cast<std::uint32_t>(input.reference);
    byteexact::Gpu gpu;
    gpu.run(spv, buffers, push, 1);
    return buffers[1];
}

void compareCase(const char* spv, const rd_pixels::P16Input& input, const char* name) {
    const int failuresBefore = failures;
    const auto cpuCavlc = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cavlc);
    const auto cpuCabac = rd_pixels::produce_p16_rd(input, rd_pixels::EntropyMode::Cabac);
    const auto out = runGpu(spv, input);

    const auto predY = outputPlane(out, OUT_PRED_Y, 16, 16);
    const auto predU = outputPlane(out, OUT_PRED_U, 8, 8);
    const auto predV = outputPlane(out, OUT_PRED_V, 8, 8);
    const auto reconY = outputPlane(out, OUT_RECON_Y, 16, 16);
    const auto reconU = outputPlane(out, OUT_RECON_U, 8, 8);
    const auto reconV = outputPlane(out, OUT_RECON_V, 8, 8);
    if (!planeEqual(predY,cpuCavlc.prediction.y)) {
        std::fprintf(stderr, "%s prediction Y GPU:", name);
        for (int x=0; x<16; ++x) std::fprintf(stderr, " %u", predY.at(x,0));
        std::fprintf(stderr, "\n%s prediction Y CPU:", name);
        for (int x=0; x<16; ++x) std::fprintf(stderr, " %u", cpuCavlc.prediction.y.at(x,0));
        std::fprintf(stderr, "\n");
    }
    if (!planeEqual(predU,cpuCavlc.prediction.u)) {
        std::fprintf(stderr,"%s prediction U GPU:",name);
        for (int x=0;x<8;++x) std::fprintf(stderr," %u",predU.at(x,0));
        std::fprintf(stderr,"\n%s prediction U CPU:",name);
        for (int x=0;x<8;++x) std::fprintf(stderr," %u",cpuCavlc.prediction.u.at(x,0));
        std::fprintf(stderr,"\n");
    }
    expect(planeEqual(predY,cpuCavlc.prediction.y), (std::string(name)+" pred Y").c_str());
    expect(planeEqual(predU,cpuCavlc.prediction.u), (std::string(name)+" pred U").c_str());
    expect(planeEqual(predV,cpuCavlc.prediction.v), (std::string(name)+" pred V").c_str());
    expect(planeEqual(reconY,cpuCavlc.reconstructed_y), (std::string(name)+" recon Y").c_str());
    expect(planeEqual(reconU,cpuCavlc.reconstructed_u), (std::string(name)+" recon U").c_str());
    expect(planeEqual(reconV,cpuCavlc.reconstructed_v), (std::string(name)+" recon V").c_str());

    bool coefficientsEqual = true;
    for (int block = 0; block < 48; ++block)
        for (int i = 0; i < 16; ++i)
            if (static_cast<std::int32_t>(out[OUT_LUMA4+block*16+i]) != cpuCavlc.mb.luma4[0][block][i])
                coefficientsEqual = false;
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < 8; ++i)
            if (static_cast<std::int32_t>(out[OUT_CHROMA_DC+channel*8+i]) != cpuCavlc.mb.chroma_dc[channel][i])
                coefficientsEqual = false;
    expect(coefficientsEqual, (std::string(name)+" coefficients").c_str());

    bool nnzEqual = true;
    for (int i = 0; i < 51; ++i) {
        const int expected = cpuCavlc.mb.nnz[x264_rd::cache_index(x264_rd::scan8(i))];
        if (static_cast<int>(out[OUT_NNZ+x264_rd::scan8(i)]) != expected) nnzEqual = false;
    }
    if (!nnzEqual) {
        std::fprintf(stderr,"%s NNZ GPU:",name);
        for (int i=0;i<51;++i) std::fprintf(stderr," %u",out[OUT_NNZ+x264_rd::scan8(i)]);
        std::fprintf(stderr,"\n%s NNZ CPU:",name);
        for (int i=0;i<51;++i) std::fprintf(stderr," %d",cpuCavlc.mb.nnz[x264_rd::cache_index(x264_rd::scan8(i))]);
        std::fprintf(stderr,"\n");
    }
    if (!planeEqual(reconY,cpuCavlc.reconstructed_y)) {
        std::fprintf(stderr,"%s recon Y GPU:",name);
        for (int x=0;x<16;++x) std::fprintf(stderr," %u",reconY.at(x,0));
        std::fprintf(stderr,"\n%s recon Y CPU:",name);
        for (int x=0;x<16;++x) std::fprintf(stderr," %u",cpuCavlc.reconstructed_y.at(x,0));
        std::fprintf(stderr,"\n");
    }
    expect(nnzEqual, (std::string(name)+" NNZ").c_str());
    expectEq(out[4], cpuCavlc.cbp_luma, name);
    expectEq(out[5], cpuCavlc.cbp_chroma, name);
    expectEq(out[6], cpuCavlc.mb.cbp, name);
    expectEq(out[7], cpuCavlc.chroma_qp, name);
    expectEq(out[8], cpuCavlc.lambda2, name);
    expectEq(out[10], cpuCavlc.ssd_luma, name);
    expectEq(out[11], cpuCavlc.ssd_chroma_u, name);
    expectEq(out[12], cpuCavlc.ssd_chroma_v, name);
    expectEq(out[13], cpuCavlc.ssd, name);
    expectEq(out[14], cpuCavlc.luma_decimated ? 1 : 0, name);
    expectEq(out[15], cpuCavlc.chroma_dc_only ? 1 : 0, name);
    expectEq(out[16], cpuCavlc.chroma_early_terminated ? 1 : 0, name);

    // Recreate the entropy inputs from GPU output rather than trusting the CPU
    // producer's state, then compare both writers and the RD rounding layer.
    x264_rd::MbState gpuMb = gpuMbState(input, out);
    auto gpuCavlcMb = gpuMb;
    const auto gpuCavlc = x264_rd::macroblock_size_cavlc(gpuCavlcMb, false);
    expectEq(gpuCavlc.bits, cpuCavlc.cavlc.bits, name);
    x264_rd::CabacState initialCabac;
    if (input.initial_cabac)
        initialCabac = *input.initial_cabac;
    else
        initialCabac.init_context(x264_rd::SLICE_TYPE_P, input.qp, 0, false);
    auto gpuCabacMb = gpuMb;
    const auto gpuCabac = x264_rd::macroblock_size_cabac(gpuCabacMb, initialCabac);
    expectEq(gpuCabac.f8_bits_encoded, cpuCabac.cabac.f8_bits_encoded, name);

    auto gpuRdCavlcMb = gpuMb;
    const auto gpuRdCavlc = x264_rd::rd_cost_mb_from_ssd(
        gpuRdCavlcMb, x264_rd::CabacState{}, cpuCavlc.lambda2,
        static_cast<std::int64_t>(out[13]), false);
    expectEq(gpuRdCavlc.cost, cpuCavlc.rd.cost, name);
    auto gpuRdCabacMb = gpuMb;
    x264_rd::CabacState rdCabac = initialCabac;
    const auto gpuRdCabac = x264_rd::rd_cost_mb_from_ssd(
        gpuRdCabacMb, rdCabac, cpuCabac.lambda2,
        static_cast<std::int64_t>(out[13]), true);
    expectEq(gpuRdCabac.cost, cpuCabac.rd.cost, name);

    if (failures != failuresBefore) {
        std::fprintf(stderr, "case %s: pred hashes %08x/%08x/%08x recon %08x/%08x/%08x\n",
                     name, hashPlane(predY), hashPlane(predU), hashPlane(predV),
                     hashPlane(reconY), hashPlane(reconU), hashPlane(reconV));
    }
}

template <std::size_t N>
rd_pixels::Plane intraPlane(const std::uint8_t (&data)[N], int width, int height) {
    rd_pixels::Plane plane(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            plane.at(x,y) = data[y*width+x];
    return plane;
}

rd_pixels::IntraInput makeIntraFixture(rd_pixels::IntraType type) {
    rd_pixels::IntraInput input;
    input.source_y = intraPlane(kMb0SourceY,16,16);
    input.source_u = intraPlane(kMb0SourceU,8,8);
    input.source_v = intraPlane(kMb0SourceV,8,8);
    input.prediction_y = rd_pixels::Plane(16,16,0,128);
    input.prediction_u = rd_pixels::Plane(8,8,0,128);
    input.prediction_v = rd_pixels::Plane(8,8,0,128);
    input.type = type;
    input.qp = 19;
    input.intra16x16_pred_mode = 6;
    input.chroma_pred_mode = 6;
    if (type == rd_pixels::IntraType::I4x4) {
        const int bx[16] = {0,1,0,1,2,3,2,3,0,1,0,1,2,3,2,3};
        const int by[16] = {0,0,1,1,0,0,1,1,2,2,3,3,2,2,3,3};
        for (int block=0; block<16; ++block) {
            input.intra4x4_pred[block] = kMb0I4Predicted[block];
            input.intra4x4_mode[block] = kMb0I4Actual[block];
            for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
                input.prediction_y.at(bx[block]*4+x,by[block]*4+y) =
                    static_cast<std::uint8_t>(kMb0I4Prediction[block][y*4+x]);
        }
    }
    return input;
}

rd_pixels::IntraInput makeSyntheticIntra(rd_pixels::IntraType type, int qp) {
    rd_pixels::IntraInput input;
    input.source_y = patternPlane(16,16,3+qp);
    input.source_u = patternPlane(8,8,9+qp);
    input.source_v = patternPlane(8,8,17+qp);
    input.prediction_y = patternPlane(16,16,47+qp);
    input.prediction_u = patternPlane(8,8,61+qp);
    input.prediction_v = patternPlane(8,8,73+qp);
    input.type = type;
    input.qp = qp;
    input.intra16x16_pred_mode = qp % 7;
    input.chroma_pred_mode = (qp+3) % 7;
    for (int block=0; block<16; ++block) {
        input.intra4x4_pred[block] = (block+qp) % 9;
        input.intra4x4_mode[block] = (2*block+qp) % 9;
    }
    return input;
}

rd_pixels::IntraInput makeAcOnlyIntra() {
    auto input = makeSyntheticIntra(rd_pixels::IntraType::I16x16,19);
    input.prediction_y = rd_pixels::Plane(16,16,0,128);
    input.source_y = rd_pixels::Plane(16,16,0,128);
    for (int y=0; y<16; ++y) for (int x=0; x<16; ++x)
        input.source_y.at(x,y) = static_cast<std::uint8_t>(128+(((x+y)&1)?1:-1));
    input.prediction_u = rd_pixels::Plane(8,8,0,128);
    input.prediction_v = rd_pixels::Plane(8,8,0,128);
    input.source_u = rd_pixels::Plane(8,8,0,128);
    input.source_v = rd_pixels::Plane(8,8,0,128);
    return input;
}

void putIntraPrediction(std::vector<std::uint32_t>& words, int base,
                        const rd_pixels::Plane& plane, int width, int height, int stride) {
    const auto padded = rd_pixels::make_edge_replicated(plane,REF_BORDER);
    putPlane(words,base,padded,width,height,REF_BORDER,stride);
}

std::vector<std::uint32_t> packIntraInput(const rd_pixels::IntraInput& input) {
    std::vector<std::uint32_t> words(IN_WORDS,0);
    words[0] = static_cast<std::uint32_t>(input.qp);
    putPlane(words,IN_SRC_Y,input.source_y,16,16,0,16);
    putPlane(words,IN_SRC_U,input.source_u,8,8,0,8);
    putPlane(words,IN_SRC_V,input.source_v,8,8,0,8);
    putIntraPrediction(words,IN_REF_Y,input.prediction_y,16,16,REF_Y_STRIDE);
    putIntraPrediction(words,IN_REF_U,input.prediction_u,8,8,REF_C_STRIDE);
    putIntraPrediction(words,IN_REF_V,input.prediction_v,8,8,REF_C_STRIDE);
    return words;
}

std::vector<std::uint32_t> runGpuIntra(const char* spv, const rd_pixels::IntraInput& input) {
    auto inputWords = packIntraInput(input);
    std::vector<std::uint32_t> outputWords(OUT_INTRA_WORDS,0);
    std::vector<std::uint32_t> codeWords(1024,0);
    std::vector<std::vector<std::uint32_t>> buffers;
    buffers.push_back(std::move(inputWords));
    buffers.push_back(std::move(outputWords));
    buffers.push_back(std::move(codeWords));
    std::vector<std::uint32_t> push(16,0);
    push[0] = static_cast<std::uint32_t>(input.qp);
    push[6] = input.type == rd_pixels::IntraType::I16x16 ? 1u : 2u;
    byteexact::Gpu gpu;
    gpu.run(spv,buffers,push,1);
    return buffers[1];
}

struct IntraRdCosts {
    int cavlc = 0;
    int cabac = 0;
};

IntraRdCosts compareIntraCase(const char* spv, const rd_pixels::IntraInput& input, const char* name) {
    const auto cpuCavlc = rd_pixels::produce_intra_rd(input,rd_pixels::EntropyMode::Cavlc);
    const auto cpuCabac = rd_pixels::produce_intra_rd(input,rd_pixels::EntropyMode::Cabac);
    const auto out = runGpuIntra(spv,input);
    const auto predY = outputPlane(out,OUT_PRED_Y,16,16);
    const auto predU = outputPlane(out,OUT_PRED_U,8,8);
    const auto predV = outputPlane(out,OUT_PRED_V,8,8);
    const auto reconY = outputPlane(out,OUT_RECON_Y,16,16);
    const auto reconU = outputPlane(out,OUT_RECON_U,8,8);
    const auto reconV = outputPlane(out,OUT_RECON_V,8,8);
    expect(planeEqual(predY,cpuCavlc.prediction.y),(std::string(name)+" prediction Y").c_str());
    expect(planeEqual(predU,cpuCavlc.prediction.u),(std::string(name)+" prediction U").c_str());
    expect(planeEqual(predV,cpuCavlc.prediction.v),(std::string(name)+" prediction V").c_str());
    expect(planeEqual(reconY,cpuCavlc.reconstructed_y),(std::string(name)+" recon Y").c_str());
    expect(planeEqual(reconU,cpuCavlc.reconstructed_u),(std::string(name)+" recon U").c_str());
    expect(planeEqual(reconV,cpuCavlc.reconstructed_v),(std::string(name)+" recon V").c_str());

    bool coefficientsEqual = true;
    for (int block=0; block<48; ++block)
        for (int i=0; i<16; ++i)
            if (static_cast<std::int32_t>(out[OUT_LUMA4+block*16+i]) != cpuCavlc.mb.luma4[0][block][i])
                coefficientsEqual = false;
    for (int channel=0; channel<2; ++channel)
        for (int i=0; i<8; ++i)
            if (static_cast<std::int32_t>(out[OUT_CHROMA_DC+channel*8+i]) != cpuCavlc.mb.chroma_dc[channel][i])
                coefficientsEqual = false;
    if (input.type == rd_pixels::IntraType::I16x16)
        for (int i=0; i<16; ++i)
            if (static_cast<std::int32_t>(out[OUT_LUMA16_DC+i]) != cpuCavlc.mb.luma16_dc[0][i])
                coefficientsEqual = false;
    expect(coefficientsEqual,(std::string(name)+" coefficients").c_str());

    bool nnzEqual = true;
    for (int i=0; i<51; ++i) {
        const int expected = cpuCavlc.mb.nnz[x264_rd::cache_index(x264_rd::scan8(i))];
        if (static_cast<int>(out[OUT_NNZ+x264_rd::scan8(i)]) != expected) nnzEqual = false;
    }
    expect(nnzEqual,(std::string(name)+" NNZ").c_str());
    expectEq(out[0],input.type == rd_pixels::IntraType::I16x16 ? 0x49313644 : 0x49344400,
             (std::string(name)+" intra task magic").c_str());
    expectEq(out[4],cpuCavlc.cbp_luma,(std::string(name)+" CBP luma").c_str());
    expectEq(out[5],cpuCavlc.cbp_chroma,(std::string(name)+" CBP chroma").c_str());
    expectEq(out[6],cpuCavlc.mb.cbp,(std::string(name)+" packed CBP").c_str());
    expectEq(out[7],cpuCavlc.chroma_qp,(std::string(name)+" chroma QP").c_str());
    expectEq(out[8],cpuCavlc.lambda2,(std::string(name)+" lambda2").c_str());
    expectEq(out[10],cpuCavlc.ssd_luma,(std::string(name)+" SSD luma").c_str());
    expectEq(out[11],cpuCavlc.ssd_chroma_u,(std::string(name)+" SSD U").c_str());
    expectEq(out[12],cpuCavlc.ssd_chroma_v,(std::string(name)+" SSD V").c_str());
    expectEq(out[13],cpuCavlc.ssd,(std::string(name)+" SSD total").c_str());
    expectEq(out[14],cpuCavlc.luma_decimated ? 1 : 0,(std::string(name)+" luma decimation").c_str());
    expectEq(out[15],cpuCavlc.chroma_dc_only ? 1 : 0,(std::string(name)+" chroma DC-only").c_str());
    expectEq(out[16],0,(std::string(name)+" no inter early termination").c_str());

    // Start with the validated surrounding intra state, then replace every
    // current-MB entropy input with the GPU-produced values.
    x264_rd::MbState gpuMb = cpuCavlc.mb;
    for (int i=0; i<51; ++i)
        gpuMb.nnz[x264_rd::cache_index(x264_rd::scan8(i))] =
            static_cast<int>(out[OUT_NNZ+x264_rd::scan8(i)]);
    for (int block=0; block<48; ++block)
        for (int i=0; i<16; ++i)
            gpuMb.luma4[0][block][i] = static_cast<std::int32_t>(out[OUT_LUMA4+block*16+i]);
    for (int channel=0; channel<2; ++channel)
        for (int i=0; i<8; ++i)
            gpuMb.chroma_dc[channel][i] = static_cast<std::int32_t>(out[OUT_CHROMA_DC+channel*8+i]);
    for (int i=0; i<16; ++i)
        gpuMb.luma16_dc[0][i] = static_cast<std::int32_t>(out[OUT_LUMA16_DC+i]);
    gpuMb.cbp_luma = static_cast<int>(out[4]);
    gpuMb.cbp_chroma = static_cast<int>(out[5]);
    gpuMb.cbp = static_cast<int>(out[6]);

    auto gpuCavlcMb = gpuMb;
    const auto gpuCavlc = x264_rd::macroblock_size_cavlc(gpuCavlcMb,true);
    expectEq(gpuCavlc.bits,cpuCavlc.cavlc.bits,(std::string(name)+" CAVLC bits").c_str());
    x264_rd::CabacState initialCabac;
    if (input.initial_cabac) initialCabac = *input.initial_cabac;
    else initialCabac.init_context(x264_rd::SLICE_TYPE_I,input.qp,0,false);
    auto gpuCabacMb = gpuMb;
    const auto gpuCabac = x264_rd::macroblock_size_cabac(gpuCabacMb,initialCabac);
    expectEq(gpuCabac.f8_bits_encoded,cpuCabac.cabac.f8_bits_encoded,(std::string(name)+" CABAC f8").c_str());

    auto gpuRdCavlcMb = gpuMb;
    const auto gpuRdCavlc = x264_rd::rd_cost_mb_from_ssd(
        gpuRdCavlcMb,x264_rd::CabacState{},cpuCavlc.lambda2,
        static_cast<std::int64_t>(out[13]),false);
    expectEq(gpuRdCavlc.cost,cpuCavlc.rd.cost,(std::string(name)+" CAVLC RD").c_str());
    auto gpuRdCabacMb = gpuMb;
    auto rdCabac = initialCabac;
    const auto gpuRdCabac = x264_rd::rd_cost_mb_from_ssd(
        gpuRdCabacMb,rdCabac,cpuCabac.lambda2,
        static_cast<std::int64_t>(out[13]),true);
    expectEq(gpuRdCabac.cost,cpuCabac.rd.cost,(std::string(name)+" CABAC RD").c_str());
    expect(runGpuIntra(spv,input) == out,(std::string(name)+" deterministic repeat").c_str());
    return {gpuRdCavlc.cost,gpuRdCabac.cost};
}

void checkIntraDecision(const char* spv, const IntraRdCosts& i16, const IntraRdCosts& i4,
                        int expectedType = 0, int onlyMode = -1) {
    constexpr std::uint32_t costMax = 0x10000000u;
    for (int mode=0; mode<2; ++mode) {
        if (onlyMode >= 0 && mode != onlyMode) continue;
        const int rd16 = mode == 0 ? i16.cavlc : i16.cabac;
        const int rd4 = mode == 0 ? i4.cavlc : i4.cabac;
        std::vector<std::uint32_t> input(12,0);
        input[0] = 19;       // canonical MB0 QP
        input[1] = 7;        // subme=7 => i_mbrd=1
        input[2] = 0;        // no AVC-Intra/psy flags in this replay
        input[3] = 0;        // completed I16 SATD candidate
        input[4] = 0;        // completed I4 SATD candidate
        input[5] = costMax;  // I8 is outside this two-candidate oracle
        input[6] = static_cast<std::uint32_t>(rd16);
        input[7] = static_cast<std::uint32_t>(rd4);
        input[8] = costMax;
        input[9] = costMax;  // IDR intra_rd uses COST_MAX threshold
        input[10] = 1;
        std::vector<std::uint32_t> output(8,0xdeadbeefu);
        std::vector<std::vector<std::uint32_t>> buffers;
        buffers.push_back(std::move(input));
        buffers.push_back(std::move(output));
        const std::vector<std::uint32_t> push{2,1,12,8};
        byteexact::Gpu gpu;
        gpu.run(spv,buffers,push,1);
        const auto& result = buffers[1];
        const char* label = mode == 0 ? "CAVLC" : "CABAC";
        expectEq(result[0],rd16,(std::string(label)+" decision RD16").c_str());
        expectEq(result[1],rd4,(std::string(label)+" decision RD4").c_str());
        expectEq(result[2],costMax,(std::string(label)+" decision RD8 gate").c_str());
        expectEq(result[3],expectedType,(std::string(label)+" decision selected type").c_str());
        expectEq(result[4],expectedType == 0 ? rd4 : rd16,(std::string(label)+" decision cost").c_str());
        expectEq(result[7],1,(std::string(label)+" decision MBRD").c_str());
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        std::fprintf(stderr, "usage: %s <rd_pixels_gpu.spv> [analyse.spv]\n", argv[0]);
        return 2;
    }
    try {
        rd_pixels::P16Input pattern = makeFixture();
        setFirstMbNeighbours(pattern);
        compareCase(argv[1], pattern, "pattern-first-mb");

        rd_pixels::P16Input history = makeFixture();
        setFirstMbNeighbours(history);
        x264_rd::MbState initial;
        initial.nnz = history.initial_nnz;
        initial.cbp_left = 1573;
        initial.cbp_top = -1;
        initial.last_qp = history.qp - 1;
        initial.last_dqp = 1;
        initial.prev_mb_type = x264_rd::P_L0;
        initial.prev_cbp = 1573;
        const int left = x264_rd::scan8(0) - 1;
        const int top = x264_rd::scan8(0) - 8;
        initial.ref[0][x264_rd::cache_index(left)] = 0;
        initial.ref[0][x264_rd::cache_index(top)] = 1;
        initial.mvd_cache[0][2*x264_rd::cache_index(left)] = 12;
        initial.mvd_cache[0][2*x264_rd::cache_index(left) + 1] = 4;
        history.initial_mb = initial;
        x264_rd::CabacState historyCabac;
        historyCabac.init_context(x264_rd::SLICE_TYPE_P, history.qp + 1, 1, false);
        history.initial_cabac = historyCabac;
        compareCase(argv[1], history, "history-two-ref");

        rd_pixels::P16Input firstReference = makeFixture();
        firstReference.reference = 0;
        compareCase(argv[1], firstReference, "first-reference");

        rd_pixels::P16Input zero = makeFixture();
        const auto prediction = rd_pixels::motion_compensate_p16(zero);
        zero.source_y = prediction.y;
        zero.source_u = prediction.u;
        zero.source_v = prediction.v;
        compareCase(argv[1], zero, "zero-residual");

        rd_pixels::P16Input high = makeFixture();
        high.qp = 51;
        compareCase(argv[1], high, "qp51-decimation");

        rd_pixels::P16Input negative = makeFixture();
        negative.references.resize(1);
        negative.reference = 0;
        negative.mv = {-12,4};
        negative.mvp = {0,0};
        negative.qp = 22;
        compareCase(argv[1], negative, "negative-quarter-pel");

        rd_pixels::P16Input aligned = makeFixture();
        aligned.references.resize(1);
        aligned.reference = 0;
        aligned.mv = {4,0};
        aligned.mvp = {0,0};
        compareCase(argv[1], aligned, "aligned-full-pel");

        rd_pixels::P16Input half = makeFixture();
        half.references.resize(1);
        half.reference = 0;
        half.mv = {2,0};
        half.mvp = {0,0};
        compareCase(argv[1], half, "half-pel");

        const auto mb0I16 = compareIntraCase(argv[1],makeIntraFixture(rd_pixels::IntraType::I16x16),"mb0-i16");
        const auto mb0I4 = compareIntraCase(argv[1],makeIntraFixture(rd_pixels::IntraType::I4x4),"mb0-i4");
        if (argc == 3) checkIntraDecision(argv[2],mb0I16,mb0I4);
        const auto mb1CavlcI16 = compareIntraCase(argv[1], intra_mb1_fixture::make_input(
            intra_mb1_fixture::make_cavlc(), rd_pixels::IntraType::I16x16), "mb1-cavlc-i16");
        const auto mb1CavlcI4 = compareIntraCase(argv[1], intra_mb1_fixture::make_input(
            intra_mb1_fixture::make_cavlc(), rd_pixels::IntraType::I4x4), "mb1-cavlc-i4");
        const auto mb1CabacI16 = compareIntraCase(argv[1], intra_mb1_fixture::make_input(
            intra_mb1_fixture::make_cabac(), rd_pixels::IntraType::I16x16), "mb1-cabac-i16");
        const auto mb1CabacI4 = compareIntraCase(argv[1], intra_mb1_fixture::make_input(
            intra_mb1_fixture::make_cabac(), rd_pixels::IntraType::I4x4), "mb1-cabac-i4");
        if (argc == 3) {
            checkIntraDecision(argv[2], mb1CavlcI16, mb1CavlcI4, 2, 0);
            checkIntraDecision(argv[2], mb1CabacI16, mb1CabacI4, 0, 1);
        }
        compareIntraCase(argv[1],makeAcOnlyIntra(),"ac-only-i16");
        compareIntraCase(argv[1],makeSyntheticIntra(rd_pixels::IntraType::I16x16,0),"synthetic-i16-qp0");
        compareIntraCase(argv[1],makeSyntheticIntra(rd_pixels::IntraType::I16x16,51),"synthetic-i16-qp51");
        compareIntraCase(argv[1],makeSyntheticIntra(rd_pixels::IntraType::I4x4,26),"synthetic-i4-qp26");
        compareIntraCase(argv[1],makeSyntheticIntra(rd_pixels::IntraType::I4x4,51),"synthetic-i4-qp51");

        const auto repeatA = runGpu(argv[1], pattern);
        const auto repeatB = runGpu(argv[1], pattern);
        expect(repeatA == repeatB, "deterministic repeated GPU dispatch");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "rd_pixels_gpu fatal: %s\n", error.what());
        return 2;
    }
    if (failures) {
        std::printf("rd_pixels_gpu: FAIL checks=%d failures=%d\n", checks, failures);
        return 1;
    }
    std::printf("rd_pixels_gpu: PASS checks=%d failures=0 cases=19 plus repeat\n", checks);
    return 0;
}
