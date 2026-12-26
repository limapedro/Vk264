#pragma once

#include "schedule.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

inline constexpr std::uint32_t singleSliceWidth = 64;
inline constexpr std::uint32_t macroblockSlotWords = 768;
inline constexpr std::uint32_t maxFrameDimension = 4096;
inline constexpr std::uint32_t maxFrameMacroblocks = 36864;

struct FrameConfig {
    std::uint32_t width, height, mbWidth, mbHeight;
    std::uint32_t slicesPerRow, sliceCount, slotWords, frameIndex;
    std::uint32_t gop, fps, initialQp, targetBits;
    std::uint32_t motionRadius, subpel, partitions, deblock, sliceRows, satdCandidates;
    std::uint32_t references, levelIdc, referenceStrideWords, previousWords, deblockWave, flatIntra;
    std::uint32_t aq;
    std::uint32_t fpsNumerator, fpsDenominator, videoSignal;
    std::uint32_t idrWave; // diagonal wave index for whole-frame IDR residual
    std::uint32_t smoothAbr; // opt-in smoothed rate controller
    // Offline two-pass planning. plannedQp is QP+1 so that 0 means "not set";
    // twoPass tells scan.comp to skip all feedback rate-control state updates.
    std::uint32_t plannedQp, twoPass;
};

// Decode-order metadata for one picture.  FrameConfig stays at 32 words;
// B-frame fields travel through this side channel and a small BAux SSBO.
struct PictureInfo {
    bool b = false;                 // B or B-reference picture
    bool idr = false;               // scheduler-declared IDR, including later GOP boundaries
    bool disposable = false;        // ordinary B; false for anchors and B-ref
    std::uint32_t frameNum = 0;     // decode-order frame_num (I/P only increment)
    std::uint32_t pocLsb = 0;       // pic_order_cnt_lsb = 2 * display offset in GOP
    std::uint32_t list0Slot = 0;    // previous anchor recon slot
    std::uint32_t list1Slot = 0;    // future anchor recon slot
    std::uint32_t colSlot = 0;      // anchor whose MV map is collocated
    x264_reference::PictureReferenceInfo refInfo; // ordered lists and direct metadata
};

struct EncodedFrame {
    const char* annexB;
    std::uint32_t bytes, qp, olderReferenceBlocks, selectedReferenceDepth, flatIntraBlocks;
    const char* reconstruction;
    std::array<double, 13> gpuMilliseconds;
};

class EncoderGpu {
public:
    EncoderGpu(const FrameConfig& config, bool readRecon, std::filesystem::path shaderDirectory = {}, bool timestamps = false);
    ~EncoderGpu();
    char* input();
    char* input(std::uint32_t frameIndex);
    void beginFrame(std::uint32_t frameIndex);
    EncodedFrame encode(const FrameConfig& config);
    EncodedFrame encode(const FrameConfig& config, const PictureInfo& info);
    std::string deviceName() const;
#ifdef WX_RING
    bool ringEnabled() const;
    unsigned ringDepth() const;
    std::vector<EncodedFrame> drainAll(std::uint32_t frameCount);
#endif

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
