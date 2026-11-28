"""Add a GPU CABAC bin/state trace buffer for differential debugging."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def rep(path, old, new):
    p = ROOT / path
    s = p.read_text(encoding="utf-8")
    if old not in s:
        print(f"skip (already applied or missing): {path}: {old[:40]!r}")
        return
    p.write_text(s.replace(old, new, 1), encoding="utf-8")


rep("shaders/cabac.glsl",
    "int cabacStateBase = 0, cabacByteBase = 0;",
    "int cabacStateBase = 0, cabacByteBase = 0, cabacDebugBase = 0, cabacDebugCount = 0;\n"
    "layout(std430, binding = 17) buffer CabacDebug { uvec4 cabacDebug[]; };")
rep("shaders/cabac.glsl",
    "void cabacDecision(int ctx, int b) {\n    int state = int(cabacStates[cabacStateBase + ctx]);",
    "void cabacDecision(int ctx, int b) {\n    int state = int(cabacStates[cabacStateBase + ctx]);\n"
    "    if (cabacDebugCount < 256)\n"
    "        cabacDebug[cabacDebugBase + cabacDebugCount++] = uvec4(ctx, b, state, cabacRange);")
rep("shaders/cabac.comp",
    "    cabacWriteIndex = 0;\n    uint meta = parallelMetaBase(slot);",
    "    cabacWriteIndex = 0;\n    cabacDebugBase = 256 * int(slot - 1u);\n    cabacDebugCount = 0;\n    uint meta = parallelMetaBase(slot);")
rep("shaders/cabac.comp",
    "    scratchWords[meta + 3u] = byteStart + uint(cabacWriteIndex);",
    "    scratchWords[meta + 8u] = uint(cabacDebugCount);\n    scratchWords[meta + 3u] = byteStart + uint(cabacWriteIndex);")
rep("src/gpu.cpp", "constexpr std::uint32_t bindings = 17;", "constexpr std::uint32_t bindings = 18;")
rep("src/gpu.cpp", "CabacStates, CabacBytes,\n                    ReadRecon",
    "CabacStates, CabacBytes, CabacDebug,\n                    ReadRecon")
rep("src/gpu.cpp",
    "        createBuffer(CabacBytes, 4ull * 4096u * (c.sliceCount + 1u), storage, deviceMemory);",
    "        createBuffer(CabacBytes, 4ull * 4096u * (c.sliceCount + 1u), storage, deviceMemory);\n"
    "        createBuffer(CabacDebug, 16ull * 256u * (c.sliceCount + 1u), storage, hostMemory);")
rep("src/gpu.cpp", "Bodies, BAux, CabacStates, CabacBytes};",
    "Bodies, BAux, CabacStates, CabacBytes, CabacDebug};")
rep("src/gpu.hpp", "    std::string deviceName() const;",
    "    std::string deviceName() const;\n    const std::uint32_t* cabacDebug(unsigned slice = 1) const;")
print("CABAC debug trace added")
