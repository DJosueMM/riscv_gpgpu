#!/usr/bin/env python3
"""
Automated Markdown-to-PDF Build Pipeline for the Open RISC-V 4-CU GPGPU Specification Book.

Compiles the 6 chapter Markdown files in `docs/spec_book/` into:
  1. `docs/spec_book/RISCV_4CU_GPGPU_Complete_Specification.md` (Unified Master Markdown)
  2. `docs/spec_book/RISCV_4CU_GPGPU_Complete_Specification.pdf` (Vector-Typeset PDF Book)

Uses `cairo.PDFSurface` + `Pango` / `PangoCairo` natively (or optional `--engine pandoc`).
"""

from __future__ import annotations

import argparse
import html
import math
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import List, Optional, Tuple
import ctypes

import cairo
import gi

gi.require_version("Pango", "1.0")
gi.require_version("PangoCairo", "1.0")
from gi.repository import Pango, PangoCairo

# Direct C-API bridge to libpangocairo-1.0.so.0 so pycairo + PyGObject work even when
# python3-gi-cairo is not installed on the host.
_libpangocairo = ctypes.CDLL("libpangocairo-1.0.so.0")
_libpangocairo.pango_cairo_show_layout.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
_libpangocairo.pango_cairo_update_layout.argtypes = [ctypes.c_void_p, ctypes.c_void_p]


def _pycairo_ctx_ptr(ctx: cairo.Context) -> int:
    # PycairoContext C struct: PyObject_HEAD (16 bytes on 64-bit) + cairo_t *ctx
    return ctypes.c_void_p.from_address(id(ctx) + 16).value


def _gobject_ptr(obj: object) -> int:
    # PyGObject C struct: PyObject_HEAD (16 bytes on 64-bit) + GObject *obj
    return ctypes.c_void_p.from_address(id(obj) + 16).value


def _show_pango_layout(ctx: cairo.Context, layout: Pango.Layout) -> None:
    cr_p = _pycairo_ctx_ptr(ctx)
    ly_p = _gobject_ptr(layout)
    _libpangocairo.pango_cairo_update_layout(cr_p, ly_p)
    _libpangocairo.pango_cairo_show_layout(cr_p, ly_p)


CHAPTER_FILES = [
    "01_executive_summary_and_system_overview.md",
    "02_compute_unit_and_isa_spec.md",
    "03_multi_cu_cluster_and_memory_subsystem.md",
    "04_control_plane_csr_and_loader_protocol.md",
    "05_cuda_compiler_and_software_stack.md",
    "06_verification_rodinia_bfs_and_vivado_flow.md",
]

PAGE_WIDTH = 612.0   # US Letter 8.5 in * 72 pt/in
PAGE_HEIGHT = 792.0  # US Letter 11.0 in * 72 pt/in
MARGIN_LEFT = 46.0
MARGIN_RIGHT = 46.0
MARGIN_TOP = 54.0
MARGIN_BOTTOM = 50.0
CONTENT_WIDTH = PAGE_WIDTH - MARGIN_LEFT - MARGIN_RIGHT


@dataclass
class TocEntry:
    level: int
    title: str
    chapter_idx: int


@dataclass
class DocBlock:
    kind: str  # 'h1', 'h2', 'h3', 'h4', 'para', 'list_item', 'code', 'table', 'hr'
    text: str = ""
    level: int = 0
    bullet: str = ""
    indent: int = 0
    code_lang: str = ""
    code_lines: List[str] = field(default_factory=list)
    table_headers: List[str] = field(default_factory=list)
    table_rows: List[List[str]] = field(default_factory=list)


MATH_REPLACEMENTS = [
    (r"\rightarrow", "→"),
    (r"\leftarrow", "←"),
    (r"\leftrightarrow", "↔"),
    (r"\Rightarrow", "⇒"),
    (r"\times", "×"),
    (r"\cdot", "·"),
    (r"\leq", "≤"),
    (r"\le", "≤"),
    (r"\geq", "≥"),
    (r"\ge", "≥"),
    (r"\neq", "≠"),
    (r"\ne", "≠"),
    (r"\approx", "≈"),
    (r"\pm", "±"),
    (r"\mu", "μ"),
    (r"\Delta", "Δ"),
    (r"\Sigma", "Σ"),
    (r"\infty", "∞"),
]


def clean_latex_math(text: str) -> str:
    """Convert inline LaTeX math ($...$) into clean Unicode text."""
    def repl_math(match: re.Match) -> str:
        inner = match.group(1)
        for src, dst in MATH_REPLACEMENTS:
            inner = inner.replace(src, dst)
        inner = re.sub(r"\\text\{([^}]*)\}", r"\1", inner)
        inner = re.sub(r"\\mathrm\{([^}]*)\}", r"\1", inner)
        inner = inner.replace("{", "").replace("}", "")
        return inner

    text = re.sub(r"\$\$([^$]+)\$\$", repl_math, text)
    text = re.sub(r"\$([^$\n]+)\$", repl_math, text)
    for src, dst in MATH_REPLACEMENTS:
        text = text.replace(src, dst)
    return text


