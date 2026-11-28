"""Decode x264's CABAC slice with FFmpeg's exact decoder scaling."""
import re
from pathlib import Path

H = Path(r"E:\__PROJECTS__\Vk264\build\cabac_ref_tables.h").read_text()
CABAC_BITS = 16
MASK = (1 << CABAC_BITS) - 1


def table(name):
    m = re.search(r"static const [\w ]+ " + name + r"\[[^\]]*\](?:\[[^\]]*\])* = \{(.*?)\};", H, re.S)
    return [int(v.strip()) for v in m.group(1).split(",") if v.strip()]


INIT_I = table("x264_cabac_context_init_I")
_c = Path(r"E:\__PROJECTS__\Vk264\build\ffmpeg_cabac.c").read_text()
_m = re.search(r"ff_h264_cabac_tables\)\[[^\]]*\] = \{(.*?)\n\};", _c, re.S)
_fftext = re.sub(r"//[^\n]*", "", _m.group(1))
FF = [int(v.strip()) for v in _fftext.split(",") if v.strip()]
LPS = FF[512:1024]          # ff_h264_lps_range
MLPS = FF[1024 + 128:1024 + 128 + 256]  # (ff_h264_mlps_state + 128)

QP = 30  # PPS init 26 + slice_qp_delta 4
state = []
for j in range(460):
    a, b = INIT_I[2 * j], INIT_I[2 * j + 1]
    s = max(1, min(126, ((a * QP) >> 4) + b))
    state.append((min(s, 127 - s) << 1) | (s >> 6))

data = Path(r"E:\__PROJECTS__\Vk264\build\cabac_flat1.h264").read_bytes()
nals, i = [], 0
while i < len(data) - 3:
    if data[i:i + 4] == b"\x00\x00\x00\x01":
        nals.append(data[i + 4:]); i += 4
    elif data[i:i + 3] == b"\x00\x00\x01":
        nals.append(data[i + 3:]); i += 3
    else:
        i += 1
start = next(n for n in nals if (n[0] & 31) == 5)
print("NAL first bytes", list(start[:12]))
rbsp = bytearray()
z = 0
for b in start[1:]:
    if z >= 2 and b == 3:
        z = 0; continue
    rbsp.append(b)
    z = z + 1 if b == 0 else 0

bitpos = 0


def bits(n):
    global bitpos
    v = 0
    for _ in range(n):
        v = (v << 1) | ((rbsp[bitpos >> 3] >> (7 - (bitpos & 7))) & 1)
        bitpos += 1
    return v


def ue():
    z = 0
    while bits(1) == 0:
        z += 1
    return (1 << z) - 1 + (bits(z) if z else 0)


def se():
    k = ue()
    return (k + 1) // 2 if k & 1 else -(k // 2)


first = ue(); print("pos first_mb", bitpos); stype = ue(); print("pos slice_type", bitpos)
pps = ue(); print("pos pps_id", bitpos); fn = bits(8); print("pos frame_num", bitpos); idr = ue()
print("header:", "first_mb", first, "slice_type", stype, "pps_id", pps,
      "frame_num", fn, "idr_pic_id", idr, "dec_ref", bits(2),
      "qp_delta", se(), "deblock", ue())
while bitpos % 8:
    assert bits(1) == 1
p = bitpos >> 3


class Decoder:
    def __init__(self, extra):
        self.low = (rbsp[p] << 18) | (rbsp[p + 1] << 10) | (extra)
        self.pos = p + (3 if extra else 2)
        self.range = 0x01FE

    def refill(self):
        self.low += (rbsp[self.pos] << 9) + (rbsp[self.pos + 1] << 1)
        self.low -= MASK + 1
        self.pos += 2

    def refill2(self):
        x = self.low ^ (self.low - 1)
        i = 7 - [0, 0, 1, 0, 2, 0, 1, 0, 3][0] if False else 0
        # count trailing zeros of low, minus CABAC_BITS
        v = self.low
        i = 0
        while v and (v & 1) == 0:
            v >>= 1; i += 1
        i -= CABAC_BITS
        x = -(MASK + 1)
        x += (rbsp[self.pos] << 9) + (rbsp[self.pos + 1] << 1)
        self.low += x << i
        self.pos += 2

    def renorm(self):
        shift = 0
        while self.range < 0x100:
            self.range <<= 1
            self.low <<= 1
            shift += 1
        if shift and (self.low & MASK) == 0:
            self.refill2()

    def decision(self, ctx):
        s = state[ctx]
        range_lps = LPS[2 * (self.range & 0xC0) + s]
        self.range -= range_lps
        lps_mask = 1 if ((self.range << (CABAC_BITS + 1)) - self.low) < 0 else 0
        if lps_mask:
            self.low -= self.range << (CABAC_BITS + 1)
            self.range += range_lps - self.range
        s ^= lps_mask
        state[ctx] = MLPS[s]
        self.renorm()
        return s & 1

    def terminal(self):
        self.range -= 2
        if self.low < (self.range << (CABAC_BITS + 1)):
            shift = 0
            while self.range < 0x100:
                self.range <<= 1; self.low <<= 1; shift += 1
            if shift and (self.low & MASK) == 0:
                self.refill2()
            return 0
        return 1

    def bypass(self):
        self.low += self.low
        if (self.low & MASK) == 0:
            self.refill()
        rng = self.range << (CABAC_BITS + 1)
        if self.low < rng:
            return 0
        self.low -= rng
        return 1


def dump(extra):
    global state
    state = []
    for j in range(460):
        a, b = INIT_I[2 * j], INIT_I[2 * j + 1]
        s = max(1, min(126, ((a * QP) >> 4) + b))
        state.append((min(s, 127 - s) << 1) | (s >> 6))
    d = Decoder(extra)
    log = []
    for mb in range(2):
        log.append(("MB", mb))
        ctx0 = 3 + (1 if mb else 0)
        log.append((ctx0, d.decision(ctx0)))
        log.append(("terminal", d.terminal()))
        log.append((6, d.decision(6)))
        log.append((7, d.decision(7)))
        m = (d.decision(9) << 1) | d.decision(10)
        log.append(("pred", m))
        dq = 0
        while d.decision(60):
            dq += 1
        log.append(("qpdelta", dq))
        cbf_ctx = 85 + 2 * (1 if mb < 20 else 0) + (0 if mb % 20 else 1)
        log.append((cbf_ctx, d.decision(cbf_ctx)))
        for k in range(16):
            log.append((105 + k, d.decision(105 + k)))
    return log


for extra in ((1 << 9), (rbsp[p + 2] << 2) + 2):
    print("=== init extra", extra, "===")
    for item in dump(extra)[:40]:
        print(item)
