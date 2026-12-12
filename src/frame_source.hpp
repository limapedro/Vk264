#pragma once

// Bounded-memory random-access reader for raw YUV420 files.
//
// Replaces the former whole-file preload (frameCount * frameBytes held in
// RAM for the entire encode). Frames are read on demand into a small FIFO
// cache: sequential probe passes never re-read, the B-frame encode order
// (I,P,B,P,...) revisits frames within a couple of positions, and the
// two-pass planner only ever needs consecutive frame pairs. A cache of a
// few dozen 1080p frames bounds resident memory regardless of clip length.
//
// Returned pointers stay valid until the frame is evicted; callers must
// finish using a frame before requesting enough newer frames to evict it
// (the encode loops copy pixels into the GPU upload buffer immediately).

#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

class FrameSource {
public:
    FrameSource(const std::filesystem::path& path, std::uint32_t frameBytes,
                std::uint32_t cacheFrames = 16)
        : frameBytes_(frameBytes), cacheFrames_(cacheFrames ? cacheFrames : 1) {
        input_.open(path, std::ios::binary);
        if (!input_) throw std::runtime_error("Could not open input: " + path.string());
    }

    FrameSource(const FrameSource&) = delete;
    FrameSource& operator=(const FrameSource&) = delete;

    const unsigned char* frame(std::uint32_t index) {
        auto it = cache_.find(index);
        if (it != cache_.end()) return it->second.data();
        std::vector<unsigned char> pixels(frameBytes_);
        input_.seekg(static_cast<std::streamoff>(index) * frameBytes_);
        if (!input_.read(reinterpret_cast<char*>(pixels.data()),
                         static_cast<std::streamsize>(pixels.size())))
            throw std::runtime_error("Could not read source frame " +
                                     std::to_string(index));
        auto inserted = cache_.emplace(index, std::move(pixels));
        order_.push_back(index);
        if (cache_.size() > cacheFrames_) {
            cache_.erase(order_.front());
            order_.pop_front();
        }
        return inserted.first->second.data();
    }

    std::uint32_t frameBytes() const { return frameBytes_; }

private:
    std::ifstream input_;
    std::uint32_t frameBytes_;
    std::uint32_t cacheFrames_;
    std::deque<std::uint32_t> order_;
    std::unordered_map<std::uint32_t, std::vector<unsigned char>> cache_;
};
