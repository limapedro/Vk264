#!/usr/bin/env python3
"""Generate the small, auditable C++ table header used by rd_cost.

The input is the vendored x264 snapshot, not a hand-maintained copy of the
numbers.  The generated header is committed so the CPU harness has no Python,
x264-library, shader, or Vulkan build dependency.  Re-run from the repository
root with:

    python byteexact/rd-cost/generate_tables.py

Only numeric C initializers used by the RD syntax unit are extracted.  C's
zero-fill rule is applied to every omitted array element.
"""
from __future__ import annotations

import ast
import math
import re
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
TABLES_C = ROOT / "x264-vulkan/common/tables.c"
BITSTREAM_H = ROOT / "x264-vulkan/common/bitstream.h"
BASE_H = ROOT / "x264-vulkan/common/base.h"


def without_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def initializer(text: str, name: str) -> str:
    """Return the outer braces of a C array initializer, including nesting."""
    clean = without_comments(text)
    match = re.search(r"\b" + re.escape(name) + r"\s*(?:\[[^\]]*\])*\s*=\s*\{", clean)
    if not match:
        raise RuntimeError(f"initializer not found: {name}")
    start = clean.find("{", match.start())
    depth = 0
    for pos in range(start, len(clean)):
        char = clean[pos]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return clean[start : pos + 1]
    raise RuntimeError(f"unterminated initializer: {name}")


class Parser:
    def __init__(self, text: str):
        self.text = text
        self.pos = 0

    def skip(self) -> None:
        while self.pos < len(self.text) and (
            self.text[self.pos].isspace() or self.text[self.pos] == ","
        ):
            self.pos += 1

    def parse(self) -> Any:
        self.skip()
        if self.pos >= len(self.text):
            return []
        if self.text[self.pos] == "{":
            self.pos += 1
            result = []
            while True:
                self.skip()
                if self.pos >= len(self.text):
                    raise RuntimeError("unterminated nested initializer")
                if self.text[self.pos] == "}":
                    self.pos += 1
                    return result
                result.append(self.parse())
        start = self.pos
        depth = 0
        while self.pos < len(self.text):
            char = self.text[self.pos]
            if char == "(":
                depth += 1
            elif char == ")":
                depth -= 1
            elif depth == 0 and char in ",}":
                break
            self.pos += 1
        expression = self.text[start : self.pos].strip()
        if not expression:
            return []
        return evaluate(expression)


def fix8(value: float) -> int:
    # FIX8(f) is ((int)(f*(1<<8)+.5)); all entropy inputs are positive.
    return int(value * 256.0 + 0.5)


def evaluate(expression: str) -> int:
    expression = expression.strip()
    if not expression:
        return 0
    # The selected initializers contain integer arithmetic and FIX8 floats.
    # Validate the small grammar before using Python's evaluator.
    if not re.fullmatch(r"[0-9A-Za-z_+\-*/(). ]+", expression):
        raise RuntimeError(f"unsupported initializer expression: {expression!r}")
    env = {"FIX8": fix8}
    try:
        tree = ast.parse(expression, mode="eval")
    except SyntaxError as exc:
        raise RuntimeError(f"bad initializer expression: {expression!r}") from exc

    def eval_node(node: ast.AST) -> Any:
        if isinstance(node, ast.Expression):
            return eval_node(node.body)
        if isinstance(node, ast.Constant) and isinstance(node.value, (int, float)):
            return node.value
        if isinstance(node, ast.Name) and node.id in env:
            return env[node.id]
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in env:
            return env[node.func.id](*(eval_node(arg) for arg in node.args))
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.UAdd, ast.USub)):
            value = eval_node(node.operand)
            return value if isinstance(node.op, ast.UAdd) else -value
        if isinstance(node, ast.BinOp) and isinstance(
            node.op, (ast.Add, ast.Sub, ast.Mult, ast.Div, ast.FloorDiv, ast.Mod, ast.LShift, ast.RShift)
        ):
            left, right = eval_node(node.left), eval_node(node.right)
            if isinstance(node.op, ast.Add):
                return left + right
            if isinstance(node.op, ast.Sub):
                return left - right
            if isinstance(node.op, ast.Mult):
                return left * right
            if isinstance(node.op, (ast.Div, ast.FloorDiv)):
                # C integer division truncates toward zero.
                return int(left / right)
            if isinstance(node.op, ast.Mod):
                return left % right
            if isinstance(node.op, ast.LShift):
                return left << right
            return left >> right
        raise RuntimeError(f"unsupported expression node in {expression!r}: {ast.dump(node)}")

    value = eval_node(tree)
    if not isinstance(value, (int, float)):
        raise RuntimeError(f"non-numeric initializer: {expression!r}")
    return int(value)


def parse_initializer(text: str, name: str) -> Any:
    return Parser(initializer(text, name)).parse()


def pad(value: Any, shape: tuple[int, ...]) -> Any:
    if not shape:
        if isinstance(value, list):
            if not value:
                return 0
            if len(value) != 1:
                raise RuntimeError(f"expected scalar, got {value!r}")
            return value[0]
        return value
    values = value if isinstance(value, list) else []
    return [pad(values[i] if i < len(values) else [], shape[1:]) for i in range(shape[0])]