def inline_md_to_pango(text: str) -> str:
    """
    Convert Markdown inline formatting (`code`, **bold**, *italic*, [label](url))
    to safe Pango markup. Falls back to plain html.escape on any markup edge case.
    """
    text = clean_latex_math(text.strip())

    # Replace markdown links [label](target) -> label
    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r"\1", text)

    # Tokenize inline code spans `...` first so inner characters are not parsed as bold/italic
    tokens: List[Tuple[str, str]] = []
    last_idx = 0
    for m in re.finditer(r"`([^`]+)`", text):
        if m.start() > last_idx:
            tokens.append(("text", text[last_idx:m.start()]))
        tokens.append(("code", m.group(1)))
        last_idx = m.end()
    if last_idx < len(text):
        tokens.append(("text", text[last_idx:]))

    out_parts: List[str] = []
    for kind, val in tokens:
        if kind == "code":
            esc = html.escape(val, quote=False)
            out_parts.append(
                f'<span font_family="DejaVu Sans Mono" size="90%" '
                f'background="#EEF2F7" foreground="#0F2942">{esc}</span>'
            )
        else:
            esc = html.escape(val, quote=False)
            # Bold+italic ***text***
            esc = re.sub(r"\*\*\*([^*]+)\*\*\*", r"<b><i>\1</i></b>", esc)
            # Bold **text**
            esc = re.sub(r"\*\*([^*]+)\*\*", r"<b>\1</b>", esc)
            # Italic *text* (only when not surrounded by spaces)
            esc = re.sub(r"(?<!\*)\*([^\s*][^*]*?)\*(?!\*)", r"<i>\1</i>", esc)
            out_parts.append(esc)

    return "".join(out_parts)


def parse_table_row(line: str) -> List[str]:
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|"):
        s = s[:-1]
    # Split on unescaped pipes
    cells = [c.strip() for c in re.split(r"(?<!\\)\|", s)]
    return [c.replace(r"\|", "|") for c in cells]


def is_table_separator(line: str) -> bool:
    s = line.strip()
    if not s.startswith("|"):
        return False
    cells = parse_table_row(s)
    if not cells:
        return False
    return all(bool(re.match(r"^:?-{2,}:?$", c.strip())) for c in cells)


