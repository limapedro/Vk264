"""Decode x264's CABAC slice and print (ctx, bin) pairs for the first MBs."""
import re
from pathlib import Path

H = Path(r"E:\__PROJECTS__\Vk264\build\cabac_ref_tables.h").read_text()


def table(name):
    m = re.search(r"static const [\w ]+ " + name + r"\[[^\]]*\](?:\[[^\]]*\])* = \{(.*?)\};", H, re.S)
    return [int(v.strip()) for v in m.group(1).split(",") if v.strip()]


lps = table("x264_cabac_range_lps")
trans = table("x264_cabac_transition")
renorm = table("x264_cabac_renorm_shift")
init_i = table("x264_cabac_context_init_I")
state = []
for j in range(460):
    a, b = init_i[2 * j], init_i[2 * j + 1]
    s = max(1, min(126, ((a * 23) >> 4) + b))  # x264 flat encode used qP 23
    state.append((min(s, 127 - s) << 1) | (s >> 6))

data = Path(r"E:\__PROJECTS__\Vk264\build\x264_flat.h264").read_bytes()
nals = []
i = 0
while i < len(data) - 3:
    if data[i:i + 4] == b"\x00\x00\x00\x01":
        nals.append(data[i + 4:]); i += 4
    elif data[i:i + 3] == b"\x00\x00\x01":
        nals.append(data[i + 3:]); i += 3
    else:
        i += 1
start = next(n for n in nals if (n[0] & 31) == 5)
print("NAL type", start[0] & 31, "first bytes", list(start[:12]))
rbsp = bytearray()
z = 0
for b in start[1:]:
    if z >= 2 and b == 3:
        z = 0; continue
    rbsp.append(b)
    z = z + 1 if b == 0 else 0

bitpos = 8  # skip NAL header byte already removed? start[0] removed, so bitpos=0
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


print("first_mb", ue(), "slice_type", ue(), "pps_id", ue(), "frame_num", bits(4), "idr_pic_id", ue())
print("dec_ref_marking", bits(2), "qp_delta", se(), "deblock_idc", ue())
while bitpos % 8:
    assert bits(1) == 1, f"alignment bit not 1 at {bitpos}"
p = bitpos >> 3
low = (rbsp[p] << 8) | rbsp[p + 1]
bitpos += 16
cod_range = 0x01FE


def get_bit():
    global bitpos
    b = (rbsp[bitpos >> 3] >> (7 - (bitpos & 7))) & 1
    bitpos += 1
    return b


def renorm():
    global cod_range, low
    while cod_range < 256:
        cod_range <<= 1
        low = ((low << 1) | get_bit()) & 0xFFFFFFFF


def decision(ctx):
    global cod_range, low
    s = state[ctx]
    rl = lps[(s >> 1) * 4 + ((cod_range >> 6) - 4)]
    cod_range -= rl
    if low < cod_range:
        b = s & 1
        state[ctx] = trans[s * 2 + b]
        renorm()
    else:
        low -= cod_range
        b = 1 - (s & 1)
        cod_range = rl
        state[ctx] = trans[s * 2 + b]
        renorm()
    return b


def terminal():
    global cod_range, low
    cod_range -= 2
    if low >= cod_range:
        low -= cod_range
        b = 1
    else:
        b = 0
    renorm()
    return b


def bypass():
    global low
    low = ((low << 1) | get_bit()) & 0xFFFFFFFF


log = []
for mb in range(2):
    log.append((777, mb))
    ctx0 = 3 + (1 if mb else 0) + 0
    log.append((ctx0, decision(ctx0)))
    log.append((-1, terminal()))
    log.append((6, decision(6)))
    log.append((7, decision(7)))
    m = (decision(9) << 1) | decision(10)
    log.append(("pred", m))
    # qp_delta: unary bins at ctx60
    dq = 0
    while decision(60):
        dq += 1
    log.append(("qpdelta", dq))
    # luma DC cbf bin
    cbf_ctx = 85 + 2 * (1 if mb < 20 else 0) + (0 if mb % 20 else 1)
    cbf = decision(cbf_ctx)
    log.append((cbf_ctx, cbf))
    if cbf:
        for k in range(16):
            log.append((105 + k, decision(105 + k)))
    else:
        for k in range(16):
            log.append((105 + k, decision(105 + k)))  # still printed for comparison

for item in log:
    print(item)