def flatten(value: Any) -> list[int]:
    if isinstance(value, list):
        result: list[int] = []
        for item in value:
            result.extend(flatten(item))
        return result
    return [int(value)]


def cpp_value(value: Any) -> str:
    if isinstance(value, list):
        return "{" + ", ".join(cpp_value(item) for item in value) + "}"
    return str(int(value))


def emit_array(out: list[str], name: str, c_type: str, shape: tuple[int, ...], value: Any) -> None:
    value = pad(value, shape)
    dimensions = "".join(f"[{dimension}]" for dimension in shape)
    out.append(f"inline constexpr {c_type} {name}{dimensions} = {cpp_value(value)};")


def emit_vlc_array(out: list[str], name: str, shape: tuple[int, ...], value: Any) -> None:
    # A vlc_t is {i_bits, i_size}; the source initializer has one more pair
    # dimension than the C array declaration suggests.
    value = pad(value, shape + (2,))
    dimensions = "".join(f"[{dimension}]" for dimension in shape)
    out.append(f"inline constexpr Vlc {name}{dimensions} = {cpp_value(value)};")


def main() -> None:
    tables = TABLES_C.read_text(encoding="utf-8")
    bitstream = BITSTREAM_H.read_text(encoding="utf-8")
    base = BASE_H.read_text(encoding="utf-8")
    out = [
        "// Generated by generate_tables.py from the vendored x264 snapshot.",
        "// Do not edit the numeric initializers by hand.",
        "#pragma once",
        "#include <cstdint>",
        "namespace x264_rd_tables {",
        "struct Vlc { std::uint16_t bits; std::uint8_t size; };",
        "",
    ]

    emit_array(out, "ue_size_tab", "std::uint8_t", (256,), parse_initializer(bitstream, "x264_ue_size_tab"))
    emit_array(out, "lambda2_tab", "int", (82,), parse_initializer(tables, "x264_lambda2_tab"))
    emit_array(out, "chroma_lambda2_offset_tab", "std::uint16_t", (37,), parse_initializer(tables, "x264_chroma_lambda2_offset_tab"))
    emit_vlc_array(out, "coeff0_token", (6,), parse_initializer(tables, "x264_coeff0_token"))
    emit_vlc_array(out, "coeff_token", (6, 16, 4), parse_initializer(tables, "x264_coeff_token"))
    emit_vlc_array(out, "total_zeros", (15, 16), parse_initializer(tables, "x264_total_zeros"))
    emit_vlc_array(out, "total_zeros_2x2_dc", (3, 4), parse_initializer(tables, "x264_total_zeros_2x2_dc"))
    emit_vlc_array(out, "total_zeros_2x4_dc", (7, 8), parse_initializer(tables, "x264_total_zeros_2x4_dc"))
    emit_vlc_array(out, "run_before_init", (7, 16), parse_initializer(tables, "x264_run_before_init"))

    emit_array(out, "cabac_context_init_I", "std::int8_t", (1024, 2), parse_initializer(tables, "x264_cabac_context_init_I"))
    emit_array(out, "cabac_context_init_PB", "std::int8_t", (3, 1024, 2), parse_initializer(tables, "x264_cabac_context_init_PB"))
    emit_array(out, "cabac_transition", "std::uint8_t", (128, 2), parse_initializer(tables, "x264_cabac_transition"))
    emit_array(out, "cabac_entropy", "std::uint16_t", (128,), parse_initializer(tables, "x264_cabac_entropy"))
    emit_array(out, "significant_coeff_flag_offset_8x8", "std::uint8_t", (2, 64), parse_initializer(tables, "x264_significant_coeff_flag_offset_8x8"))
    emit_array(out, "last_coeff_flag_offset_8x8", "std::uint8_t", (63,), parse_initializer(tables, "x264_last_coeff_flag_offset_8x8"))
    emit_array(out, "coeff_flag_offset_chroma_422_dc", "std::uint8_t", (7,), parse_initializer(tables, "x264_coeff_flag_offset_chroma_422_dc"))
    emit_array(out, "significant_coeff_flag_offset", "std::uint16_t", (2, 16), parse_initializer(tables, "x264_significant_coeff_flag_offset"))
    emit_array(out, "last_coeff_flag_offset", "std::uint16_t", (2, 16), parse_initializer(tables, "x264_last_coeff_flag_offset"))
    emit_array(out, "coeff_abs_level_m1_offset", "std::uint16_t", (16,), parse_initializer(tables, "x264_coeff_abs_level_m1_offset"))
    emit_array(out, "count_cat_m1", "std::uint8_t", (14,), parse_initializer(tables, "x264_count_cat_m1"))
    emit_array(out, "scan8", "std::uint8_t", (51,), parse_initializer(base, "x264_scan8"))

    out.append("} // namespace x264_rd_tables")
    out.append("")
    destination = Path(__file__).with_name("x264_tables.hpp")
    destination.write_text("\n".join(out), encoding="utf-8", newline="\n")
    print(f"wrote {destination} ({destination.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
