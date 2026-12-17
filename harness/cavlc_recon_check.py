#!/usr/bin/env python3
"""Validate cavlc_parse by reconstructing luma and comparing interiors."""
import sys
import numpy as np
sys.path.insert(0, str(__import__("pathlib").Path(__file__).parent))
import cavlc_parse as C
from pathlib import Path

INV_SCALE = [10,13,16,11,14,18,13,16,20,14,18,23,16,20,25,18,23,29]
def category(idx): return (idx & 1) + ((idx >> 2) & 1)
def dequant(v, qp, idx):
    dmf = INV_SCALE[3*(qp % 6) + category(idx)] * 16
    qbits = qp // 6 - 4
    if qbits >= 0: return v * dmf * (1 << qbits)
    f = 1 << (-qbits - 1)
    return (v * dmf + f) >> (-qbits)
def had4(v):
    a = v[0]+v[3]; b = v[1]+v[2]; c = v[1]-v[2]; d = v[0]-v[3]
    return np.array([a+b, d+c, a-b, d-c])
def inv4(v):
    a = v[0]+v[2]; b = v[0]-v[2]; c = (v[1]>>1) - v[3]; d = v[1] + (v[3]>>1)
    return np.array([a+d, b+c, b-c, a-d])
def inverse_block(rows):
    rows = np.array([inv4(r) for r in rows])
    out = np.zeros((4,4), dtype=int)
    for x in range(4):
        v = inv4(rows[:,x])
        out[:,x] = (v + 32) >> 6
    return out

def reconstruct(records, mbw, mbh, qp0=27):
    W, H = mbw*16, mbh*16
    rec = np.full((H, W), 128, dtype=int)
    qp = qp0
    for mb, r in enumerate(records):
        if r.get('type') != 'I16': continue
        qp += r.get('qp_delta', 0)
        x0, y0 = (mb % mbw)*16, (mb // mbw)*16
        top = [rec[y0-1, x0+i] if y0 > 0 else 128 for i in range(16)]
        left = [rec[y0+i, x0-1] if x0 > 0 else 128 for i in range(16)]
        tl = rec[y0-1, x0-1] if (x0 > 0 and y0 > 0) else 128
        sumT, sumL = sum(top), sum(left)
        if x0 == 0 and y0 == 0: dcval = 128
        elif y0 == 0: dcval = (sumL + 8) >> 4
        elif x0 == 0: dcval = (sumT + 8) >> 4
        else: dcval = (sumT + sumL + 16) >> 5
        h = v = 0
        for i in range(8):
            lx = tl if i == 7 else top[6-i]
            uy = tl if i == 7 else left[6-i]
            h += (i+1) * (top[8+i] - lx)
            v += (i+1) * (left[8+i] - uy)
        sx = (5*h + 32) >> 6; sy = (5*v + 32) >> 6
        start = 16*(left[15]+top[15]) - 7*sx - 7*sy + 16
        pred = np.zeros((16,16), dtype=int)
        mode = r['pred_mode']
        for yy in range(16):
            for xx in range(16):
                if mode == 0: pred[yy,xx] = top[xx] if y0 > 0 else 128
                elif mode == 1: pred[yy,xx] = left[yy] if x0 > 0 else 128
                elif mode == 2: pred[yy,xx] = dcval
                else: pred[yy,xx] = min(255, max(0, (start + xx*sx + yy*sy) >> 5))
        # DC block: dequant + inverse hadamard
        dclev = np.array(r['dc']).reshape(4,4)  # scan order stored; convert scan->raster below
        # parser stored DC in scan order positions (coeffs array indexed by scan pos)
        dcraster = np.zeros((4,4), dtype=int)
        for si, val in enumerate(r['dc']):
            dcraster_flat = C.ZIG[si]
            dcraster[dcraster_flat//4, dcraster_flat%4] = dequant(val, qp, 0)
        tmp = np.array([had4(dcraster[y]) for y in range(4)])
        dcvals = np.zeros((4,4), dtype=int)
        for x in range(4):
            col = had4(tmp[:,x])
            dcvals[:,x] = (col + 2) >> 2
        for by in range(4):
            for bx in range(4):
                block = np.zeros((4,4), dtype=int)
                if r.get('cbp_luma'):
                    ac = r['ac'][by*4+bx]
                    for yy in range(4):
                        for xx in range(4):
                            block[yy,xx] = dequant(ac[yy*4+xx], qp, yy*4+xx)
                block[0,0] = dcvals[by,bx]
                res = inverse_block(block)
                rec[y0+by*4:y0+by*4+4, x0+bx*4:x0+bx*4+4] = np.clip(pred[by*4:by*4+4, bx*4:bx*4+4] + res, 0, 255)
    return rec

if __name__ == "__main__":
    d = Path(sys.argv[1]); tag = sys.argv[2]; reconfile = sys.argv[3]
    try:
        hdr, records = C.parse_slice(C.get_slice_nal(d / tag))
        n = len(records)
    except Exception as e:
        print("parse failed:", e); records = None
    if records is None: sys.exit(1)
    mbw = 45; mbh = 80
    rec = reconstruct(records, mbw, mbh, qp0=30 + hdr['slice_qp_delta'])
    ref = np.frombuffer(Path(reconfile).read_bytes(), dtype=np.uint8)[:720*1280].reshape(1280,720).astype(int)
    # compare block interiors (offset 4..11)
    bad = []
    for mb in range(mbw*mbh):
        x0, y0 = (mb % mbw)*16, (mb // mbw)*16
        a = rec[y0+4:y0+12, x0+4:x0+12]; b = ref[y0+4:y0+12, x0+4:x0+12]
        if not np.array_equal(a, b): bad.append(mb)
    print("interior-mismatch MBs:", len(bad), "first:", [(m % mbw, m // mbw) for m in bad[:10]])
