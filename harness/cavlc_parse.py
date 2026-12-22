#!/usr/bin/env python3
"""CAVLC I-slice parser for vk264-vs-x264 parity diffing (IDR/I16 only).

Parses one CAVLC I-slice NAL per stream and returns per-MB syntax records:
mb_type(pred_mode, cbp), chroma_pred_mode, qp_delta, luma DC coeffs,
luma AC coeffs per 4x4 block (raster, DC slot 0), chroma DC (per plane),
chroma AC coeffs per 4x4 block. Mirrors FFmpeg h264_cavlc.c decode_residual
(level suffix adaptation, total_zeros, run_before) and pred_non_zero_count.
Tables copied from FFmpeg h264_cavlc.c (public spec tables).
"""
import sys
from pathlib import Path

# --- tables (generated from the pinned x264 common/tables.c by gen_cavlc_tables.py) ---
import cavlc_tables as _T
CTX_TABLE_INDEX = [0,0,1,1,2,2,2,2,3,3,3,3,3,3,3,3,3]
ZIG = [0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15]

def _dict_from(entries):
    t = {}
    for sym, (code, ln) in enumerate(entries):
        if ln: t[(ln, code)] = sym
    return t

def _token_dict(ctx):
    t = {}
    c0 = _T.COEFF0[ctx]
    if c0[1]: t[(c0[1], c0[0])] = 0
    for tot in range(16):
        for tr in range(4):
            code, ln = _T.COEFF[ctx][tot][tr]
            if ln: t[(ln, code)] = (tot+1)*4 + tr
    return t

TOKEN_TAB = [_token_dict(c) for c in range(4)]
CDC_TAB = _token_dict(4)
TZ_TAB = [None] + [_dict_from(_T.TOTAL_ZEROS[i]) for i in range(15)]
CDC_TZ_TAB = [None] + [_dict_from(_T.TOTAL_ZEROS_2X2_DC[i]) for i in range(3)]
RUN_TAB = [None] + [_dict_from(_T.RUN_BEFORE_INIT[i]) for i in range(7)]


class BR:
    def __init__(self, data):
        self.d = data; self.pos = 0
    def bit(self):
        b = (self.d[self.pos >> 3] >> (7 - (self.pos & 7))) & 1
        self.pos += 1; return b
    def bits(self, n):
        v = 0
        for _ in range(n): v = (v << 1) | self.bit()
        return v
    def ue(self):
        z = 0
        while self.bit() == 0: z += 1
        return (1 << z) - 1 + self.bits(z)
    def se(self):
        v = self.ue()
        return (v + 1) // 2 if v % 2 else -(v // 2)
    def peek(self, n):
        v = 0
        for i in range(n):
            p = self.pos + i
            v = (v << 1) | ((self.d[p >> 3] >> (7 - (p & 7))) & 1)
        return v
    def skip(self, n):
        self.pos += n
    def level_prefix(self):
        z = 0
        while self.bit() == 0: z += 1
        return z
    def vlc(self, table):
        code = 0
        for ln in range(1, 20):
            code = (code << 1) | self.bit()
            if (ln, code) in table: return table[(ln, code)]
        raise ValueError(f"bad vlc at bit {self.pos}")

def _build_level_tab():
    # FFmpeg init_cavlc_level_tab (h264_cavlc.c), LEVEL_TAB_BITS=8
    def av_log2(x):
        return x.bit_length() - 1 if x > 0 else 0
    tab = []
    for suffix in range(7):
        row = []
        for i in range(256):
            prefix = 8 - av_log2(2 * i)
            if prefix + 1 + suffix <= 8:
                level_code = (prefix << suffix) + (i >> (av_log2(i) - suffix if av_log2(i) >= suffix else 0)) - (1 << suffix)
                mask = -(level_code & 1)
                level_code = (((2 + level_code) >> 1) ^ mask) - mask
                row.append((level_code, prefix + 1 + suffix))
            elif prefix + 1 <= 8:
                row.append((prefix + 100, prefix + 1))
            else:
                row.append((8 + 100, 8))
        tab.append(row)
    return tab
LEVEL_TAB = _build_level_tab()

def _maplvl(code):
    mask = -1 if (code & 1) else 0
    return (((2 + code) >> 1) ^ mask) - mask

