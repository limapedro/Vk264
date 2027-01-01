"""Regenerate shaders/parity_wave.comp from motion.comp and residual.comp.

The fused parity P wave runs Motion then Residual in one 32-lane workgroup per
macroblock, replacing two pipeline barriers per diagonal wave with one.
"""

from pathlib import Path

HEADER = """// Fused parity P wave (Motion + Residual in one workgroup per macroblock).
// Generated from shaders/motion.comp and shaders/residual.comp by
// harness/gen_parity_wave.py; edit those sources and regenerate.
// Fusing removes one pipeline barrier per diagonal wave (~158 barriers/frame),
// which dominated frame time.  memoryBarrierBuffer()+barrier() between the two
// entry points publishes Motion's matches[] to all 32 lanes of the workgroup.
#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_KHR_shader_subgroup_basic : enable
#extension GL_KHR_shader_subgroup_arithmetic : enable
#include "layout.glsl"
#include "rdcost.glsl"
#include "transform.glsl"
#include "cabac_tables.glsl"
#include "trellis.glsl"
layout(local_size_x=32) in;

#define main motion_main
"""

MID = """
#undef main

#define main residual_main
"""

TAIL = """
#undef main

void main() {
    motion_main();
    memoryBarrierBuffer();
    barrier();
    residual_main();
}
"""


def body(path: Path) -> str:
    lines = path.read_text().splitlines()
    i = 0
    while i < len(lines) and (
        lines[i].startswith("#version")
        or lines[i].startswith("#extension")
        or lines[i].startswith("#include")
        or lines[i].startswith("layout(local_size_x")
        or not lines[i].strip()
    ):
        i += 1
    return "\n".join(lines[i:]).rstrip() + "\n"


def main() -> None:
    root = Path(__file__).resolve().parent.parent / "shaders"
    text = HEADER + body(root / "motion.comp") + MID + body(root / "residual.comp") + TAIL
    (root / "parity_wave.comp").write_text(text)


if __name__ == "__main__":
    main()
