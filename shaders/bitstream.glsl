uint writeSlot, wordCount, packedWord, packedBytes, accumulator, pendingBits, zeroBytes;
bool overflow;

void flushWord() {
    if (wordCount < pc.slotWords) scratchWords[writeSlot * pc.slotWords + wordCount] = packedWord;
    else overflow = true;
    ++wordCount;
    packedWord = 0u;
    packedBytes = 0u;
}

void byteOut(uint value) {
    packedWord |= (value & 255u) << (8u * packedBytes++);
    if (packedBytes == 4u) flushWord();
}

void rbspByte(uint value) {
    if (zeroBytes == 2u && value <= 3u) {
        byteOut(3u);
        zeroBytes = 0u;
    }
    byteOut(value);
    zeroBytes = value == 0u ? zeroBytes + 1u : 0u;
}

void bits(uint value, int count) {
#ifdef WX_MACROBLOCK_BODY
    while (count > 0) {
        uint take = min(32u - pendingBits, uint(count));
        count -= int(take);
        uint mask = take == 32u ? ~0u : (1u << take) - 1u;
        accumulator |= ((value >> count) & mask) << (32u - pendingBits - take);
        pendingBits += take;
        if (pendingBits == 32u) {
            if (wordCount < mbBodyWords) mbBody[writeSlot * mbBodyWords + wordCount] = accumulator;
            else overflow = true;
            ++wordCount;
            pendingBits = accumulator = 0u;
        }
    }
#else
    while (count > 0) {
        uint take = min(8u - pendingBits, uint(count));
        count -= int(take);
        accumulator = (accumulator << take) | ((value >> count) & ((1u << take) - 1u));
        pendingBits += take;
        if (pendingBits == 8u) {
            rbspByte(accumulator);
            pendingBits = 0u;
            accumulator = 0u;
        }
    }
#endif
}

void ue(uint x) {
    uint value = x + 1u;
    int order = findMSB(value);
    bits(0u, order);
    bits(value, order + 1);
}

void se(int x) { ue(uint(x <= 0 ? -2 * x : 2 * x - 1)); }

void nal(uint header) {
    byteOut(0u); byteOut(0u); byteOut(0u); byteOut(1u); byteOut(header);
    zeroBytes = 0u;
}

// Parity: x264 writes slice NALs with 3-byte start codes (encoder.c
// bs_write24 for slices; SPS/PPS/SEI use 4-byte). Non-parity keeps 4-byte.
void nalSlice(uint header) {
    if (parityMode()) { byteOut(0u); byteOut(0u); }
    else { byteOut(0u); byteOut(0u); byteOut(0u); }
    byteOut(1u); byteOut(header);
    zeroBytes = 0u;
}

void finishRbsp() {
    bits(1u, 1);
    bits(0u, int((8u - pendingBits) & 7u));
}

