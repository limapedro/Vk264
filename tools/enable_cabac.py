"""Temporarily enable the experimental native CABAC path for differential testing."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def rep(path, old, new):
    p = ROOT / path
    s = p.read_text(encoding="utf-8")
    if old not in s:
        raise SystemExit(f"missing pattern in {path}: {old[:60]!r}")
    p.write_text(s.replace(old, new, 1), encoding="utf-8")


rep("shaders/layout.glsl",
    "bool bEnabled() { return (pc.aq & (1u << 19u)) != 0u; }",
    "bool bEnabled() { return (pc.aq & (1u << 19u)) != 0u; }\nbool cabacMode() { return (pc.aq & (1u << 20u)) != 0u; }")
rep("shaders/bitstream.glsl",
    "ue(0u); ue(0u); bits(0u, 2); // PPS and SPS IDs, CAVLC, no bottom field order",
    "ue(0u); ue(0u); bits(cabacMode() ? 1u : 0u, 1); bits(0u, 1);")
rep("shaders/bitstream.glsl", "    se(frameQp() - 26);",
    "    if (cabacMode() && !intra) ue(0u);\n    se(frameQp() - 26);")
rep("shaders/parallel_entropy.glsl",
    "        rawEmit(0u, 2);\n    }\n    rawSe(frameQp() - 26);",
    "        rawEmit(0u, 2);\n    }\n    if (cabacMode() && !intra) rawUe(0u);\n    rawSe(frameQp() - 26);")
rep("shaders/slice_offsets.comp",
    "    rawWordBase = parallelRawBase(slot);\n    rawPos = scratchWords[meta + 2u];",
    "    rawWordBase = parallelRawBase(slot);\n    if (cabacMode()) {\n"
    "        uint total = scratchWords[meta + 3u];\n"
    "        scratchWords[meta + 5u] = 0u;\n"
    "        scratchWords[meta + 6u] = total;\n"
    "        scratchWords[meta + 7u] = (total + parallelChunkBytes - 1u) / parallelChunkBytes;\n"
    "        return;\n    }\n    rawPos = scratchWords[meta + 2u];")
rep("src/gpu.cpp",
    "        dispatch(Entropy, (c.sliceCount + 8) / 8, 1, false);\n        barrier(compute, write, compute, read | write);",
    "        dispatch(Entropy, (c.sliceCount + 8) / 8, 1, false);\n        barrier(compute, write, compute, read | write);\n"
    "        bool cabacEnabled = (c.aq & (1u << 20u)) != 0u;\n"
    "        if (cabacEnabled && parallelSlices) {\n"
    "            dispatchPipeline(cabac, c.sliceCount + 1);\n"
    "            barrier(compute, write, compute, read | write);\n        }")
rep("src/gpu.cpp",
    "            dispatchPipeline(sliceBodies, (mbCount + 63) / 64);\n            barrier(compute, write, compute, read | write);",
    "            if (!cabacEnabled) {\n"
    "                dispatchPipeline(sliceBodies, (mbCount + 63) / 64);\n"
    "                barrier(compute, write, compute, read | write);\n            }")
rep("src/main.cpp",
    '        else if (option == "--bframes") bFrames = number(argv[i + 1], 0, 1, "B frames between anchors");',
    '        else if (option == "--bframes") bFrames = number(argv[i + 1], 0, 1, "B frames between anchors");\n'
    '        else if (option == "--native-cabac" && number(argv[i + 1], 0, 1, "native CABAC flag") != 0u)\n'
    '            config.aq |= 1u << 20;')
rep("shaders/cabac.comp", "#include \"macroblock_syntax.glsl\"",
    "#include \"parallel_entropy.glsl\"\n#include \"macroblock_syntax.glsl\"")
rep("shaders/cabac.comp", "    cabacWriteIndex = 0;\n    cabacInitContexts",
    "    cabacWriteIndex = 0;\n    uint meta = parallelMetaBase(slot);\n    uint rawBase = parallelRawBase(slot);\n"
    "    uint headerBits = scratchWords[meta + 2u];\n    uint byteStart = (headerBits + 7u) / 8u;\n"
    "    for (uint b = headerBits; b < byteStart * 8u; ++b)\n"
    "        scratchWords[rawBase + (b >> 5u)] |= 1u << (31u - (b & 31u));\n    cabacInitContexts")
rep("shaders/cabac.comp", "    cabacFlush(int(pc.frameIndex));\n    slices[slot].x = uint(cabacWriteIndex);",
    "    cabacFlush(int(pc.frameIndex));\n    for (int i = 0; i < cabacWriteIndex; ++i) {\n"
    "        uint dst = rawBase + ((byteStart + uint(i)) >> 2u);\n"
    "        uint shift = 24u - 8u * ((byteStart + uint(i)) & 3u);\n"
    "        scratchWords[dst] |= uint(cabacReadByte(i)) << shift;\n    }\n"
    "    scratchWords[meta + 3u] = byteStart + uint(cabacWriteIndex);\n"
    "    slices[slot].x = scratchWords[meta + 3u];")
rep("shaders/cabac.comp", "        cabacMbHeaderI16(predMode,",
    "        int ctx0 = 3;\n        if (mb % pc.mbWidth != 0u) ++ctx0;\n"
    "        if (mb >= pc.mbWidth) ++ctx0;\n        cabacMbHeaderI16(ctx0, predMode,")
rep("shaders/cabac.comp", "    }\n    cabacFlush(int(pc.frameIndex));",
    "        cabacDecision(60, 0);\n    }\n    cabacFlush(int(pc.frameIndex));")
rep("shaders/cabac.glsl",
    "void cabacMbHeaderI16(int predMode, int cbpLuma, int cbpChroma) {\n    cabacDecision(3, 1);",
    "void cabacMbHeaderI16(int ctx0, int predMode, int cbpLuma, int cbpChroma) {\n    cabacDecision(ctx0, 1);")
print("CABAC enable patch applied")
