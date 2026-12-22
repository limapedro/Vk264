#!/usr/bin/env python3
"""GPU-free checks for the Annex-B parity comparator."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import parity


def main():
    aud = b"\0\0\0\1\x09\x10"
    sps = b"\0\0\0\1\x67\x42\x00\x1e"
    sei = b"\0\0\0\1\x06\x05\x01\x80"
    idr = b"\0\0\0\1\x65\x88\x84"
    without_sei = aud + sps + idr
    with_sei = aud + sps + sei + idr
    assert parity.strip_sei(with_sei) == without_sei
    full = parity.compare_streams(without_sei, with_sei)
    assert not full["equal"]
    # The four-byte start codes match; the NAL header is the first difference.
    assert full["first_byte_difference"] == len(aud + sps) + 4
    assert full["first_nal_difference"] == {"index": 2, "left_type": 5, "right_type": 6}
    stripped = parity.compare_streams(without_sei, with_sei, strip=True)
    assert stripped["equal"]
    changed = parity.compare_streams(without_sei, without_sei[:-1] + b"\x00")
    assert not changed["equal"]
    assert changed["first_byte_difference"] == len(without_sei) - 1
    print("Annex-B SEI stripping and first-difference checks passed")


if __name__ == "__main__":
    main()
