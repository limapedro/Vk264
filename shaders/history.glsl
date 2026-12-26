#ifndef VK264_HISTORY_GLSL
#define VK264_HISTORY_GLSL

// Per-picture motion history appended to the existing Vectors/Motion SSBO.
// Each MB occupies 36 32-bit words: type/partition, two packed ref8 words,
// 32 packed MV pairs (L0 then L1), and one reserved word.  The enclosing
// MotionMatch array is four words, so historyBase is always entry-aligned.
const uint HISTORY_STRIDE = 36u;

bool historyEnabled() { return bWords[8] != 0u; }
uint historySlot() { return bWords[7]; }

uint historyBase(uint slot, uint mb) {
    const uint mbCount = pc.mbWidth * pc.mbHeight;
    const uint vectorEntries = (10u + pc.references) * mbCount;
    // historyGetWord indexes 32-bit words; the existing vector prefix is
    // counted in MotionMatch entries (four words each).
    return 4u * vectorEntries + (slot * mbCount + mb) * HISTORY_STRIDE;
}

uint directBase(uint mb) {
    const uint mbCount = pc.mbWidth * pc.mbHeight;
    const uint vectorEntries = (10u + pc.references) * mbCount;
    const uint historyWords = (pc.references + 2u) * mbCount * HISTORY_STRIDE;
    return 4u * vectorEntries + historyWords + mb * HISTORY_STRIDE;
}

uint historyGetWord(uint index) {
    const uint entry = index >> 2u;
    const uint part = index & 3u;
    if (part == 0u) return uint(matches[entry].mv.x);
    if (part == 1u) return uint(matches[entry].mv.y);
    if (part == 2u) return matches[entry].cost;
    return matches[entry].mode;
}

void historySetWord(uint index, uint value) {
    const uint entry = index >> 2u;
    const uint part = index & 3u;
    if (part == 0u) matches[entry].mv.x = int(value);
    else if (part == 1u) matches[entry].mv.y = int(value);
    else if (part == 2u) matches[entry].cost = value;
    else matches[entry].mode = value;
}

uint historyPackMv(ivec2 mv) {
    return (uint(mv.x) & 65535u) | ((uint(mv.y) & 65535u) << 16u);
}

ivec2 historyUnpackMv(uint value) {
    const int x = int(value & 65535u);
    const int y = int((value >> 16u) & 65535u);
    return ivec2(x >= 32768 ? x - 65536 : x, y >= 32768 ? y - 65536 : y);
}

int historyMbType(uint slot, uint mb) {
    return int(historyGetWord(historyBase(slot, mb)) & 255u);
}

int historyPartition(uint slot, uint mb) {
    return int((historyGetWord(historyBase(slot, mb)) >> 8u) & 255u);
}

int historyRef(uint slot, uint mb, int list, int quadrant) {
    const uint packed = historyGetWord(historyBase(slot, mb) + 1u + uint(list));
    const int value = int((packed >> (8u * uint(quadrant))) & 255u);
    return value >= 128 ? value - 256 : value;
}

ivec2 historyMv(uint slot, uint mb, int list, int block) {
    const uint index = historyBase(slot, mb) + 3u + uint(list) * 16u + uint(block);
    return historyUnpackMv(historyGetWord(index));
}

// Direct records use the same packed representation but live at directBase,
// not in a picture-history slot.  Refs are quadrant values; MVs are stored per
// 4x4 block and are uniform within each 8x8 quadrant after x264 expansion.
bool directRecordAvailable(uint mb) {
    return historyGetWord(directBase(mb) + 35u) != 0u;
}
int directRecordPartition(uint mb) {
    return int((historyGetWord(directBase(mb)) >> 8u) & 255u);
}
int directRecordRef(uint mb, int list, int quadrant) {
    const uint packed = historyGetWord(directBase(mb) + 1u + uint(list));
    const int value = int((packed >> (8u * uint(quadrant))) & 255u);
    return value >= 128 ? value - 256 : value;
}
ivec2 directRecordMv(uint mb, int list, int block) {
    const uint index = directBase(mb) + 3u + uint(list) * 16u + uint(block);
    return historyUnpackMv(historyGetWord(index));
}
int directQuadrantBlock(int quadrant) {
    return (quadrant >> 1) * 8 + (quadrant & 1) * 2;
}
ivec2 directRecordQuadrantMv(uint mb, int list, int quadrant) {
    return directRecordMv(mb, list, directQuadrantBlock(quadrant));
}

#ifndef VK264_B_DIRECT_STANDALONE
// B-L1 motion is appended after the existing history and direct records.
// Keeping it at the end avoids changing any established Vectors offset.
uint bMotionBase() {
    const uint mbCount = pc.mbWidth * pc.mbHeight;
    const uint vectorEntries = (10u + pc.references) * mbCount;
    const uint historyWords = (pc.references + 2u) * mbCount * HISTORY_STRIDE;
    const uint directWords = mbCount * HISTORY_STRIDE;
    return vectorEntries + (historyWords + directWords) / 4u;
}
uint bMotionIndex(uint mb, uint slot) {
    return bMotionBase() + MATCH_STRIDE * mb + slot;
}

