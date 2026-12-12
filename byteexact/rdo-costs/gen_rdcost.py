#!/usr/bin/env python3
"""Generate shaders/rdcost.glsl verbatim from x264-master tables.

Sources (master tree, repo root / x264-master):
  common/tables.c    x264_lambda_tab, x264_lambda2_tab,
                     x264_chroma_lambda2_offset_tab
  common/bitstream.h x264_ue_size_tab
  encoder/analyse.c  i_mb_b_cost_table, i_mb_b16x8_cost_table,
                     i_sub_mb_b_cost_table, i_sub_mb_p_cost_table

No hand transcription: numbers are parsed out of the C initializers.
Re-run after any master-tree update; output is deterministic.
"""
import re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MASTER = ROOT / "x264-master"
OUT = ROOT / "shaders" / "rdcost.glsl"

def parse_int_array(path, name):
    text = path.read_text()
    m = re.search(name + r"\s*(?:\[[^\]]*\])*\s*=\s*\{(.*?)\};", text, re.S)
    if not m:
        raise SystemExit(f"not found: {name} in {path}")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    body = re.sub(r"//[^\n]*", "", body)
    body = body.replace(",", " ").replace("{", " ").replace("}", " ")
    return [int(x, 0) for x in body.split()]

def parse_float_array(path, name):
    text = path.read_text()
    m = re.search(name + r"\s*(?:\[[^\]]*\])*\s*=\s*\{(.*?)\};", text, re.S)
    if not m:
        raise SystemExit(f"not found: {name} in {path}")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    return body.replace(",", " ").split()

def parse_trellis_lambda2(path):
    # 2D initializer: pad EACH row to 82 (C zero-fill semantics), not the flat list.
    text = path.read_text()
    m = re.search(r"x264_trellis_lambda2_tab\s*(?:\[[^\]]*\])*\s*=\s*\{(.*?)\};", text, re.S)
    rows = re.findall(r"\{(.*?)\}", m.group(1), re.S)
    out = []
    for row in rows:
        body = re.sub(r"//[^\n]*", "", row).replace(",", " ")
        vals = [int(x, 0) for x in body.split()]
        vals += [0] * (82 - len(vals))
        out.extend(vals[:82])
    return out

def fmt_float(name, vals, per=4):
    lines = []
    for i in range(0, len(vals), per):
        chunk = "    " + ", ".join(vals[i:i+per])
        if i + per < len(vals):
            chunk += ","
        lines.append(chunk)
    body = "\n".join(lines)
    return f"const float {name}[{len(vals)}] = float[{len(vals)}](\n{body}\n);\n"

def fmt(name, typ, vals, per=8):
    lines = []
    for i in range(0, len(vals), per):
        chunk = "    " + ", ".join(str(v) for v in vals[i:i+per])
        if i + per < len(vals):
            chunk += ","
        lines.append(chunk)
    body = "\n".join(lines)
    return f"const {typ} {name}[{len(vals)}] = {typ}[{len(vals)}](\n{body}\n);\n"