void prefix(bool intra) {
    nal(0x09u);
    bits(bFrame() ? 2u : (intra ? 0u : 1u), 3);
    finishRbsp();
    if (!intra) return;

    nal(0x67u);
    // Parity profile selection mirrors x264 set.c:116-132 (Vk264 never uses
    // 8x8 transform or non-flat CQM, so High is unreachable in parity mode):
    // Main (77) when CABAC or B-frames are in use, else Baseline (66).
    // Constraint bytes: set0 = (profile == Baseline), set1 = (profile <= Main).
    uint parityProfile = (cabacMode() || bEnabled()) ? 77u : 66u;
    if (!parityMode()) parityProfile = 100u;
    bits(parityProfile, 8);
    bits(parityProfile == 66u ? 192u : (parityProfile == 77u ? 64u : 0u), 8);
    bits(pc.levelIdc, 8);
    ue(0u); // sps id
    if (parityProfile >= 100u) { ue(1u); ue(0u); ue(0u); bits(0u, 2); } // chroma, bitdepths, qpprime, scaling (High only)
    if (bEnabled()) {
        // B pictures require explicit POC type 0 (set.c:173-180).
        ue(uint(log2MaxFrameNum() - 4)); ue(0u); ue(uint(log2MaxPocLsb() - 4));
        ue(numRefFramesSps()); bits(0u, 1);
    } else {
        // Parity + keyint_max==1 (set.c:154-158): refs and buffering go to 0.
        uint refsSps = (parityMode() && pc.gop == 1u) ? 0u : numRefFramesSps();
        ue(uint(log2MaxFrameNum() - 4)); ue(2u); ue(refsSps); bits(0u, 1);
    }
    ue(pc.mbWidth - 1u); ue(pc.mbHeight - 1u);
    bits(1u, 1); bits(1u, 1); // progressive, direct_8x8_inference
    uint right = pc.mbWidth * 16u - pc.width, bottom = pc.mbHeight * 16u - pc.height;
    bits(uint((right | bottom) != 0u), 1);
    if ((right | bottom) != 0u) { ue(0u); ue(right / 2u); ue(0u); ue(bottom / 2u); }
    bits(1u, 1); // VUI present
    bits(0u, 2); // aspect ratio and overscan absent
    // SHADER: master encoder/set.c:194-208. video_signal_type_present_flag
    // is derived from full-range or a non-unspecified colour description;
    // colour_description_present_flag is clear when all three fields are 2.
    // videoSignal == 0 means "not supplied": every field is unspecified (2)
    // and limited range. Nonzero signals pack full_range in bit 0 and the
    // three H.264 colour codes in bytes 1..3.
    uint colorPrimaries = 2u;
    uint colorTransfer = 2u;
    uint colorMatrix = 2u;
    uint fullRange = 0u;
    if (pc.videoSignal != 0u) {
        fullRange = pc.videoSignal & 1u;
        colorPrimaries = (pc.videoSignal >> 8u) & 255u;
        colorTransfer = (pc.videoSignal >> 16u) & 255u;
        colorMatrix = pc.videoSignal >> 24u;
    }
    bool colorDescription = colorPrimaries != 2u || colorTransfer != 2u || colorMatrix != 2u;
    bool signalType = fullRange != 0u || colorDescription;
    bits(uint(signalType), 1);
    if (signalType) {
        bits(5u, 3); bits(fullRange, 1); // unspecified video format, full range flag
        bits(uint(colorDescription), 1);
        if (colorDescription) {
            bits(colorPrimaries, 8);
            bits(colorTransfer, 8);
            bits(colorMatrix, 8);
        }
    }
    bits(0u, 1); // chroma location absent
    bits(1u, 1); bits(pc.fpsDenominator, 32); bits(2u * pc.fpsNumerator, 32); bits(1u, 1); // fixed rate
    if (bEnabled()) {
        bits(0u, 3); bits(1u, 1); // no HRD/pic_struct, bitstream_restriction present
        bits(1u, 1); // motion_vectors_over_pic_boundaries_flag
        ue(0u); ue(0u); ue(pc.levelIdc > 40u ? 16u : 8u); ue(pc.levelIdc > 40u ? 16u : 8u);
        ue(1u); // max_num_reorder_frames = 1
        ue(max(pc.references, 2u));
    } else if (parityMode()) {
        // Parity restriction VUI (set.c:234-242,462-472): mv lengths use
        // x264's default i_mv_range=512: (int)(log2f(512*4-1))+1 = 11.
        // Reorder follows set.c:147 (no B here); buffering = num_ref_frames
        // (0 when keyint_max==1, set.c:154-158).
        bits(0u, 3); bits(1u, 1); // no HRD/pic_struct, bitstream_restriction present
        bits(1u, 1); // motion_vectors_over_pic_boundaries_flag
        ue(0u); ue(0u); ue(11u); ue(11u);
        ue(0u); // max_num_reorder_frames
        ue(pc.gop == 1u ? 0u : numRefFramesSps());
    } else {
        bits(0u, 4); // HRD, pic_struct and bitstream restrictions absent
    }
    finishRbsp();

    nal(0x68u);
    ue(0u); ue(0u); bits(cabacMode() ? 2u : 0u, 2); // PPS/SPS IDs, entropy_coding_mode, no bottom field order
    ue(0u); ue(bEnabled() ? 0u : max(pc.references, 1u) - 1u); ue(0u); bits(0u, 3); // slice groups, ref L0 default = param refs (set.c:488; B-mode keeps 1, B slice signalling predates override support), L1 = 1, no weighting
    se(picInitQp() - 26); se(0); se(parityMode() ? 0 : -2); // pic_init_qp/qs; chroma offset: parity matches x264 --psy-rd 0 (default param 0), else vk264's documented -2 divergence
    bits(1u, 1); bits(0u, 1); bits(0u, 1); // deblock control, constrained intra = 0 (Wave27: RD P-intra predicts from inter neighbours; flat_intra now does too)
    finishRbsp();
}