def parse_markdown_blocks(md_text: str) -> List[DocBlock]:
    lines = md_text.splitlines()
    blocks: List[DocBlock] = []
    i = 0
    n = len(lines)

    while i < n:
        line = lines[i]
        stripped = line.strip()

        # Blank line
        if not stripped:
            i += 1
            continue

        # Fenced code block
        fence_match = re.match(r"^(\s*)(`{3,}|~{3,})(.*)$", line)
        if fence_match:
            fence_chars = fence_match.group(2)
            lang = fence_match.group(3).strip()
            code_lines: List[str] = []
            i += 1
            while i < n:
                if re.match(rf"^\s*{re.escape(fence_chars)}\s*$", lines[i]):
                    i += 1
                    break
                code_lines.append(lines[i].expandtabs(4))
                i += 1
            blocks.append(DocBlock(kind="code", code_lang=lang, code_lines=code_lines))
            continue

        # Horizontal rule
        if re.match(r"^(\*{3,}|-{3,}|_{3,})\s*$", stripped):
            blocks.append(DocBlock(kind="hr"))
            i += 1
            continue

        # Headings
        h_match = re.match(r"^(#{1,6})\s+(.+)$", stripped)
        if h_match:
            level = len(h_match.group(1))
            title = h_match.group(2).strip()
            kind = f"h{min(level, 4)}"
            blocks.append(DocBlock(kind=kind, text=title, level=level))
            i += 1
            continue

        # Markdown Table
        if stripped.startswith("|") and (i + 1 < n) and is_table_separator(lines[i + 1]):
            headers = parse_table_row(lines[i])
            i += 2  # Skip header and separator
            rows: List[List[str]] = []
            while i < n and lines[i].strip().startswith("|"):
                if not is_table_separator(lines[i]):
                    row_cells = parse_table_row(lines[i])
                    # Pad or trim to match header count
                    if len(row_cells) < len(headers):
                        row_cells.extend([""] * (len(headers) - len(row_cells)))
                    elif len(row_cells) > len(headers):
                        row_cells = row_cells[: len(headers)]
                    rows.append(row_cells)
                i += 1
            blocks.append(DocBlock(kind="table", table_headers=headers, table_rows=rows))
            continue

        # Bullet or numbered list item
        list_match = re.match(r"^(\s*)([-*+]|\d+\.)\s+(.+)$", line)
        if list_match:
            indent_spaces = len(list_match.group(1).expandtabs(2))
            indent_level = min(indent_spaces // 2, 3)
            marker = list_match.group(2)
            bullet_str = "•" if marker in ("-", "*", "+") else marker
            item_lines = [list_match.group(3).strip()]
            i += 1
            # Gather wrapped continuation lines belonging to this list item
            while i < n:
                next_line = lines[i]
                next_s = next_line.strip()
                if not next_s:
                    break
                if (
                    re.match(r"^(\s*)(`{3,}|~{3,})", next_line)
                    or re.match(r"^(#{1,6})\s+", next_s)
                    or re.match(r"^(\*{3,}|-{3,}|_{3,})\s*$", next_s)
                    or re.match(r"^(\s*)([-*+]|\d+\.)\s+", next_line)
                    or (next_s.startswith("|") and i + 1 < n and is_table_separator(lines[i + 1]))
                ):
                    break
                # Indented continuation line
                if next_line.startswith("  ") or next_line.startswith("\t"):
                    item_lines.append(next_s)
                    i += 1
                else:
                    break
            blocks.append(
                DocBlock(
                    kind="list_item",
                    text=" ".join(item_lines),
                    bullet=bullet_str,
                    indent=indent_level,
                )
            )
            continue

        # Blockquote or standard paragraph
        para_lines = [stripped.lstrip(">").strip() if stripped.startswith(">") else stripped]
        i += 1
        while i < n:
            next_line = lines[i]
            next_s = next_line.strip()
            if not next_s:
                break
            if (
                re.match(r"^(\s*)(`{3,}|~{3,})", next_line)
                or re.match(r"^(#{1,6})\s+", next_s)
                or re.match(r"^(\*{3,}|-{3,}|_{3,})\s*$", next_s)
                or re.match(r"^(\s*)([-*+]|\d+\.)\s+", next_line)
                or (next_s.startswith("|") and i + 1 < n and is_table_separator(lines[i + 1]))
            ):
                break
            para_lines.append(next_s.lstrip(">").strip() if next_s.startswith(">") else next_s)
            i += 1

        blocks.append(DocBlock(kind="para", text=" ".join(para_lines)))

    return blocks


def extract_toc_entries(chapters: List[Tuple[str, str]]) -> List[TocEntry]:
    toc: List[TocEntry] = []
    for idx, (_fname, content) in enumerate(chapters, start=1):
        in_fence = False
        for line in content.splitlines():
            s = line.strip()
            if re.match(r"^(`{3,}|~{3,})", s):
                in_fence = not in_fence
                continue
            if in_fence:
                continue
            m = re.match(r"^(#{1,2})\s+(.+)$", s)
            if m:
                lvl = len(m.group(1))
                title = m.group(2).strip()
                toc.append(TocEntry(level=lvl, title=title, chapter_idx=idx))
    return toc


def build_combined_markdown(chapters: List[Tuple[str, str]], toc: List[TocEntry], out_md: Path) -> int:
    parts: List[str] = []
    parts.append("# OPEN RISC-V 4-CU GPGPU ON KRIA KV260")
    parts.append("## Complete Hardware & Software Implementation Specification (`MCS1` v1.4)")
    parts.append("")
    parts.append("| Attribute | Value |")
    parts.append("| :--- | :--- |")
    parts.append("| **Document ID** | `SPEC-BOOK-MODULAR-4CU-MCS1-V1.4` |")
    parts.append("| **Hardware Identity** | `CSR_ID = 0x4D435301 (\"MCS1\")`, `CSR_VERSION = 0x00010004 (v1.4)` |")
    parts.append("| **Capability & Loader ID** | `CSR_CAPS = 0x0004000F (4 CUs x 4 Lanes)`, `LOADER_ID = 0x4C445231 (\"LDR1\")` |")
    parts.append("| **Target Device** | AMD/Xilinx Kria KV260 (`xck26-sfvc784-2LV-c` Zynq UltraScale+ MPSoC) |")
    parts.append("| **Clock & Timing Closure** | `100.0 MHz` (`pl_clk0`), Post-Route `WNS = +2.413 ns`, `WHS = +0.012 ns`, `0` Failing Endpoints |")
    parts.append("| **Publication Date** | `2026-11-30` |")
    parts.append("")
    parts.append("---")
    parts.append("")
    parts.append("## Master Table of Contents")
    parts.append("")
    for entry in toc:
        clean_title = entry.title.replace("`", "")
        if entry.level == 1:
            parts.append(f"- **{clean_title}**")
        else:
            parts.append(f"  - {clean_title}")
    parts.append("")
    parts.append("---")
    parts.append("")

    for idx, (_fname, content) in enumerate(chapters):
        if idx > 0:
            parts.append("\n\n---\n\n")
        parts.append(content.strip())

    parts.append("")
    unified_text = "\n".join(parts)
    out_md.write_text(unified_text, encoding="utf-8")
    return len(unified_text.splitlines())


class PdfBookRenderer:
    def __init__(self, pdf_path: Path):
        self.pdf_path = pdf_path
        self.surface = cairo.PDFSurface(str(pdf_path), PAGE_WIDTH, PAGE_HEIGHT)
        self.ctx = cairo.Context(self.surface)
        self.font_map = PangoCairo.font_map_get_default()
        self.pango_ctx = self.font_map.create_context()
        PangoCairo.context_set_resolution(self.pango_ctx, 72.0)
        self.page_num = 1
        self.y = MARGIN_TOP
        self.current_chapter_title = "Open RISC-V 4-CU GPGPU Specification (MCS1 v1.4)"

    def new_page(self, draw_chrome: bool = True) -> None:
        self.surface.show_page()
        self.page_num += 1
        self.y = MARGIN_TOP
        if draw_chrome:
            self._draw_running_header_footer()

    def ensure_space(self, needed_height: float) -> None:
        if self.y + needed_height > (PAGE_HEIGHT - MARGIN_BOTTOM):
            self.new_page(draw_chrome=True)

    def _create_layout(
        self,
        text: str,
        font_desc_str: str,
        width_pt: float,
        is_markup: bool = True,
        line_spacing: float = 1.15,
    ) -> Tuple[Pango.Layout, float]:
        layout = Pango.Layout.new(self.pango_ctx)
        font_desc = Pango.FontDescription.from_string(font_desc_str)
        layout.set_font_description(font_desc)
        layout.set_width(int(width_pt * Pango.SCALE))
        layout.set_wrap(Pango.WrapMode.WORD_CHAR)
        try:
            layout.set_line_spacing(line_spacing)
        except Exception:
            pass

        if is_markup:
            try:
                layout.set_markup(text, -1)
            except Exception:
                layout.set_text(html.unescape(re.sub(r"<[^>]+>", "", text)), -1)
        else:
            layout.set_text(text, -1)

        _ink, logical = layout.get_pixel_extents()
        return layout, float(logical.height)

    def _draw_running_header_footer(self) -> None:
        self.ctx.save()
        # Header rule and text
        self.ctx.set_source_rgb(0.12, 0.24, 0.42)
        self.ctx.set_line_width(0.6)
        self.ctx.move_to(MARGIN_LEFT, 36.0)
        self.ctx.line_to(PAGE_WIDTH - MARGIN_RIGHT, 36.0)
        self.ctx.stroke()

        hdr_left, _ = self._create_layout(
            html.escape("Open RISC-V 4-CU GPGPU Specification (MCS1 v1.4)"),
            "DejaVu Sans Bold 7.5",
            CONTENT_WIDTH * 0.6,
            is_markup=True,
        )
        self.ctx.set_source_rgb(0.20, 0.30, 0.45)
        self.ctx.move_to(MARGIN_LEFT, 22.0)
        _show_pango_layout(self.ctx, hdr_left)

        short_chap = self.current_chapter_title
        if len(short_chap) > 58:
            short_chap = short_chap[:55] + "..."
        hdr_right, _ = self._create_layout(
            html.escape(short_chap),
            "DejaVu Sans 7.5",
            CONTENT_WIDTH,
            is_markup=True,
        )
        hdr_right.set_alignment(Pango.Alignment.RIGHT)
        self.ctx.move_to(MARGIN_LEFT, 22.0)
        _show_pango_layout(self.ctx, hdr_right)

        # Footer rule and page number
        footer_y = PAGE_HEIGHT - 34.0
        self.ctx.set_source_rgb(0.75, 0.78, 0.82)
        self.ctx.set_line_width(0.5)
        self.ctx.move_to(MARGIN_LEFT, footer_y)
        self.ctx.line_to(PAGE_WIDTH - MARGIN_RIGHT, footer_y)
        self.ctx.stroke()

        ftr_left, _ = self._create_layout(
            "Target: AMD/Xilinx Kria KV260 (xck26-sfvc784-2LV-c) | 100 MHz | CSR_ID=0x4D435301",
            "DejaVu Sans 7.5",
            CONTENT_WIDTH * 0.75,
            is_markup=False,
        )
        self.ctx.set_source_rgb(0.38, 0.42, 0.48)
        self.ctx.move_to(MARGIN_LEFT, footer_y + 6.0)
        _show_pango_layout(self.ctx, ftr_left)

        ftr_right, _ = self._create_layout(
            f"Page {self.page_num}",
            "DejaVu Sans Bold 8",
            CONTENT_WIDTH,
            is_markup=False,
        )
        ftr_right.set_alignment(Pango.Alignment.RIGHT)
        self.ctx.set_source_rgb(0.15, 0.25, 0.40)
        self.ctx.move_to(MARGIN_LEFT, footer_y + 6.0)
        _show_pango_layout(self.ctx, ftr_right)
        self.ctx.restore()

    def render_cover_page(self) -> None:
        self.ctx.save()

        # Deep navy top hero banner
        self.ctx.set_source_rgb(0.06, 0.14, 0.26)
        self.ctx.rectangle(0, 0, PAGE_WIDTH, 255.0)
        self.ctx.fill()

        # Accent gold/cyan bar
        self.ctx.set_source_rgb(0.16, 0.56, 0.85)
        self.ctx.rectangle(0, 255.0, PAGE_WIDTH, 6.0)
        self.ctx.fill()

        # Top badge
        badge_layout, _ = self._create_layout(
            "HARDWARE & SOFTWARE ARCHITECTURE SPECIFICATION BOOK",
            "DejaVu Sans Bold 9.5",
            CONTENT_WIDTH,
            is_markup=False,
        )
        self.ctx.set_source_rgb(0.55, 0.80, 0.98)
        self.ctx.move_to(MARGIN_LEFT, 54.0)
        _show_pango_layout(self.ctx, badge_layout)

        # Main Title
        title_layout, title_h = self._create_layout(
            "OPEN RISC-V 4-CU GPGPU\nON KRIA KV260",
            "DejaVu Sans Bold 26",
            CONTENT_WIDTH,
            is_markup=False,
        )
        self.ctx.set_source_rgb(1.0, 1.0, 1.0)
        self.ctx.move_to(MARGIN_LEFT, 82.0)
        _show_pango_layout(self.ctx, title_layout)

        # Subtitle
        sub_layout, _ = self._create_layout(
            "Complete Hardware & Software Implementation Specification (MCS1 v1.4)",
            "DejaVu Sans 13",
            CONTENT_WIDTH,
            is_markup=False,
        )
        self.ctx.set_source_rgb(0.84, 0.91, 0.98)
        self.ctx.move_to(MARGIN_LEFT, 88.0 + title_h + 12.0)
        _show_pango_layout(self.ctx, sub_layout)

        # Executive Summary Box
        y_cursor = 290.0
        intro_text = (
            "This specification book defines the complete, bit-accurate hardware microarchitecture, "
            "RV32I/RV32M SIMD instruction set, 4-Compute-Unit (16-thread) cluster interconnect, "
            "AXI4-Lite control plane & staged program loader, freestanding Clang 21 CUDA-to-RV32 "
            "compiler & runtime stack, and physical silicon verification results for the Open "
            "RISC-V 4-CU GPGPU deployed on the AMD/Xilinx Kria KV260 Vision AI Starter Kit."
        )
        intro_layout, intro_h = self._create_layout(
            intro_text, "DejaVu Sans 10", CONTENT_WIDTH, is_markup=False
        )
        self.ctx.set_source_rgb(0.15, 0.18, 0.22)
        self.ctx.move_to(MARGIN_LEFT, y_cursor)
        _show_pango_layout(self.ctx, intro_layout)
        y_cursor += intro_h + 24.0

        # Metadata Table on Cover Page
        meta_rows = [
            ("Document ID", "SPEC-BOOK-MODULAR-4CU-MCS1-V1.4"),
            ("Architecture Identity", "CSR_ID = 0x4D435301 (\"MCS1\"), CSR_VERSION = 0x00010004 (v1.4)"),
            ("Cluster Capabilities", "CSR_CAPS = 0x0004000F (4 Compute Units × 4 SIMD Lanes = 16 Threads)"),
            ("Program Loader ID", "LOADER_ID = 0x4C445231 (\"LDR1\"), 256/1024-Word Instruction Store"),
            ("Target Device", "AMD/Xilinx Zynq UltraScale+ MPSoC (xck26-sfvc784-2LV-c, Kria KV260)"),
            ("Clock & Timing Closure", "100.0 MHz (10.0 ns), WNS = +2.413 ns, WHS = +0.012 ns, 0 Failing Endpoints"),
            ("Post-Route Utilization", "15,941 CLB LUTs (13.61%), 20,350 FFs (8.69%), 28 RAMB36 (19.44%), 0 DSPs"),
            ("Control & Data Apertures", "AXI4-Lite CSR: 0xA000_0000 (64 KiB) | AXI4 DDR4: 0x6000_0000 (64 MiB)"),
            ("Silicon Qualification", "20 CUDA/Rodinia Kernels + 26-Launch Multi-Hop BFS Campaign (100% Bit-Exact)"),
            ("Publication Date", "2026-11-30"),
        ]

        # Header bar for metadata table
        self.ctx.set_source_rgb(0.10, 0.22, 0.38)
        self.ctx.rectangle(MARGIN_LEFT, y_cursor, CONTENT_WIDTH, 22.0)
        self.ctx.fill()
        th_layout, _ = self._create_layout(
            "ARCHITECTURAL & SILICON BASELINE SUMMARY",
            "DejaVu Sans Bold 9",
            CONTENT_WIDTH - 16.0,
            is_markup=False,
        )
        self.ctx.set_source_rgb(1.0, 1.0, 1.0)
        self.ctx.move_to(MARGIN_LEFT + 8.0, y_cursor + 5.0)
        _show_pango_layout(self.ctx, th_layout)
        y_cursor += 22.0

        col1_w = 155.0
        col2_w = CONTENT_WIDTH - col1_w
        for idx, (k, v) in enumerate(meta_rows):
            l_k, h_k = self._create_layout(k, "DejaVu Sans Bold 8.5", col1_w - 14.0, is_markup=False)
            l_v, h_v = self._create_layout(v, "DejaVu Sans Mono 8.2", col2_w - 14.0, is_markup=False)
            row_h = max(h_k, h_v) + 10.0

            # Alternating row shading
            if idx % 2 == 0:
                self.ctx.set_source_rgb(0.95, 0.97, 0.99)
            else:
                self.ctx.set_source_rgb(1.0, 1.0, 1.0)
            self.ctx.rectangle(MARGIN_LEFT, y_cursor, CONTENT_WIDTH, row_h)
            self.ctx.fill()

            # Cell borders
            self.ctx.set_source_rgb(0.78, 0.82, 0.88)
            self.ctx.set_line_width(0.5)
            self.ctx.rectangle(MARGIN_LEFT, y_cursor, col1_w, row_h)
            self.ctx.rectangle(MARGIN_LEFT + col1_w, y_cursor, col2_w, row_h)
            self.ctx.stroke()

            self.ctx.set_source_rgb(0.10, 0.20, 0.34)
            self.ctx.move_to(MARGIN_LEFT + 7.0, y_cursor + 5.0)
            _show_pango_layout(self.ctx, l_k)

            self.ctx.set_source_rgb(0.12, 0.14, 0.18)
            self.ctx.move_to(MARGIN_LEFT + col1_w + 7.0, y_cursor + 5.0)
            _show_pango_layout(self.ctx, l_v)

            y_cursor += row_h

        # Footer note on cover
        cov_ftr, _ = self._create_layout(
            "Open RISC-V GPGPU Project • Synthesizable Vitis HLS + Verilog RTL + Clang/LLVM 21 CUDA Stack",
            "DejaVu Sans 8",
            CONTENT_WIDTH,
            is_markup=False,
        )
        cov_ftr.set_alignment(Pango.Alignment.CENTER)
        self.ctx.set_source_rgb(0.40, 0.45, 0.52)
        self.ctx.move_to(MARGIN_LEFT, PAGE_HEIGHT - 42.0)
        _show_pango_layout(self.ctx, cov_ftr)

        self.ctx.restore()

    def render_toc_pages(self, toc: List[TocEntry]) -> None:
        self.current_chapter_title = "Table of Contents"
        self.new_page(draw_chrome=True)

        # Title Banner
        self.ctx.set_source_rgb(0.08, 0.18, 0.34)
        self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, 32.0)
        self.ctx.fill()

        toc_hdr, _ = self._create_layout(
            "MASTER TABLE OF CONTENTS",
            "DejaVu Sans Bold 13",
            CONTENT_WIDTH - 20.0,
            is_markup=False,
        )
        self.ctx.set_source_rgb(1.0, 1.0, 1.0)
        self.ctx.move_to(MARGIN_LEFT + 10.0, self.y + 7.0)
        _show_pango_layout(self.ctx, toc_hdr)
        self.y += 44.0

        for entry in toc:
            clean_title = clean_latex_math(entry.title.replace("`", ""))
            if entry.level == 1:
                self.ensure_space(28.0)
                self.y += 6.0
                self.ctx.set_source_rgb(0.92, 0.95, 0.99)
                self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, 20.0)
                self.ctx.fill()
                self.ctx.set_source_rgb(0.14, 0.36, 0.62)
                self.ctx.rectangle(MARGIN_LEFT, self.y, 3.5, 20.0)
                self.ctx.fill()

                lay, h = self._create_layout(
                    clean_title, "DejaVu Sans Bold 9.5", CONTENT_WIDTH - 16.0, is_markup=False
                )
                self.ctx.set_source_rgb(0.07, 0.16, 0.30)
                self.ctx.move_to(MARGIN_LEFT + 10.0, self.y + 3.5)
                _show_pango_layout(self.ctx, lay)
                self.y += max(22.0, h + 6.0)
            else:
                self.ensure_space(16.0)
                lay, h = self._create_layout(
                    f"•  {clean_title}",
                    "DejaVu Sans 8.5",
                    CONTENT_WIDTH - 28.0,
                    is_markup=False,
                )
                self.ctx.set_source_rgb(0.18, 0.22, 0.28)
                self.ctx.move_to(MARGIN_LEFT + 18.0, self.y)
                _show_pango_layout(self.ctx, lay)
                self.y += h + 3.5

    def render_chapter_blocks(self, blocks: List[DocBlock]) -> None:
        for blk in blocks:
            if blk.kind == "h1":
                self.current_chapter_title = blk.text.replace("`", "")
                self.new_page(draw_chrome=True)
                self._render_h1(blk.text)
            elif blk.kind == "h2":
                self._render_h2(blk.text)
            elif blk.kind == "h3":
                self._render_h3(blk.text)
            elif blk.kind == "h4":
                self._render_h4(blk.text)
            elif blk.kind == "hr":
                self.ensure_space(12.0)
                self.y += 4.0
                self.ctx.set_source_rgb(0.80, 0.83, 0.88)
                self.ctx.set_line_width(0.7)
                self.ctx.move_to(MARGIN_LEFT, self.y)
                self.ctx.line_to(PAGE_WIDTH - MARGIN_RIGHT, self.y)
                self.ctx.stroke()
                self.y += 6.0
            elif blk.kind == "para":
                self._render_paragraph(blk.text)
            elif blk.kind == "list_item":
                self._render_list_item(blk.bullet, blk.text, blk.indent)
            elif blk.kind == "code":
                self._render_code_block(blk.code_lines, blk.code_lang)
            elif blk.kind == "table":
                self._render_table(blk.table_headers, blk.table_rows)

    def _render_h1(self, title: str) -> None:
        clean_t = clean_latex_math(title.replace("`", ""))
        lay, h = self._create_layout(
            clean_t, "DejaVu Sans Bold 15", CONTENT_WIDTH - 24.0, is_markup=False
        )
        box_h = h + 20.0
        self.ensure_space(box_h + 12.0)

        # Navy chapter banner
        self.ctx.set_source_rgb(0.07, 0.16, 0.30)
        self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, box_h)
        self.ctx.fill()

        # Left accent stripe
        self.ctx.set_source_rgb(0.18, 0.60, 0.90)
        self.ctx.rectangle(MARGIN_LEFT, self.y, 5.0, box_h)
        self.ctx.fill()

        self.ctx.set_source_rgb(1.0, 1.0, 1.0)
        self.ctx.move_to(MARGIN_LEFT + 14.0, self.y + 10.0)
        _show_pango_layout(self.ctx, lay)
        self.y += box_h + 14.0

    def _render_h2(self, title: str) -> None:
        markup = inline_md_to_pango(title)
        lay, h = self._create_layout(markup, "DejaVu Sans Bold 12", CONTENT_WIDTH, is_markup=True)
        self.ensure_space(h + 26.0)
        self.y += 8.0
        self.ctx.set_source_rgb(0.09, 0.22, 0.40)
        self.ctx.move_to(MARGIN_LEFT, self.y)
        _show_pango_layout(self.ctx, lay)
        self.y += h + 3.0

        # Accent underline
        self.ctx.set_source_rgb(0.16, 0.45, 0.72)
        self.ctx.set_line_width(1.2)
        self.ctx.move_to(MARGIN_LEFT, self.y)
        self.ctx.line_to(PAGE_WIDTH - MARGIN_RIGHT, self.y)
        self.ctx.stroke()
        self.y += 8.0

    def _render_h3(self, title: str) -> None:
        markup = inline_md_to_pango(title)
        lay, h = self._create_layout(markup, "DejaVu Sans Bold 10.2", CONTENT_WIDTH, is_markup=True)
        self.ensure_space(h + 18.0)
        self.y += 5.0
        self.ctx.set_source_rgb(0.12, 0.26, 0.45)
        self.ctx.move_to(MARGIN_LEFT, self.y)
        _show_pango_layout(self.ctx, lay)
        self.y += h + 5.0

    def _render_h4(self, title: str) -> None:
        markup = inline_md_to_pango(title)
        lay, h = self._create_layout(markup, "DejaVu Sans Bold 9.2", CONTENT_WIDTH, is_markup=True)
        self.ensure_space(h + 14.0)
        self.y += 3.0
        self.ctx.set_source_rgb(0.18, 0.30, 0.48)
        self.ctx.move_to(MARGIN_LEFT, self.y)
        _show_pango_layout(self.ctx, lay)
        self.y += h + 4.0

    def _render_paragraph(self, text: str) -> None:
        markup = inline_md_to_pango(text)
        lay, h = self._create_layout(markup, "DejaVu Sans 9.0", CONTENT_WIDTH, is_markup=True)
        self.ensure_space(min(h + 6.0, PAGE_HEIGHT - MARGIN_TOP - MARGIN_BOTTOM - 10.0))
        self.ctx.set_source_rgb(0.12, 0.14, 0.17)
        self.ctx.move_to(MARGIN_LEFT, self.y)
        _show_pango_layout(self.ctx, lay)
        self.y += h + 6.5

    def _render_list_item(self, bullet: str, text: str, indent: int) -> None:
        indent_px = 10.0 + indent * 14.0
        bullet_w = 16.0
        avail_w = CONTENT_WIDTH - indent_px - bullet_w
        markup = inline_md_to_pango(text)
        lay, h = self._create_layout(markup, "DejaVu Sans 8.8", avail_w, is_markup=True)
        self.ensure_space(min(h + 4.0, PAGE_HEIGHT - MARGIN_TOP - MARGIN_BOTTOM - 10.0))

        b_lay, _ = self._create_layout(bullet, "DejaVu Sans Bold 8.5", bullet_w, is_markup=False)
        self.ctx.set_source_rgb(0.14, 0.34, 0.58)
        self.ctx.move_to(MARGIN_LEFT + indent_px, self.y)
        _show_pango_layout(self.ctx, b_lay)

        self.ctx.set_source_rgb(0.12, 0.14, 0.17)
        self.ctx.move_to(MARGIN_LEFT + indent_px + bullet_w, self.y)
        _show_pango_layout(self.ctx, lay)
        self.y += h + 4.0

    def _render_code_block(self, code_lines: List[str], lang: str) -> None:
        if not code_lines:
            return
        max_len = max((len(ln) for ln in code_lines), default=0)
        if max_len > 102:
            font_str = "DejaVu Sans Mono 6.5"
        elif max_len > 88:
            font_str = "DejaVu Sans Mono 7.0"
        else:
            font_str = "DejaVu Sans Mono 7.6"

        # Slice long code blocks into chunks so they never clip across page boundaries
        chunk_size = 34
        idx = 0
        total_lines = len(code_lines)

        while idx < total_lines:
            # Estimate how many lines fit in remaining page space
            avail_h = (PAGE_HEIGHT - MARGIN_BOTTOM) - self.y
            if avail_h < 55.0:
                self.new_page(draw_chrome=True)
                avail_h = (PAGE_HEIGHT - MARGIN_BOTTOM) - self.y

            approx_lines = max(4, min(chunk_size, int((avail_h - 18.0) / 10.5)))
            sub_lines = code_lines[idx : idx + approx_lines]
            chunk_text = "\n".join(sub_lines)

            lay, h = self._create_layout(
                chunk_text, font_str, CONTENT_WIDTH - 16.0, is_markup=False, line_spacing=1.08
            )
            box_h = h + 12.0

            if self.y + box_h > (PAGE_HEIGHT - MARGIN_BOTTOM) and len(sub_lines) > 4:
                # Shrink chunk to fit or start on fresh page
                if idx == 0 or avail_h < 120.0:
                    self.new_page(draw_chrome=True)
                else:
                    half = max(3, len(sub_lines) // 2)
                    sub_lines = code_lines[idx : idx + half]
                    chunk_text = "\n".join(sub_lines)
                    lay, h = self._create_layout(
                        chunk_text,
                        font_str,
                        CONTENT_WIDTH - 16.0,
                        is_markup=False,
                        line_spacing=1.08,
                    )
                    box_h = h + 12.0

            # Draw light gray background box + left accent border
            self.ctx.set_source_rgb(0.955, 0.965, 0.98)
            self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, box_h)
            self.ctx.fill()

            self.ctx.set_source_rgb(0.80, 0.84, 0.90)
            self.ctx.set_line_width(0.6)
            self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, box_h)
            self.ctx.stroke()

            self.ctx.set_source_rgb(0.20, 0.45, 0.72)
            self.ctx.rectangle(MARGIN_LEFT, self.y, 2.8, box_h)
            self.ctx.fill()

            self.ctx.set_source_rgb(0.10, 0.14, 0.20)
            self.ctx.move_to(MARGIN_LEFT + 8.0, self.y + 6.0)
            _show_pango_layout(self.ctx, lay)

            self.y += box_h + 6.0
            idx += len(sub_lines)

    def _compute_column_widths(
        self, headers: List[str], rows: List[List[str]]
    ) -> List[float]:
        num_cols = len(headers)
        if num_cols == 0:
            return []
        if num_cols == 1:
            return [CONTENT_WIDTH]

        # Weight columns by square root of maximum content length so wide description columns
        # get proportional room while narrow register/hex columns stay compact.
        weights: List[float] = []
        for c in range(num_cols):
            max_chars = len(re.sub(r"[`*_]", "", headers[c]))
            for r in rows[:30]:
                if c < len(r):
                    clen = len(re.sub(r"[`*_]", "", r[c]))
                    if clen > max_chars:
                        max_chars = clen
            weights.append(max(7.0, math.sqrt(max(4, max_chars)) * 4.5))

        total_w = sum(weights)
        min_col_w = max(36.0, min(62.0, CONTENT_WIDTH / (num_cols * 1.9)))
        col_widths = [max(min_col_w, (w / total_w) * CONTENT_WIDTH) for w in weights]

        # Normalize to exact CONTENT_WIDTH
        scale = CONTENT_WIDTH / sum(col_widths)
        return [w * scale for w in col_widths]

    def _render_table(self, headers: List[str], rows: List[List[str]]) -> None:
        num_cols = len(headers)
        if num_cols == 0:
            return

        col_widths = self._compute_column_widths(headers, rows)
        font_size = 7.8 if num_cols <= 4 else (7.2 if num_cols <= 6 else 6.6)
        hdr_font = f"DejaVu Sans Bold {font_size}"
        cell_font = f"DejaVu Sans {font_size}"
        pad_x = 4.5
        pad_y = 4.0

        def measure_row(cells: List[str], is_header: bool) -> Tuple[List[Pango.Layout], float]:
            layouts: List[Pango.Layout] = []
            max_h = 10.0
            for c_idx in range(num_cols):
                raw_txt = cells[c_idx] if c_idx < len(cells) else ""
                if is_header:
                    clean_h = clean_latex_math(raw_txt.replace("`", "").replace("**", ""))
                    lay, h = self._create_layout(
                        html.escape(clean_h),
                        hdr_font,
                        max(20.0, col_widths[c_idx] - 2 * pad_x),
                        is_markup=True,
                        line_spacing=1.08,
                    )
                else:
                    markup = inline_md_to_pango(raw_txt)
                    lay, h = self._create_layout(
                        markup,
                        cell_font,
                        max(20.0, col_widths[c_idx] - 2 * pad_x),
                        is_markup=True,
                        line_spacing=1.08,
                    )
                layouts.append(lay)
                if h > max_h:
                    max_h = h
            return layouts, max_h + 2 * pad_y

        def draw_header_row() -> float:
            hdr_layouts, hdr_h = measure_row(headers, is_header=True)
            self.ctx.set_source_rgb(0.11, 0.23, 0.39)
            self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, hdr_h)
            self.ctx.fill()

            x_pos = MARGIN_LEFT
            for c_idx, lay in enumerate(hdr_layouts):
                w = col_widths[c_idx]
                self.ctx.set_source_rgb(0.75, 0.80, 0.88)
                self.ctx.set_line_width(0.5)
                self.ctx.rectangle(x_pos, self.y, w, hdr_h)
                self.ctx.stroke()

                self.ctx.set_source_rgb(1.0, 1.0, 1.0)
                self.ctx.move_to(x_pos + pad_x, self.y + pad_y)
                _show_pango_layout(self.ctx, lay)
                x_pos += w

            self.y += hdr_h
            return hdr_h

        # Ensure space for header + first row
        _, hdr_h_est = measure_row(headers, is_header=True)
        first_row_h_est = 20.0
        if rows:
            _, first_row_h_est = measure_row(rows[0], is_header=False)
        self.ensure_space(min(hdr_h_est + first_row_h_est + 8.0, 140.0))

        self.y += 3.0
        draw_header_row()

        for r_idx, row in enumerate(rows):
            row_layouts, row_h = measure_row(row, is_header=False)
            if self.y + row_h > (PAGE_HEIGHT - MARGIN_BOTTOM):
                self.new_page(draw_chrome=True)
                draw_header_row()

            # Alternating row background
            if r_idx % 2 == 1:
                self.ctx.set_source_rgb(0.96, 0.975, 0.99)
            else:
                self.ctx.set_source_rgb(1.0, 1.0, 1.0)
            self.ctx.rectangle(MARGIN_LEFT, self.y, CONTENT_WIDTH, row_h)
            self.ctx.fill()

            x_pos = MARGIN_LEFT
            for c_idx, lay in enumerate(row_layouts):
                w = col_widths[c_idx]
                self.ctx.set_source_rgb(0.78, 0.82, 0.88)
                self.ctx.set_line_width(0.45)
                self.ctx.rectangle(x_pos, self.y, w, row_h)
                self.ctx.stroke()

                self.ctx.set_source_rgb(0.12, 0.14, 0.18)
                self.ctx.move_to(x_pos + pad_x, self.y + pad_y)
                _show_pango_layout(self.ctx, lay)
                x_pos += w

            self.y += row_h

        self.y += 8.0

    def finish(self) -> int:
        self.surface.finish()
        return self.page_num


