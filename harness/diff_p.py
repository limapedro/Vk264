#!/usr/bin/env python3
"""Diff Vk264 vs x264 P-slice CAVLC syntax (parity mode, ultrafast target).

Usage: python harness/diff_p.py <dir> <vk.h264> <x.h264> [max_show]
Vk264 P frames may use multiple row slices; all type-1 NALs are merged by
absolute MB index. x264 uses one slice.
"""
import sys
sys.path.insert(0, str(__file__.rsplit("\\", 1)[0] if "\\" in __file__ else __file__.rsplit("/", 1)[0]))
import cavlc_parse as C
from pathlib import Path

def _first_mb(pay):
    p = C.SliceParser(pay, 45, 80)
    return p.br.ue()

def merge_p(path, mbw=45, mbh=80):
    pays = []
    idx = 0
    while True:
        try:
            pays.append(C.get_slice_nal(path, nal_type=1, idx=idx))
        except ValueError:
            break
        idx += 1
    firsts = [_first_mb(p) for p in pays]
    recs = [None] * (mbw * mbh)
    for k, pay in enumerate(pays):
        first = firsts[k]
        end = firsts[k + 1] if k + 1 < len(firsts) else mbw * mbh
        hdr, r = C.parse_p_slice(pay, mbw, mbh, mb_end=end)
        if r and "error" in r[-1]:
            r = r[:-1]
        for i, rec in enumerate(r):
            if first + i < len(recs):
                recs[first + i] = rec
    return recs

if __name__ == "__main__":
    d = Path(sys.argv[1]); vk = d / sys.argv[2]; x = d / sys.argv[3]
    show = int(sys.argv[4]) if len(sys.argv) > 4 else 8
    rv = merge_p(vk); rx = merge_p(x)
    print("records vk:", len(rv), "x:", len(rx))
    from collections import Counter
    print("vk types:", Counter(r.get("type") if r else None for r in rv))
    print("x  types:", Counter(r.get("type") if r else None for r in rx))
    nd = 0
    for i, (a, b) in enumerate(zip(rv, rx)):
        if a != b:
            nd += 1
            if nd <= show:
                print(f"MB {i} (x={i%45},y={i//45}) vk {a.get('type') if a else None} mvd={a.get('mvd') if a else None} cbpL={a.get('cbp_luma') if a else None} cbpC={a.get('cbp_chroma') if a else None} pred={a.get('pred_mode') if a else None} cpm={a.get('chroma_mode') if a else None} qd={a.get('qp_delta') if a else None}")
                print(f"         x  {b.get('type') if b else None} mvd={b.get('mvd') if b else None} cbpL={b.get('cbp_luma') if b else None} cbpC={b.get('cbp_chroma') if b else None} pred={b.get('pred_mode') if b else None} cpm={b.get('chroma_mode') if b else None} qd={b.get('qp_delta') if b else None}")
    print("total differing MBs:", nd, "of", min(len(rv), len(rx)))