uint bMotionMode(uint mb, int list, uint slot) {
    return list == 0 ? matches[MATCH_STRIDE * mb + slot].mode
                     : matches[bMotionIndex(mb, slot)].mode;
}
bool bList0Enabled(uint mb, uint slot) {
    return (bMotionMode(mb, 0, slot) & bList0Flag) != 0u;
}
bool bList1Enabled(uint mb, uint slot) {
    return (bMotionMode(mb, 1, slot) & bList1Flag) != 0u;
}
int bMotionRef(uint mb, int list, uint slot) {
    const uint mode = bMotionMode(mb, list, slot);
    if ((mode & bMotionNoRef) != 0u) return -1;
    return list == 0 ? int(partitionReferenceIndex(mb, slot))
                     : int((mode >> 1u) & 15u);
}
ivec2 bMotionMv(uint mb, int list, uint slot) {
    return list == 0 ? matches[MATCH_STRIDE * mb + slot].mv
                     : matches[bMotionIndex(mb, slot)].mv;
}
#endif // VK264_B_DIRECT_STANDALONE

#ifndef VK264_HISTORY_READ_ONLY
// Write the final cache representation used by x264_macroblock_cache_save.
// Explicit B L0/L1/BI records use the same per-4x4 representation as direct
// records; legacy B_L0 and all P/I behavior remains unchanged.
void writeMotionHistory(uint mb) {
    if (!historyEnabled()) return;
    const uint slot = historySlot();
    const uint base = historyBase(slot, mb);
    const uint matchBase = MATCH_STRIDE * mb;
    const bool intra = isIntraMb(mb);
    const uint shape = intra ? 0u : partitionShape(mb);
    const bool explicitB = bFrame() && bExplicitMotion(mb);
    int type = 2; // I_16x16
    if (intra) type = isI4x4Mb(mb) ? 0 : 2; // I_4x4 / I_16x16
    else if (bFrame()) {
        if (bIsSkip(mb)) type = 18;       // B_SKIP
        else if (bIsDirect(mb)) type = 7; // B_DIRECT
        else if (explicitB && shape == 1u) type = 17; // B_8x8
        else if (explicitB && shape == 0u) {
            const bool l0 = bList0Enabled(mb, 0u);
            const bool l1 = bList1Enabled(mb, 0u);
            type = l0 && l1 ? 16 : l1 ? 12 : 8; // B_BI_BI / B_L1_L1 / B_L0_L0
        } else if (explicitB) {
            // x264 analyse.c: B_L0_L0 + 3*list_class(partition0)
            //                  + list_class(partition1), with L0/L1/BI = 0/1/2.
            const uint first = shape == 2u ? 5u : 7u;
            const bool l00 = bList0Enabled(mb, first);
            const bool l01 = bList1Enabled(mb, first);
            const bool l10 = bList0Enabled(mb, first + 1u);
            const bool l11 = bList1Enabled(mb, first + 1u);
            const int c0 = l00 && l01 ? 2 : l01 ? 1 : 0;
            const int c1 = l10 && l11 ? 2 : l11 ? 1 : 0;
            type = 8 + 3 * c0 + c1;
        } else type = 8;                   // current B_L0_L0 milestone
    } else if ((matches[matchBase].mode & 0x80000000u) != 0u || bIsSkip(mb)) {
        type = 6; // P_SKIP
    } else if (shape == 1u) {
        type = 5; // P_8x8
    } else {
        type = 4; // P_L0
    }
    const bool directHistory = bFrame() && type == 7 && directRecordAvailable(mb);
    const bool explicitHistory = explicitB && type >= 8 && type <= 17;
    const int partitionType = directHistory ? directRecordPartition(mb) :
                              intra || shape == 0u ? 16 :
                              shape == 1u ? 13 : shape == 2u ? 14 : 15;
    historySetWord(base, uint(type) | (uint(partitionType) << 8u));

    uint refWords[2] = {0u, 0u};
    for (int list = 0; list < 2; ++list) {
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            int ref = -1;
            if (directHistory) {
                ref = directRecordRef(mb, list, quadrant);
            } else if (!intra && (!bFrame() || type == 8 || explicitHistory)) {
                const int bx = (quadrant & 1) * 2;
                const int by = (quadrant >> 1) * 2;
                const uint part = partitionSlot(shape, 0, bx, by);
                if (list == 0) {
                    ref = explicitHistory && !bList0Enabled(mb, part) ? -1
                                                                   : int(partitionReferenceIndex(mb, part));
                } else if (explicitHistory) {
                    ref = bList1Enabled(mb, part) ? bMotionRef(mb, 1, part) : -1;
                }
            }
            refWords[list] |= (uint(ref) & 255u) << (8u * uint(quadrant));
        }
        historySetWord(base + 1u + uint(list), refWords[list]);
    }

    for (int list = 0; list < 2; ++list) {
        for (int block = 0; block < 16; ++block) {
            ivec2 mv = ivec2(0);
            if (directHistory) {
                mv = directRecordMv(mb, list, block);
            } else if (!intra && (!bFrame() || type == 8 || explicitHistory)) {
                const int bx = block & 3;
                const int by = block >> 2;
                const uint part = partitionSlot(shape, 0, bx, by);
                if (list == 0) mv = matches[matchBase + part].mv;
                else if (explicitHistory && bList1Enabled(mb, part)) mv = bMotionMv(mb, 1, part);
            }
            historySetWord(base + 3u + uint(list) * 16u + uint(block), historyPackMv(mv));
        }
    }
    historySetWord(base + 35u, 0u);
}
#endif

#endif