def main():
    tables_c = MASTER / "common" / "tables.c"
    bs_h = MASTER / "common" / "bitstream.h"
    ana_c = MASTER / "encoder" / "analyse.c"
    lam = parse_int_array(tables_c, "x264_lambda_tab")
    trellis_lam2 = parse_trellis_lambda2(tables_c)
    assert len(trellis_lam2) == 164, len(trellis_lam2)
    log2lut = parse_float_array(tables_c, "x264_log2_lut")
    log2lz = parse_int_array(tables_c, "x264_log2_lz_lut")
    lam2 = parse_int_array(tables_c, "x264_lambda2_tab")
    chro = parse_int_array(tables_c, "x264_chroma_lambda2_offset_tab")
    ue = parse_int_array(bs_h, "x264_ue_size_tab")
    mbb = parse_int_array(ana_c, "i_mb_b_cost_table")
    mbb16 = parse_int_array(ana_c, "i_mb_b16x8_cost_table")
    subb = parse_int_array(ana_c, "i_sub_mb_b_cost_table")
    subp = parse_int_array(ana_c, "i_sub_mb_p_cost_table")
    assert len(lam) == 82 and len(lam2) == 82 and len(chro) == 37
    assert len(log2lut) == 128 and len(log2lz) == 32
    assert len(ue) == 256 and len(mbb) == 19 and len(mbb16) == 17
    assert len(subb) == 13 and len(subp) == 4

    out = []
    out.append("// RD cost tables — generated verbatim from x264-master, do not edit by hand.")
    out.append("// Regenerate: python byteexact/rdo-costs/gen_rdcost.py")
    out.append("// Sources: common/tables.c (lambda/lambda2/chroma-offset),")
    out.append("// common/bitstream.h (ue_size_tab), encoder/analyse.c (mb-type cost tables).")
    out.append(fmt("lambdaTab", "int", lam))
    out.append(fmt("lambda2Tab", "int", lam2))
    out.append(fmt("chromaLambda2OffsetTab", "int", chro))
    out.append(fmt("trellisLambda2Tab", "int", trellis_lam2))
    out.append(fmt("ueSizeTab", "int", ue))
    out.append(fmt("mbBCostTable", "int", mbb))
    out.append(fmt("mbB16x8CostTable", "int", mbb16))
    out.append(fmt("subMbBCostTable", "int", subb))
    out.append(fmt("subMbPCostTable", "int", subp))
    out.append(fmt_float("log2Lut", log2lut))
    out.append(fmt("log2LzLut", "int", log2lz))
    out.append(r'''
int lambdaQp(int qp) { return lambdaTab[clamp(qp, 0, 81)]; }
int lambda2Qp(int qp) { return lambda2Tab[clamp(qp, 0, 81)]; }
// bit cost in RD units: ((bits * lambda2) + 128) >> 8  (rdo.c rd_cost_mb CAVLC form)
int rdBitCost(int qp, int bits) { return (bits * lambda2Qp(qp) + 128) >> 8; }
// master: common/bitstream.h:278-307
int bsSizeUe(int val) { return ueSizeTab[val + 1]; }
int bsSizeUeBig(int val) {
    return val < 255 ? ueSizeTab[val + 1] : ueSizeTab[(val + 1) >> 8] + 16;
}
int bsSizeSe(int val) {
    int tmp = 1 - val * 2;
    if (tmp < 0) tmp = val * 2;
    return tmp < 256 ? ueSizeTab[tmp] : ueSizeTab[tmp >> 8] + 16;
}
int bsSizeTe(int x, int val) { return x == 1 ? 1 : ueSizeTab[val + 1]; }
// master: encoder/analyse.c:186-188 logs[], :155-156 cost_mv (float log2;
// GLSL log2 may differ from C log2f by <1ulp — integer results can differ
// only when lambda*logs sits within that ulp of a .5 boundary; see README).
int costMv(int qp, int mvd) {
    int i = abs(mvd);
    float l = i == 0 ? 0.718f : 2.0f * log2(float(i) + 1.0f) + 1.718f;
    return min(int(float(lambdaQp(qp)) * l + 0.5f), 65535);
}
// master: encoder/analyse.c:160 cost_table->ref[qp][i][j]
int costRef(int qp, int i, int j) {
    return i == 0 ? 0 : min(lambdaQp(qp) * bsSizeTe(i, j), 65535);
}
int costI4x4Mode(int qp, int i) { return 3 * lambdaQp(qp) * int(i != 8); }
// master: common/tables.c:131-166 x264_trellis_lambda2_tab[inter|intra][qp]
int trellisLambda2(int qp, int intra) { return trellisLambda2Tab[(intra != 0 ? 82 : 0) + clamp(qp, 0, 81)]; }
// master: common/base.h:226-230 x264_log2 (LUT integer log2, tables.c:66-90)
float x264Log2(uint x) {
    int lz = 31 - findMSB(x);
    uint idx = (x << uint(lz) >> 24u) & 0x7fu;
    return log2Lut[idx] + float(log2LzLut[lz]);
}
''')
    OUT.write_text("\n".join(out))
    print(f"wrote {OUT}  lambda={len(lam)} lambda2={len(lam2)} chroma={len(chro)} ue={len(ue)}")

if __name__ == "__main__":
    main()