def build_pdf_native(
    chapters: List[Tuple[str, str]], toc: List[TocEntry], out_pdf: Path
) -> int:
    renderer = PdfBookRenderer(out_pdf)
    renderer.render_cover_page()
    renderer.render_toc_pages(toc)

    for _fname, content in chapters:
        blocks = parse_markdown_blocks(content)
        renderer.render_chapter_blocks(blocks)

    return renderer.finish()


def build_pdf_pandoc(out_md: Path, out_pdf: Path) -> None:
    pandoc_bin = shutil.which("pandoc")
    if not pandoc_bin:
        raise RuntimeError("pandoc is not installed; use --engine cairo (default).")
    cmd = [
        pandoc_bin,
        str(out_md),
        "-o",
        str(out_pdf),
        "--toc",
        "--toc-depth=2",
    ]
    subprocess.run(cmd, check=True)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build the unified Markdown and PDF specification book for the 4-CU RISC-V GPGPU."
    )
    parser.add_argument(
        "--spec-dir",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "docs" / "spec_book",
        help="Directory containing the 6 chapter Markdown files.",
    )
    parser.add_argument(
        "--engine",
        choices=["cairo", "pandoc"],
        default="cairo",
        help="PDF rendering engine (default: cairo via PangoCairo).",
    )
    args = parser.parse_args()

    spec_dir: Path = args.spec_dir.resolve()
    if not spec_dir.is_dir():
        print(f"ERROR: Spec directory not found: {spec_dir}", file=sys.stderr)
        return 1

    chapters: List[Tuple[str, str]] = []
    for fname in CHAPTER_FILES:
        fpath = spec_dir / fname
        if not fpath.is_file():
            print(f"ERROR: Missing chapter file: {fpath}", file=sys.stderr)
            return 1
        chapters.append((fname, fpath.read_text(encoding="utf-8")))

    out_md = spec_dir / "RISCV_4CU_GPGPU_Complete_Specification.md"
    out_pdf = spec_dir / "RISCV_4CU_GPGPU_Complete_Specification.pdf"

    toc = extract_toc_entries(chapters)
    total_md_lines = build_combined_markdown(chapters, toc, out_md)
    md_size_kb = out_md.stat().st_size / 1024.0
    print(f"[1/2] Generated Unified Markdown: {out_md} ({total_md_lines} lines, {md_size_kb:.1f} KiB)")

    if args.engine == "pandoc":
        build_pdf_pandoc(out_md, out_pdf)
        pdf_size_kb = out_pdf.stat().st_size / 1024.0
        print(f"[2/2] Generated PDF via pandoc: {out_pdf} ({pdf_size_kb:.1f} KiB)")
    else:
        total_pages = build_pdf_native(chapters, toc, out_pdf)
        pdf_size_kb = out_pdf.stat().st_size / 1024.0
        print(
            f"[2/2] Generated Typeset PDF via Cairo+Pango: {out_pdf} "
            f"({total_pages} pages, {pdf_size_kb:.1f} KiB)"
        )

    return 0


if __name__ == "__main__":
    sys.exit(main())