void sliceHeader(uint first, bool intra, uint activeRefs) {
    bool isB = bFrame();
    nalSlice(isB ? 0x01u : (intra ? 0x65u : 0x41u)); // B is non-reference (nal_ref_idc 0)
    ue(first); ue(isB ? 6u : (intra ? 7u : 5u)); ue(0u);
    bits(bEnabled() ? bFrameNum() : (pc.frameIndex % pc.gop), log2MaxFrameNum());
    if (intra) ue((pc.frameIndex / pc.gop) & 1u);
    if (bEnabled()) bits(bPocLsb(), log2MaxPocLsb()); // POC type 0, after idr_pic_id
    if (intra) {
        bits(0u, 2); // keep prior output, short-term reference
    } else if (isB) {
        bits(1u, 1); // direct_spatial_mv_pred_flag: spatial direct, no colocated DPB need
        bits(0u, 1); // num_ref_idx_active_override_flag (PPS defaults: 1/list)
        bits(0u, 2); // ref_pic_list_modification_flag_l0 / _l1
        // No dec_ref_pic_marking(): nal_ref_idc == 0.
    } else {
        bool ovr = activeRefs != (bEnabled() ? 1u : pc.references);
        bits(uint(ovr), 1);
        if (ovr) ue(activeRefs - 1u);
        bits(0u, 2); // default reference order, sliding-window marking
    }
    if (cabacMode() && !intra) ue(0u); // cabac_init_idc = 0, before slice_qp_delta
    se(frameQp() - picInitQp());
    ue(pc.deblock == 2u ? 0u : (pc.deblock == 1u ? 2u : 1u));
    if (pc.deblock != 0u) { se(0); se(0); }
}

const int zigzag[16] = int[16](0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15);

// CAVLC residual coding (inlined from the former x264-vulkan backend).
void vlc(uint index) {
    uint entry = codes[index];
    if ((entry >> 16) == 0u) overflow = true;
    bits(entry & 65535u, int(entry >> 16));
}

void encodeLevel(int code, int suffix) {
    int prefixLength = code >> suffix;
    if (prefixLength < 14 || (suffix != 0 && prefixLength == 14)) {
        bits(1u, prefixLength + 1);
        bits(uint(code), suffix);
    } else if (suffix == 0 && code < 30) {
        bits(1u, 15);
        bits(uint(code - 14), 4);
    } else {
        uint escape = uint(code - (15 << suffix) - (suffix == 0 ? 15 : 0));
        int tail = 12;
        while (escape >= (1u << tail)) {
            escape -= 1u << tail;
            ++tail;
        }
        bits(1u, tail + 4);
        bits(escape, tail);
    }
}

void writeCavlcResidual(int samples[16], int nc, int count, bool chromaDc) {
    int level[16], gap[16];
    int total = 0, last = -1;
    for (int i = 0; i < count; ++i) {
        int v = samples[i];
        if (v == 0) continue;
        level[total] = v;
        gap[total++] = i - last - 1;
        last = i;
    }

    int trailing = 0;
    for (int i = total - 1; i >= 0 && trailing < 3; --i) {
        if (abs(level[i]) != 1) break;
        ++trailing;
    }
    int table = chromaDc ? 4 : (nc < 2 ? 0 : nc < 4 ? 1 : nc < 8 ? 2 : 3);
    vlc(uint((table * 17 + total) * 4 + trailing));
    if (total == 0) return;

    for (int i = 0; i < trailing; ++i) bits(uint(level[total - 1 - i] < 0), 1);
    int suffix = int(total > 10 && trailing < 3);
    for (int i = trailing; i < total; ++i) {
        int value = level[total - 1 - i];
        int code = 2 * abs(value) - (value > 0 ? 2 : 1);
        if (i == trailing && trailing < 3) code -= 2;
        encodeLevel(code, suffix);
        suffix = max(suffix, 1);
        if (suffix < 6 && abs(value) > (3 << (suffix - 1))) ++suffix;
    }

    int zeros = last + 1 - total;
    if (total != count) {
        int index = chromaDc ? 596 + 4 * total : 340 + 16 * total;
        vlc(uint(index + zeros));
    }
    for (int i = total - 1; i > 0 && zeros != 0; --i) {
        vlc(uint(612 + 15 * min(zeros, 7) + gap[i]));
        zeros -= gap[i];
    }
}

void writeResidual(uint base, int nc, int first, int count, bool chromaDc) {
    int samples[16];
    for (int i = 0; i < count; ++i)
        samples[i] = coefficients[base + uint(chromaDc ? i : zigzag[first + i])];
    writeCavlcResidual(samples, nc, count, chromaDc);
}