class SliceParser:
    def __init__(self, nals_bytes, mbw=45, mbh=80):
        # strip emulation prevention
        data = bytearray(); i = 0
        b = nals_bytes
        while i < len(b):
            if i + 2 < len(b) and b[i] == 0 and b[i+1] == 0 and b[i+2] == 3:
                data += b"\x00\x00"; i += 3
            else:
                data.append(b[i]); i += 1
        self.br = BR(bytes(data))
        self.mbw = mbw; self.mbh = mbh
        self.nnz_luma = [[0]*16 for _ in range(mbw*mbh)]   # raster AC nnz per MB
        self.nnz_chroma = [[0]*8 for _ in range(mbw*mbh)]  # Cb 0..3, Cr 0..3 raster
        self.dc_nnz = [0]*(mbw*mbh)
        self.cdc_nnz = [[0,0] for _ in range(mbw*mbh)]
        self.slice_first = 0  # first MB of current slice (neighbour availability)
        self.modes4 = {}      # mb -> 16 intra4x4 block modes (scan8 order, syntax values)
        self.__init_p_state()

    def nC(self, mb, bx, by, plane=0):
        # plane 0 luma (4x4 grid), 1/2 chroma AC (2x2 grid per plane, blocks 0..3)
        W = self.mbw
        x = mb % W; y = mb // W
        if plane == 0:
            A = self.nnz_luma[mb][by*4+bx-1] if bx > 0 else (self.nnz_luma[mb-1][by*4+3] if x > 0 and mb-1 >= self.slice_first else 64)
            B = self.nnz_luma[mb][(by-1)*4+bx] if by > 0 else (self.nnz_luma[mb-W][12+bx] if y > 0 and mb-W >= self.slice_first else 64)
        else:
            cx, cy = bx, by
            base = self.nnz_chroma[mb]
            off = 4*(plane-1)
            A = base[off+cy*2+cx-1] if cx > 0 else (self.nnz_chroma[mb-1][off+cy*2+1] if x > 0 and mb-1 >= self.slice_first else 64)
            B = base[off+(cy-1)*2+cx] if cy > 0 else (self.nnz_chroma[mb-W][off+2+cx] if y > 0 and mb-W >= self.slice_first else 64)
        s = A + B
        return ((s + 1) >> 1) if s < 64 else s
    def nC_dc(self, mb):
        W = self.mbw; x = mb % W; y = mb // W
        A = self.nnz_luma[mb-1][0*4+3] if x > 0 and mb-1 >= self.slice_first else 64   # cache[scan8[0]-1] = left MB block (3,0)
        B = self.nnz_luma[mb-W][3*4+0] if y > 0 and mb-W >= self.slice_first else 64   # cache[scan8[0]-8] = top MB block (0,3)
        s = A + B
        return ((s + 1) >> 1) if s < 64 else s

    # Final P-picture MV cache.  Each MB stores its selected partition shape
    # and a 4x4 grid of ((mvx, mvy), ref), matching x264's scan8 cache.
    P_SCAN8 = [(0,0),(1,0),(0,1),(1,1),(2,0),(3,0),(2,1),(3,1),
               (0,2),(1,2),(0,3),(1,3),(2,2),(3,2),(2,3),(3,3)]

    def __init_p_state(self):
        self.p_final = {}
        self.work_mb = -1
        self.work_shape = 0
        self.work_grid = []

    @staticmethod
    def _floor4(v):
        return v // 4 if v >= 0 else -((-v + 3) // 4)

    @staticmethod
    def _mod4(v):
        return v - 4 * SliceParser._floor4(v)

    def p_value(self, mb, nx, ny):
        W = self.mbw
        mbx, mby = mb % W, mb // W
        nmbx, nmby = mbx + self._floor4(nx), mby + self._floor4(ny)
        if nmbx < 0 or nmby < 0 or nmbx >= W or nmby >= self.mbh:
            return (0, 0), -2
        nmb = nmbx + nmby * W
        rx, ry = self._mod4(nx), self._mod4(ny)
        if nmb == self.work_mb:
            return self.work_grid[ry * 4 + rx]
        state = self.p_final.get(nmb)
        if state is None:
            return (0, 0), -2
        return state[1][ry * 4 + rx]

    def p_begin_inter(self, mb, shape):
        self.work_mb = mb
        self.work_shape = shape
        # Refs for the selected partition are known from mb_type.  MVs are
        # filled in syntax order; predictors only read already coded blocks.
        self.work_grid = [((0, 0), 0) for _ in range(16)]

    def p_set_partition(self, shape, part, mv):
        if shape == 0:
            x0, y0, w, h = 0, 0, 4, 4
        elif shape == 1:
            x0, y0, w, h = 2 * (part & 1), 2 * (part >> 1), 2, 2
        elif shape == 2:
            x0, y0, w, h = 0, 2 * part, 4, 2
        else:
            x0, y0, w, h = 2 * part, 0, 2, 4
        for y in range(y0, y0 + h):
            for x in range(x0, x0 + w):
                self.work_grid[y * 4 + x] = (mv, 0)

    @staticmethod
    def _p_median(a, b, c):
        return tuple(min(max(a[i], b[i]), max(min(a[i], b[i]), c[i])) for i in (0, 1))

    def _p_predict_values(self, a, ra, b, rb, c, rc, ref, idx, width, kind):
        if kind == 2:  # D_16x8
            if idx == 0 and rb == ref:
                return b
            if idx != 0 and ra == ref:
                return a
        elif kind == 3:  # D_8x16
            if idx == 0 and ra == ref:
                return a
            if idx != 0 and rc == ref:
                return c
        count = int(ra == ref) + int(rb == ref) + int(rc == ref)
        if count > 1:
            return self._p_median(a, b, c)
        if count == 1:
            return a if ra == ref else (b if rb == ref else c)
        if rb == -2 and rc == -2 and ra != -2:
            return a
        return self._p_median(a, b, c)

    def p_predict(self, mb, idx, width, kind):
        x, y = self.P_SCAN8[idx]
        a, ra = self.p_value(mb, x - 1, y)
        b, rb = self.p_value(mb, x, y - 1)
        c, rc = self.p_value(mb, x + width, y - 1)
        if (idx & 3) >= 2 + (width & 1) or rc == -2:
            c, rc = self.p_value(mb, x - 1, y - 1)
        return self._p_predict_values(a, ra, b, rb, c, rc, 0, idx, width, kind)

    def p_finish_skip(self, mb):
        a, ra = self.p_value(mb, -1, 0)
        b, rb = self.p_value(mb, 0, -1)
        if ra == -2 or rb == -2 or (ra == 0 and a == (0, 0)) or (rb == 0 and b == (0, 0)):
            mv = (0, 0)
        else:
            c, rc = self.p_value(mb, 1, -1)
            if rc == -2:
                c, rc = self.p_value(mb, -1, -1)
            mv = self._p_predict_values(a, ra, b, rb, c, rc, 0, 0, 4, 0)
        self.p_final[mb] = (0, [(mv, 0) for _ in range(16)])

    def p_finish_mb(self, mb, rec):
        if rec.get('type') in ('I16', 'I4x4', 'I8x8'):
            self.p_final[mb] = (0, [((0, 0), -1) for _ in range(16)])
        elif rec.get('type') != 'P_Skip':
            self.p_final[mb] = (self.work_shape, self.work_grid)
            self.work_mb = -1

    def residual(self, mb, kind, bx=0, by=0, plane=0, max_coeff=16, is_dc=False):
        br = self.br
        if max_coeff == 4:
            token = br.vlc(CDC_TAB)
        else:
            if is_dc: nc = self.nC_dc(mb)
            elif kind == 'luma': nc = self.nC(mb, bx, by, 0)
            else: nc = self.nC(mb, bx, by, plane)
            token = br.vlc(TOKEN_TAB[CTX_TABLE_INDEX[nc & 31]])
        total = token >> 2; trailing = token & 3
        if kind == 'luma':
            if is_dc: self.dc_nnz[mb] = total
            else: self.nnz_luma[mb][by*4+bx] = total
        elif kind == 'chroma_dc':
            self.cdc_nnz[mb][plane-1] = total
        else:
            self.nnz_chroma[mb][4*(plane-1)+by*2+bx] = total
        if total == 0: return [0]*max_coeff
        if total > max_coeff: raise ValueError(f"total_coeff {total} > {max_coeff}")
        levels = [0]*total
        i3 = br.peek(3); br.skip(trailing)
        levels[0] = 1 - ((i3 & 4) >> 1)
        if total > 1: levels[1] = 1 - (i3 & 2)
        if total > 2: levels[2] = 1 - ((i3 & 1) << 1)
        if trailing < total:
            suffix = 1 if (total > 10 and trailing < 3) else 0
            bitsi = br.peek(8)
            level_code, nbits = LEVEL_TAB[suffix][bitsi]
            br.skip(nbits)
            if level_code >= 100:
                prefix = level_code - 100
                if prefix == 8: prefix += br.level_prefix()
                if prefix < 14:
                    level_code = (prefix << 1) + br.bits(1) if suffix else prefix
                elif prefix == 14:
                    level_code = (prefix << 1) + br.bits(1) if suffix else prefix + br.bits(4)
                else:
                    level_code = 30
                    if prefix >= 16: level_code += (1 << (prefix - 3)) - 4096
                    level_code += br.bits(prefix - 3)
                if trailing < 3: level_code += 2
                suffix = 2
                levels[trailing] = _maplvl(level_code)
            else:
                if trailing < 3: level_code += -1 if level_code < 0 else 1
                suffix = 1 + (1 if ((level_code + 3) & 0xFFFFFFFF) > 6 else 0)
                levels[trailing] = level_code
            lim = [0,3,6,12,24,48,10**9]
            for i in range(trailing+1, total):
                bitsi = br.peek(8)
                level_code, nbits = LEVEL_TAB[suffix][bitsi]
                br.skip(nbits)
                if level_code >= 100:
                    prefix = level_code - 100
                    if prefix == 8: prefix += br.level_prefix()
                    if prefix < 15:
                        level_code = (prefix << suffix) + br.bits(suffix)
                    else:
                        level_code = 15 << suffix
                        if prefix >= 16: level_code += (1 << (prefix - 3)) - 4096
                        level_code += br.bits(prefix - 3)
                    level_code = _maplvl(level_code)
                levels[i] = level_code
                if ((lim[suffix] + level_code) & 0xFFFFFFFF) > 2 * lim[suffix]: suffix += 1
        if total == max_coeff:
            zeros = 0
        elif max_coeff == 4:
            zeros = br.vlc(CDC_TZ_TAB[total])
        else:
            zeros = br.vlc(TZ_TAB[total])
        # placement in scan order
        coeffs = [0]*max_coeff
        pos = zeros + total - 1
        coeffs[pos] = levels[0]
        zl = zeros
        for i in range(1, total):
            if zl > 0:
                run = br.vlc(RUN_TAB[min(zl, 7)])
                zl -= run; pos -= 1 + run
            else:
                pos -= 1
            coeffs[pos] = levels[i]
        return coeffs

