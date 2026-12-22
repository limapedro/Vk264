#!/usr/bin/env python3
"""Render the Vk264 parity program dashboard from docs/parity_progress.json."""
from __future__ import annotations

import json
import textwrap
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "docs" / "parity_progress.json"
OUTPUT = ROOT / "docs" / "parity-progress.png"

BG = "#17191b"
PANEL = "#24282b"
PANEL_2 = "#2d3235"
TEXT = "#edf1f2"
MUTED = "#a7b0b5"
GREEN = "#20a846"
GREEN_DARK = "#126b32"
AMBER = "#b97b18"
GRAY = "#4b5358"
RED = "#a34b4b"


def font(size: int, bold: bool = False):
    candidates = [
        Path("C:/Windows/Fonts/segoeuib.ttf" if bold else "C:/Windows/Fonts/segoeui.ttf"),
        Path("C:/Windows/Fonts/arialbd.ttf" if bold else "C:/Windows/Fonts/arial.ttf"),
        Path("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" if bold else "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
    ]
    for candidate in candidates:
        if candidate.exists():
            return ImageFont.truetype(str(candidate), size)
    return ImageFont.load_default()


def wrapped(draw: ImageDraw.ImageDraw, xy, text: str, width: int, fnt, fill=MUTED, max_lines=3):
    x, y = xy
    words = text.split()
    lines, line = [], ""
    for word in words:
        trial = (line + " " + word).strip()
        if draw.textlength(trial, font=fnt) <= width:
            line = trial
        else:
            if line:
                lines.append(line)
            line = word
    if line:
        lines.append(line)
    for item in lines[:max_lines]:
        draw.text((x, y), item, font=fnt, fill=fill)
        y += fnt.size + 4
    if len(lines) > max_lines:
        draw.text((x, y), "…", font=fnt, fill=fill)
    return y


def status_color(status: str, verified: bool):
    if verified or status == "verified":
        return GREEN_DARK
    if status == "in_progress":
        return "#574524"
    if status == "foundation":
        return "#24473a"
    return PANEL_2


def status_label(status: str, verified: bool):
    if verified or status == "verified":
        return "VERIFIED"
    return status.replace("_", " ").upper()


def card(draw, box, title, value, note, accent=GREEN):
    x0, y0, x1, y1 = box
    draw.rounded_rectangle(box, radius=12, fill=PANEL, outline="#363d41", width=2)
    draw.rectangle((x0, y0, x0 + 7, y1), fill=accent)
    draw.text((x0 + 22, y0 + 15), title.upper(), font=font(18, True), fill=MUTED)
    draw.text((x0 + 22, y0 + 42), str(value), font=font(38, True), fill=TEXT)
    wrapped(draw, (x0 + 22, y0 + 91), note, x1 - x0 - 44, font(16), MUTED, 2)


def main():
    data = json.loads(DATA.read_text(encoding="utf-8"))
    summary = data["summary"]
    width, height = 1800, 1500
    image = Image.new("RGB", (width, height), BG)
    draw = ImageDraw.Draw(image)
    margin = 48

    draw.text((margin, 38), "Vk264 → x264", font=font(48, True), fill=TEXT)
    draw.text((margin, 99), "FULL-PRESET PARITY  /  PROGRAM DASHBOARD", font=font(23, True), fill=GREEN)
    draw.text((width - 570, 48), f"Base: {data['base_branch']}", font=font(20), fill=MUTED)
    draw.text((width - 570, 80), f"Updated: {data['updated_utc']}", font=font(20), fill=MUTED)

    gap = 18
    card_width = (width - 2 * margin - 3 * gap) // 4
    cards = [
        ("Verified presets", f"{summary['verified_presets']} / {summary['total_presets']}", "Only fully gated presets count", GREEN),
        ("Work packages", f"{summary['verified_work_packages']} / {summary['total_work_packages']}", "P0–P10 delivery map", GREEN),
        ("Full golden cases", f"{summary.get('full_byte_identical_cases', 0)} / {summary.get('golden_cases', 0)}",
         "Full Annex-B; decode/recon/repeat gates", GREEN),
        ("Reference", data.get("reference_label", "PIN PENDING"), data["reference"], AMBER),
    ]
    for i, (title, value, note, accent) in enumerate(cards):
        x0 = margin + i * (card_width + gap)
        card(draw, (x0, 150, x0 + card_width, 285), title, value, note, accent)

    draw.text((margin, 325), "PRESET MATRIX", font=font(25, True), fill=TEXT)
    draw.text((margin + 255, 332), "green = verified  •  amber = active  •  gray = not started", font=font(17), fill=MUTED)
    presets = data["presets"]
    cols = 5
    tile_gap = 12
    tile_width = (width - 2 * margin - (cols - 1) * tile_gap) // cols
    tile_height = 142
    for i, preset in enumerate(presets):
        row, col = divmod(i, cols)
        x0 = margin + col * (tile_width + tile_gap)
        y0 = 370 + row * (tile_height + tile_gap)
        x1, y1 = x0 + tile_width, y0 + tile_height
        verified = bool(preset.get("verified"))
        color = status_color(preset["status"], verified)
        draw.rounded_rectangle((x0, y0, x1, y1), radius=9, fill=color, outline="#4a5357", width=2)
        draw.text((x0 + 15, y0 + 13), preset["name"], font=font(25, True), fill=TEXT)
        draw.text((x0 + 15, y0 + 49), status_label(preset["status"], verified), font=font(16, True), fill=GREEN if verified else AMBER if preset["status"] == "in_progress" else MUTED)
        wrapped(draw, (x0 + 15, y0 + 79), preset.get("note", ""), tile_width - 30, font(15), MUTED, 3)

    draw.text((margin, 700), "DELIVERY MAP", font=font(25, True), fill=TEXT)
    draw.text((margin + 255, 707), "bars show verified completion only; foundation reports are not counted", font=font(17), fill=MUTED)
    packages = data["work_packages"]
    package_cols = 2
    package_width = (width - 2 * margin - package_cols * 24) // package_cols
    # Keep the layout explicit: six rows in the left column and five in the right.
    package_row_height = 60
    for i, package in enumerate(packages):
        col = 0 if i < 6 else 1
        row = i if i < 6 else i - 6
        x0 = margin + col * (package_width + 24)
        y0 = 750 + row * package_row_height
        x1 = x0 + package_width
        verified = bool(package.get("verified"))
        completion = float(package.get("completion", 1.0 if verified else 0.0))
        completion = max(0.0, min(1.0, completion))
        draw.rounded_rectangle((x0, y0, x1, y0 + 49), radius=7, fill=PANEL, outline="#363d41", width=1)
        draw.text((x0 + 12, y0 + 8), package["id"], font=font(18, True), fill=GREEN if verified else AMBER)
        draw.text((x0 + 58, y0 + 8), package["name"], font=font(18, True), fill=TEXT)
        draw.text((x0 + 58, y0 + 31), status_label(package["status"], verified), font=font(13), fill=MUTED)
        bar_x0, bar_x1 = x1 - 190, x1 - 18
        draw.rounded_rectangle((bar_x0, y0 + 17, bar_x1, y0 + 31), radius=6, fill="#41494e")
        if completion:
            draw.rounded_rectangle((bar_x0, y0 + 17, bar_x0 + int((bar_x1 - bar_x0) * completion), y0 + 31), radius=6, fill=GREEN)
        draw.text((bar_x0, y0 + 33), f"{int(completion * 100)}% verified", font=font(12), fill=MUTED)

    draw.rounded_rectangle((margin, 1130, width - margin, 1305), radius=12, fill=PANEL, outline="#363d41", width=2)
    draw.text((margin + 22, 1150), "CORPUS + ACCEPTANCE GATES", font=font(23, True), fill=TEXT)
    wrapped(draw, (margin + 22, 1190), f"{data['corpus']['status']}  |  {data['corpus']['source']}  →  {data['corpus']['outputs']}", width - 2 * margin - 44, font(19), MUTED, 2)
    draw.text((margin + 22, 1240), "  •  ".join(data["gates"]), font=font(18, True), fill=GREEN)
    wrapped(draw, (margin + 22, 1272), data.get("note", ""), width - 2 * margin - 44, font(16), MUTED, 2)

    draw.text((margin, 1350), "Definition of done", font=font(20, True), fill=TEXT)
    wrapped(draw, (margin, 1385), "Same pinned input/options → identical bitstream + clean decode + exact reconstruction + deterministic repeats. Fixed QP before ABR/CRF/VBV; speed never relaxes a parity gate.", width - 2 * margin, font(19), MUTED, 3)
    draw.text((margin, 1460), "Source: docs/parity_progress.json  |  Regenerate: python tools/render_parity_dashboard.py", font=font(16), fill=MUTED)

    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    image.save(OUTPUT, optimize=True)
    print(OUTPUT)


if __name__ == "__main__":
    main()