def _parse_mb(p, mb):
    br = p.br
    rec = {}
    mb_type = br.ue()
    rec['mb_type'] = mb_type
    if 1 <= mb_type <= 24:
        rec['type'] = 'I16'
        v = mb_type - 1
        rec['pred_mode'] = v % 4
        rec['cbp_chroma'] = (v // 4) % 3
        rec['cbp_luma'] = 15 if v >= 12 else 0
    elif mb_type == 0:
        rec['type'] = 'I4x4'
    elif mb_type == 1:
        rec['type'] = 'I8x8'
    else:
        rec['type'] = f'other{mb_type}'
        rec['pred_mode'] = -1
    if rec['type'] in ('I4x4', 'I8x8'):
        # Pred-mode signalling (cavlc.c:321-330): per block (scan8 order
        # for I4x4, every 4th for I8x8): 1 bit prev-flag, else 3-bit remap.
        # Predicted mode (macroblock.h): min(fix[A], fix[B]), <0 -> DC.
        W = p.mbw; x = mb % W; y = mb // W
        def fix(t):
            return -1 if t < 0 else (2 if t >= 9 else t)
        def block_mode(nmb, bx, by):
            if nmb < p.slice_first or nmb < 0: return -1
            if nmb == mb: return modes[SCAN8.index((bx, by))]
            modes_nb = p.modes4.get(nmb)
            if modes_nb is None: return 2  # I16 neighbour assumed DC blocks
            return modes_nb[SCAN8.index((bx, by))]
        def pred_mode(bx, by):
            ma = block_mode(mb - 1, 3, by) if bx == 0 and x > 0 else (block_mode(mb, bx - 1, by) if bx > 0 else -1)
            mbv = block_mode(mb - W, bx, 3) if by == 0 and y > 0 else (block_mode(mb, bx, by - 1) if by > 0 else -1)
            m = min(fix(ma), fix(mbv))
            return 2 if m < 0 else m
        def read_mode(bx, by):
            pred = pred_mode(bx, by)
            if br.bit() == 1:
                return pred
            v = br.bits(3)
            return v + 1 if v >= pred else v
        SCAN8 = [(0,0),(1,0),(0,1),(1,1),(2,0),(3,0),(2,1),(3,1),
                 (0,2),(1,2),(0,3),(1,3),(2,2),(3,2),(2,3),(3,3)]
        modes = [2]*16
        if rec['type'] == 'I4x4':
            for sidx, (bx, by) in enumerate(SCAN8):
                modes[sidx] = read_mode(bx, by)
        else:
            for i8 in range(4):
                bx0, by0 = 2*(i8 & 1), 2*(i8 >> 1)
                m8 = read_mode(bx0, by0)
                for sidx, (bx, by) in enumerate(SCAN8):
                    if bx // 2 == bx0 // 2 and by // 2 == by0 // 2:
                        modes[sidx] = m8
        p.modes4[mb] = modes
        rec['block_modes'] = modes
        rec['chroma_mode'] = br.ue()
        # intra CBP golomb (cavlc.c cbp_to_golomb[420][intra])
        TABI = [3,29,30,17,31,18,37,8,32,38,19,9,20,10,11,2,
                16,33,34,21,35,22,39,4,36,40,23,5,24,6,7,1,
                41,42,43,25,44,26,46,12,45,47,27,13,28,14,15,0]
        v = br.ue()
        inv = {vv: ii for ii, vv in enumerate(TABI)}
        if v not in inv: raise ValueError(f"bad intra cbp golomb {v} at MB {mb}")
        idx = inv[v]
        rec['cbp_chroma'] = idx >> 4
        rec['cbp_luma'] = idx & 15
        rec['qp_delta'] = br.se() if (rec['cbp_chroma'] or rec['cbp_luma']) else 0
        ac = [None]*16
        if rec['cbp_luma']:
            for i8x8 in range(4):
                if not (rec['cbp_luma'] >> i8x8) & 1: continue
                for i4x4 in range(4):
                    bx = 2*(i8x8 & 1) + (i4x4 & 1)
                    by = 2*(i8x8 >> 1) + (i4x4 >> 1)
                    c = p.residual(mb, 'luma', bx, by, max_coeff=16)
                    raster = [0]*16
                    for si, val in enumerate(c):
                        raster[ZIG[si]] = val
                    ac[by*4+bx] = raster
        rec['dc'] = []
        rec['ac'] = ac
        cdc = []
        if rec['cbp_chroma']:
            for pl in (1, 2):
                cdc.append(p.residual(mb, 'chroma_dc', plane=pl, max_coeff=4))
        rec['cdc'] = cdc
        cac = []
        if rec['cbp_chroma'] == 2:
            for pl in (1, 2):
                for by in range(2):
                    for bx in range(2):
                        c = p.residual(mb, 'chroma_ac', bx, by, plane=pl, max_coeff=15)
                        raster = [0]*16
                        for si, val in enumerate(c):
                            raster[ZIG[si+1]] = val
                        cac.append(raster)
        rec['cac'] = cac
        return rec
    if rec['type'] == 'I16':
        rec['chroma_mode'] = br.ue()
        rec['qp_delta'] = br.se()
        dc = p.residual(mb, 'luma', is_dc=True, max_coeff=16)
        rec['dc'] = list(dc)
        ac = [None]*16
        if rec['cbp_luma']:
            # CAVLC luma AC stream order is scan8 order (FFmpeg decode_luma_residual
            # i8x8-outer/i4x4-inner), not raster. Map stream idx -> raster (bx,by).
            for idx in range(16):
                i8x8, i4x4 = idx >> 2, idx & 3
                bx = 2*(i8x8 & 1) + (i4x4 & 1)
                by = 2*(i8x8 >> 1) + (i4x4 >> 1)
                c = p.residual(mb, 'luma', bx, by, max_coeff=15)
                raster = [0]*16
                for si, val in enumerate(c):
                    raster[ZIG[si+1]] = val
                ac[by*4+bx] = raster
        rec['ac'] = ac
        cdc = []
        if rec['cbp_chroma']:
            for pl in (1, 2):
                cdc.append(p.residual(mb, 'chroma_dc', plane=pl, max_coeff=4))
        rec['cdc'] = cdc
        cac = []
        if rec['cbp_chroma'] == 2:
            for pl in (1, 2):
                for by in range(2):
                    for bx in range(2):
                        c = p.residual(mb, 'chroma_ac', bx, by, plane=pl, max_coeff=15)
                        raster = [0]*16
                        for si, val in enumerate(c):
                            raster[ZIG[si+1]] = val
                        cac.append(raster)
        rec['cac'] = cac
    return rec

def parse_slice(payload_after_nal_header, mbw=45, mbh=80):
    """payload includes slice header bits starting at first_mb."""
    p = SliceParser(payload_after_nal_header, mbw, mbh)
    br = p.br
    first_mb = br.ue(); slice_type = br.ue(); pps_id = br.ue()
    frame_num = br.bits(4); idr_id = br.ue(); no_out = br.bits(1); ltr = br.bits(1)
    qp_delta_hdr = br.se(); deblock_idc = br.ue()
    if deblock_idc != 1:
        br.se(); br.se()
    hdr = dict(first_mb=first_mb, slice_type=slice_type, frame_num=frame_num,
               idr_pic_id=idr_id, slice_qp_delta=qp_delta_hdr, deblock_idc=deblock_idc)
    records = []
    mb = first_mb
    n = mbw * mbh
    while mb < n:
        rec = {}
        try:
            rec = _parse_mb(p, mb)
        except Exception as e:
            rec['error'] = str(e)
            records.append(rec)
            break
        records.append(rec)
        mb += 1
    return hdr, records

def parse_p_slice(payload_after_nal_header, mbw=45, mbh=80, mb_end=None):
    """CAVLC P slice: skip runs, P_L0 (16x16), I16-in-P. Refs=1, no 8x8.
    Header per spec for our SPS/PPS (poc lsb 4 bits, no override, marking
    2 flags, qp_delta, deblock idc ue + offsets if !=1)."""
    p = SliceParser(payload_after_nal_header, mbw, mbh)
    br = p.br
    first_mb = br.ue(); slice_type = br.ue(); pps_id = br.ue()
    frame_num = br.bits(4)  # poc_type=2 in SPS: no poc_lsb field
    poc_lsb = None
    num_ref_override = br.bits(1)
    if num_ref_override:
        br.ue()  # num_ref_idx_l0_active_minus1 (not expected in parity target)
    reordering = br.bits(1)
    if reordering:
        while True:
            idc = br.ue()
            if idc == 3: break
            br.ue()  # abs_frame_num_minus1 / long_term_pic_num
    adaptive_marking = br.bits(1)
    if adaptive_marking:
        while True:
            op = br.ue()
            if op == 0: break
            br.ue()
    qp_delta_hdr = br.se(); deblock_idc = br.ue()
    if deblock_idc != 1:
        br.se(); br.se()
    p.slice_first = first_mb
    hdr = dict(first_mb=first_mb, slice_type=slice_type, frame_num=frame_num,
               poc_lsb=poc_lsb, slice_qp_delta=qp_delta_hdr, deblock_idc=deblock_idc)
    records = []
    mb = first_mb
    n = mb_end if mb_end is not None else mbw * mbh
    while mb < n:
        try:
            skip_run = br.ue()
        except Exception as e:
            records.append({'error': str(e)}); break
        for _ in range(skip_run):
            if mb >= n: break
            p.p_finish_skip(mb)
            records.append({'type': 'P_Skip', 'mb_type': -1})
            mb += 1
        if mb >= n: break
        rec = {}
        try:
            mb_type = br.ue()
            rec['mb_type'] = mb_type
            if mb_type in (0, 1, 2, 4):
                # One-reference CAVLC P partitions.  mb_type 4 is P_8x8
                # with all ref0 flags implicit; sub-8x8 syntax is not used
                # by the current veryfast target (the 4-bit mask is 0xf).
                shape = {0: 0, 1: 2, 2: 3, 4: 1}[mb_type]
                rec['type'] = {0: 'P_L0', 1: 'P_L0_16x8', 2: 'P_L0_8x16', 4: 'P_8x8'}[mb_type]
                rec['partition'] = {0: '16x16', 1: '16x8', 2: '8x16', 4: '8x8'}[mb_type]
                rec['mvd'] = []
                rec['mv'] = []
                p.p_begin_inter(mb, shape)
                if mb_type == 4:
                    sub = br.bits(4)
                    rec['subpartition'] = sub
                    if sub != 15:
                        raise ValueError(f"unsupported P8x8 subpartition {sub} at MB {mb}")
                    specs = [(4*i, 2, 1, i) for i in range(4)]
                elif mb_type == 1:
                    specs = [(8*i, 4, 2, i) for i in range(2)]
                elif mb_type == 2:
                    specs = [(4*i, 2, 3, i) for i in range(2)]
                else:
                    specs = [(0, 4, 0, 0)]
                for idx, width, kind, part in specs:
                    mvd = (br.se(), br.se())
                    pred = p.p_predict(mb, idx, width, kind)
                    mv = (pred[0] + mvd[0], pred[1] + mvd[1])
                    p.p_set_partition(shape, part, mv)
                    rec['mvd'].append(mvd)
                    rec['mv'].append(mv)
                # CAVLC cbp is a single ue via x264 cbp_to_golomb[420][inter]
                # (encoder/cavlc.c:36), inverted here.
                _cbp_v = br.ue()
                _TAB = [0,2,3,7,4,8,17,13,5,18,9,14,10,15,16,11,
                        1,32,33,36,34,37,44,40,35,45,38,41,39,42,43,19,
                        6,24,25,20,26,21,46,28,27,47,22,29,23,30,31,12]
                _inv = {v: i for i, v in enumerate(_TAB)}
                if _cbp_v not in _inv: raise ValueError(f"bad cbp golomb {_cbp_v} at MB {mb}")
                _idx = _inv[_cbp_v]
                rec['cbp_chroma'] = _idx >> 4
                rec['cbp_luma'] = _idx & 15
            elif 6 <= mb_type <= 29:
                rec['type'] = 'I16'
                v = mb_type - 6
                rec['pred_mode'] = v % 4
                rec['cbp_chroma'] = (v // 4) % 3
                rec['cbp_luma'] = 15 if v >= 12 else 0
                rec['chroma_mode'] = br.ue()
            elif mb_type == 5:
                rec['type'] = 'I4x4'
                rec['pred_mode'] = -1
                # Pred-mode signalling (same as I-slice _parse_mb) +
                # chroma_mode + intra CBP golomb (cavlc_mb_header_i/report).
                W = p.mbw; x = mb % W; y = mb // W
                def fix(t):
                    return -1 if t < 0 else (2 if t >= 9 else t)
                SCAN8 = [(0,0),(1,0),(0,1),(1,1),(2,0),(3,0),(2,1),(3,1),
                         (0,2),(1,2),(0,3),(1,3),(2,2),(3,2),(2,3),(3,3)]
                modes = [2]*16
                def block_mode(nmb, bx, by):
                    if nmb < p.slice_first or nmb < 0: return -1
                    if nmb == mb: return modes[SCAN8.index((bx, by))]
                    modes_nb = p.modes4.get(nmb)
                    if modes_nb is None: return 2
                    return modes_nb[SCAN8.index((bx, by))]
                def pred_mode(bx, by):
                    ma = block_mode(mb - 1, 3, by) if bx == 0 and x > 0 else (block_mode(mb, bx - 1, by) if bx > 0 else -1)
                    mbv = block_mode(mb - W, bx, 3) if by == 0 and y > 0 else (block_mode(mb, bx, by - 1) if by > 0 else -1)
                    m = min(fix(ma), fix(mbv))
                    return 2 if m < 0 else m
                for (bx, by) in SCAN8:
                    pred = pred_mode(bx, by)
                    if br.bit() == 1:
                        modes[SCAN8.index((bx, by))] = pred
                    else:
                        v = br.bits(3)
                        modes[SCAN8.index((bx, by))] = v + 1 if v >= pred else v
                p.modes4[mb] = modes
                rec['block_modes'] = modes
                rec['chroma_mode'] = br.ue()
                TABI = [3,29,30,17,31,18,37,8,32,38,19,9,20,10,11,2,
                        16,33,34,21,35,22,39,4,36,40,23,5,24,6,7,1,
                        41,42,43,25,44,26,46,12,45,47,27,13,28,14,15,0]
                v = br.ue()
                inv = {vv: ii for ii, vv in enumerate(TABI)}
                if v not in inv: raise ValueError(f"bad intra cbp golomb {v} at MB {mb}")
                idx = inv[v]
                rec['cbp_chroma'] = idx >> 4
                rec['cbp_luma'] = idx & 15
            else:
                rec['type'] = f'other{mb_type}'
                raise ValueError(f"unsupported P mb_type {mb_type} at MB {mb}")
            # qp_delta
            if rec['type'] == 'I16':
                rec['qp_delta'] = br.se()
            elif rec['cbp_luma'] or rec['cbp_chroma']:
                rec['qp_delta'] = br.se()
            else:
                rec['qp_delta'] = 0
            if rec['type'] == 'I16':
                dc = p.residual(mb, 'luma', is_dc=True, max_coeff=16)
                rec['dc'] = list(dc)
                ac = [None]*16
                if rec['cbp_luma']:
                    for idx in range(16):
                        i8x8, i4x4 = idx >> 2, idx & 3
                        bx = 2*(i8x8 & 1) + (i4x4 & 1)
                        by = 2*(i8x8 >> 1) + (i4x4 >> 1)
                        c = p.residual(mb, 'luma', bx, by, max_coeff=15)
                        raster = [0]*16
                        for si, val in enumerate(c):
                            raster[ZIG[si+1]] = val
                        ac[by*4+bx] = raster
                rec['ac'] = ac
            else:  # P_L0: no separate DC block (I16-only); AC per coded group
                rec['dc'] = []
                ac = []
                if rec['cbp_luma']:
                    for idx in range(16):
                        i8x8, i4x4 = idx >> 2, idx & 3
                        bx = 2*(i8x8 & 1) + (i4x4 & 1)
                        by = 2*(i8x8 >> 1) + (i4x4 >> 1)
                        present = (rec['cbp_luma'] >> i8x8) & 1
                        if present:
                            # Inter AC blocks carry 16 coeffs (incl. DC slot),
                            # unlike I16 AC which excludes DC (15).
                            c = p.residual(mb, 'luma', bx, by, max_coeff=16)
                            raster = [0]*16
                            for si, val in enumerate(c):
                                raster[ZIG[si]] = val
                            ac.append(((bx, by), raster))
                        else:
                            ac.append(((bx, by), [0]*16))
                    rec['ac'] = ac
            cdc = []
            if rec['cbp_chroma']:
                for pl in (1, 2):
                    cdc.append(p.residual(mb, 'chroma_dc', plane=pl, max_coeff=4))
            rec['cdc'] = cdc
            cac = []
            if rec['cbp_chroma'] == 2:
                for pl in (1, 2):
                    for by in range(2):
                        for bx in range(2):
                            c = p.residual(mb, 'chroma_ac', bx, by, plane=pl, max_coeff=15)
                            raster = [0]*16
                            for si, val in enumerate(c):
                                raster[ZIG[si+1]] = val
                            cac.append(raster)
            rec['cac'] = cac
        except Exception as e:
            rec['error'] = str(e)
            records.append(rec)
            break
        p.p_finish_mb(mb, rec)
        records.append(rec)
        mb += 1
    return hdr, records

def get_slice_nal(path, nal_type=5, idx=0):
    data = Path(path).read_bytes()
    starts = []; i = 0
    while i < len(data) - 2:
        if data[i:i+3] == b"\x00\x00\x01": starts.append(i); i += 3
        else: i += 1
    starts.append(len(data))
    found = 0
    for a, b in zip(starts, starts[1:]):
        s = a + 3
        if s < b and data[s] == 0: s += 1
        if s < b and (data[s] & 31) == nal_type:
            if found == idx:
                return data[s+1:b]
            found += 1
    raise ValueError("slice nal not found")

if __name__ == "__main__":
    d = Path(sys.argv[1])
    hp, xp = sys.argv[2], sys.argv[3]
    hv, rv = parse_slice(get_slice_nal(d / hp))
    hx, rx = parse_slice(get_slice_nal(d / xp))
    print("hdr vk:", hv); print("hdr x :", hx)
    print("records:", len(rv), len(rx))
    ndiff = 0
    for i, (a, b) in enumerate(zip(rv, rx)):
        if a != b:
            ndiff += 1
            if ndiff <= 5:
                print(f"MB {i} (x={i%45},y={i//45}) vk type={a.get('type')} pred={a.get('pred_mode')} cpm={a.get('chroma_mode')} cbpL={a.get('cbp_luma')} cbpC={a.get('cbp_chroma')} qd={a.get('qp_delta')}")
                print(f"         x  type={b.get('type')} pred={b.get('pred_mode')} cpm={b.get('chroma_mode')} cbpL={b.get('cbp_luma')} cbpC={b.get('cbp_chroma')} qd={b.get('qp_delta')}")
                for k in a:
                    if a.get(k) != b.get(k) and k not in ('type','pred_mode','chroma_mode','cbp_luma','cbp_chroma','qp_delta','mb_type'):
                        print(f"         field {k} differs")
    print("total differing MBs:", ndiff)
