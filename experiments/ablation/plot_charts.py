"""Generate publication-grade Chinese PNG charts for the MO SmartFire V2 Ablation Study.

Uses Pillow (2x supersampled Lanczos downsampling) with Windows Microsoft YaHei fonts
so Chinese text renders crisply without requiring matplotlib.
"""

from __future__ import annotations

from pathlib import Path
from typing import Dict, List, Tuple

import pandas as pd
from PIL import Image, ImageDraw, ImageFont

FONT_REG_PATH = r"C:\Windows\Fonts\msyh.ttc"
FONT_BOLD_PATH = r"C:\Windows\Fonts\msyhbd.ttc"

# Color palette (clean modern editorial theme)
BG_COLOR = (250, 251, 253)
CARD_BG = (255, 255, 255)
TEXT_DARK = (26, 32, 44)
TEXT_MUTED = (95, 108, 128)
GRID_COLOR = (226, 232, 240)
AXIS_COLOR = (100, 116, 139)

CAT_COLORS: Dict[str, Tuple[int, int, int]] = {
    "核心评分": (37, 99, 235),     # Cobalt Blue
    "调度防抖": (14, 165, 233),    # Sky Cyan
    "AOE 与友伤": (234, 88, 12),   # Warm Orange
    "MO 特色": (124, 58, 237),     # Royal Purple
}


def load_font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont:
    path = FONT_BOLD_PATH if bold else FONT_REG_PATH
    return ImageFont.truetype(path, size)


def text_size(draw: ImageDraw.ImageDraw, text: str, font: ImageFont.FreeTypeFont) -> Tuple[int, int]:
    bbox = draw.textbbox((0, 0), text, font=font)
    return bbox[2] - bbox[0], bbox[3] - bbox[1]


def draw_text_centered(draw: ImageDraw.ImageDraw, cx: float, cy: float, text: str, font, fill) -> None:
    w, h = text_size(draw, text, font)
    draw.text((cx - w / 2, cy - h / 2 - 2), text, font=font, fill=fill)


def draw_text_right(draw: ImageDraw.ImageDraw, rx: float, cy: float, text: str, font, fill) -> None:
    w, h = text_size(draw, text, font)
    draw.text((rx - w, cy - h / 2 - 2), text, font=font, fill=fill)


def draw_text_left(draw: ImageDraw.ImageDraw, lx: float, cy: float, text: str, font, fill) -> None:
    _, h = text_size(draw, text, font)
    draw.text((lx, cy - h / 2 - 2), text, font=font, fill=fill)


def lerp_color(c1: Tuple[int, int, int], c2: Tuple[int, int, int], t: float) -> Tuple[int, int, int]:
    t = max(0.0, min(1.0, t))
    return (
        int(c1[0] + (c2[0] - c1[0]) * t),
        int(c1[1] + (c2[1] - c1[1]) * t),
        int(c1[2] + (c2[2] - c1[2]) * t),
    )


def save_supersampled(img: Image.Image, out_path: Path, scale: int = 2) -> None:
    w, h = img.size
    out = img.resize((w // scale, h // scale), Image.Resampling.LANCZOS)
    out.save(out_path, format="PNG", optimize=True)


# ============================================================================
# Figure 1: LOO Marginal Contribution Bar Chart (with 95% CI & Significance)
# ============================================================================

def plot_fig1_loo_contribution(ov_all: pd.DataFrame, out_path: Path) -> None:
    S = 2
    W, H = 1500 * S, 860 * S
    img = Image.new("RGB", (W, H), BG_COLOR)
    d = ImageDraw.Draw(img)

    f_title = load_font(28 * S, bold=True)
    f_sub = load_font(15 * S)
    f_label = load_font(15 * S, bold=True)
    f_val = load_font(13 * S, bold=True)
    f_axis = load_font(13 * S)
    f_leg = load_font(14 * S)

    # Header
    d.text((52 * S, 28 * S), "图 1：求解器各模块单点剔除（LOO）边际经济贡献排行榜", font=f_title, fill=TEXT_DARK)
    d.text(
        (52 * S, 68 * S),
        "指标定义：边际贡献 = 完整版 V2 净经济 − 剔除该模块后的净经济（全 8 场景 n=240 局配对均值，误差线为 10,000 次 Bootstrap 95% 置信区间）",
        font=f_sub,
        fill=TEXT_MUTED,
    )

    # Legend
    lx = 52 * S
    ly = 104 * S
    for cat, col in CAT_COLORS.items():
        d.rounded_rectangle([lx, ly, lx + 20 * S, ly + 16 * S], radius=4 * S, fill=col)
        d.text((lx + 28 * S, ly - 2 * S), cat, font=f_leg, fill=TEXT_DARK)
        tw, _ = text_size(d, cat, f_leg)
        lx += tw + 56 * S
    sig_note = "显著性 (Wilcoxon 配对检验):  *** p<0.001   ** p<0.01   * p<0.05   ns 不显著"
    draw_text_right(d, W - 52 * S, ly + 8 * S, sig_note, f_axis, TEXT_MUTED)

    loo = ov_all[ov_all["group"] == "loo"].sort_values("econ_contrib_mean", ascending=False).reset_index(drop=True)

    # Plot area
    px0, py0 = 260 * S, 145 * S
    px1, py1 = 1230 * S, 775 * S
    d.rounded_rectangle([px0 - 10 * S, py0 - 10 * S, W - 40 * S, py1 + 48 * S], radius=12 * S, fill=CARD_BG, outline=GRID_COLOR, width=S)

    x_min, x_max = -500.0, 9200.0

    def x_of(val: float) -> float:
        return px0 + (val - x_min) / (x_max - x_min) * (px1 - px0)

    # Vertical grid lines
    for tick in [0, 1000, 2000, 3000, 4000, 5000, 6000, 7000, 8000, 9000]:
        tx = x_of(tick)
        col = AXIS_COLOR if tick == 0 else GRID_COLOR
        w_line = 2 * S if tick == 0 else S
        d.line([(tx, py0), (tx, py1)], fill=col, width=w_line)
        draw_text_centered(d, tx, py1 + 22 * S, f"{tick:+d}" if tick > 0 else "0", f_axis, TEXT_MUTED)

    draw_text_centered(d, (px0 + px1) / 2, py1 + 42 * S, "单局平均净经济贡献（资金 Credits，越高说明该模块越关键）", f_axis, TEXT_MUTED)

    # Right column header for WinRate drop
    win_col_x = 1360 * S
    draw_text_centered(d, win_col_x, py0 - 18 * S, "剔除后胜率跌幅", f_axis, TEXT_MUTED)

    n_rows = len(loo)
    row_h = (py1 - py0) / n_rows
    bar_h = row_h * 0.56

    for idx, r in loo.iterrows():
        cy = py0 + (idx + 0.5) * row_h
        col = CAT_COLORS.get(r["module_category"], (100, 116, 139))
        val = float(r["econ_contrib_mean"])
        lo = float(r["econ_contrib_ci_lo"])
        hi = float(r["econ_contrib_ci_hi"])

        # Zebra stripe
        if idx % 2 == 1:
            d.rectangle([px0, cy - row_h / 2, W - 45 * S, cy + row_h / 2], fill=(248, 250, 252))

        # Left label
        draw_text_right(d, px0 - 16 * S, cy, f"{idx + 1}. {r['short_label']}", f_label, TEXT_DARK)

        # Bar
        bx0 = x_of(0.0)
        bx1 = x_of(val)
        if bx1 >= bx0:
            d.rounded_rectangle([bx0, cy - bar_h / 2, max(bx1, bx0 + 4 * S), cy + bar_h / 2], radius=5 * S, fill=col)
        else:
            d.rounded_rectangle([bx1, cy - bar_h / 2, bx0, cy + bar_h / 2], radius=5 * S, fill=(220, 38, 38))

        # 95% CI error bar
        ex0, ex1 = x_of(lo), x_of(hi)
        d.line([(ex0, cy), (ex1, cy)], fill=TEXT_DARK, width=2 * S)
        cap = 6 * S
        d.line([(ex0, cy - cap), (ex0, cy + cap)], fill=TEXT_DARK, width=2 * S)
        d.line([(ex1, cy - cap), (ex1, cy + cap)], fill=TEXT_DARK, width=2 * S)

        # Value & significance text
        sig = r["sig"]
        txt = f"{val:+.0f}  {sig}"
        draw_text_left(d, max(bx1, ex1) + 10 * S, cy, txt, f_val, col if sig != "ns" else TEXT_MUTED)

        # Win rate drop badge on right
        wd = float(r["win_contrib_pp"])
        if wd >= 10.0:
            bg_b, fg_b = (254, 226, 226), (185, 28, 28)
        elif wd >= 3.0:
            bg_b, fg_b = (255, 237, 213), (194, 65, 12)
        elif wd > 0.05:
            bg_b, fg_b = (224, 242, 254), (3, 105, 161)
        else:
            bg_b, fg_b = (241, 245, 249), TEXT_MUTED
        badge_txt = f"-{wd:.1f}%" if wd > 0.05 else "0.0%"
        d.rounded_rectangle([win_col_x - 46 * S, cy - 14 * S, win_col_x + 46 * S, cy + 14 * S], radius=8 * S, fill=bg_b)
        draw_text_centered(d, win_col_x, cy, badge_txt, f_val, fg_b)

    save_supersampled(img, out_path, S)


# ============================================================================
# Figure 2: Cumulative Ablation Ladder (L0 Vanilla -> L7 Full V2)
# ============================================================================

def plot_fig2_cumulative_ladder(ov_all: pd.DataFrame, out_path: Path) -> None:
    S = 2
    W, H = 1520 * S, 840 * S
    img = Image.new("RGB", (W, H), BG_COLOR)
    d = ImageDraw.Draw(img)

    f_title = load_font(28 * S, bold=True)
    f_sub = load_font(15 * S)
    f_label = load_font(13 * S, bold=True)
    f_val = load_font(13 * S, bold=True)
    f_axis = load_font(13 * S)
    f_note = load_font(13 * S, bold=True)

    d.text((52 * S, 28 * S), "图 2：渐进叠加消融（Cumulative Ablation）战斗力成长阶梯", font=f_title, fill=TEXT_DARK)
    d.text(
        (52 * S, 68 * S),
        "从原版就近索敌（L0）逐层叠加模块至完整版 SmartFire V2（L7），展示各阶段净经济（柱）与综合胜率（线）的跃升轨迹（n=240 局/阶段）",
        font=f_sub,
        fill=TEXT_MUTED,
    )

    order = [
        ("VanillaNearest", "L0\n原版就近"),
        ("Cum_L1_LanchesterBase", "L1\n基础兰彻斯特"),
        ("Cum_L2_PlusVerses", "L2\n+护甲克制"),
        ("Cum_L3_PlusFocusOverkill", "L3\n+虚拟血量/排序"),
        ("Cum_L4_PlusInflight", "L4\n+在飞账本"),
        ("Cum_L5_PlusAoeFF", "L5\n+AOE/友伤"),
        ("Cum_L6_PlusSemanticsSpecial", "L6\n+语义/特种"),
        ("Full_V2", "L7\n完整 V2\n(+LOS/防抖)"),
    ]
    row_map = {r["variant_key"]: r for _, r in ov_all.iterrows()}

    px0, py0 = 120 * S, 150 * S
    px1, py1 = 1380 * S, 695 * S
    d.rounded_rectangle([px0 - 65 * S, py0 - 25 * S, px1 + 75 * S, py1 + 115 * S], radius=12 * S, fill=CARD_BG, outline=GRID_COLOR, width=S)

    # Legend
    lx = px0
    ly = 112 * S
    d.rounded_rectangle([lx, ly, lx + 22 * S, ly + 14 * S], radius=3 * S, fill=(59, 130, 246))
    d.text((lx + 30 * S, ly - 2 * S), "正向净经济 (Credits)", font=f_axis, fill=TEXT_DARK)
    d.rounded_rectangle([lx + 210 * S, ly, lx + 232 * S, ly + 14 * S], radius=3 * S, fill=(239, 68, 68))
    d.text((lx + 240 * S, ly - 2 * S), "负向净经济（无 AllocHp 负优化陷阱）", font=f_axis, fill=TEXT_DARK)
    d.line([(lx + 530 * S, ly + 7 * S), (lx + 565 * S, ly + 7 * S)], fill=(234, 88, 12), width=4 * S)
    d.ellipse([lx + 542 * S, ly + 1 * S, lx + 554 * S, ly + 13 * S], fill=(234, 88, 12))
    d.text((lx + 574 * S, ly - 2 * S), "全场景综合胜率 (%)", font=f_axis, fill=TEXT_DARK)

    y_econ_min, y_econ_max = -6000.0, 12500.0

    def y_econ(v: float) -> float:
        return py1 - (v - y_econ_min) / (y_econ_max - y_econ_min) * (py1 - py0)

    def y_win(pct: float) -> float:
        return py1 - (pct / 100.0) * (py1 - py0)

    # Horizontal grid lines (Economy left axis)
    for tick in [-6000, -4000, -2000, 0, 2000, 4000, 6000, 8000, 10000, 12000]:
        ty = y_econ(tick)
        col = AXIS_COLOR if tick == 0 else GRID_COLOR
        d.line([(px0, ty), (px1, ty)], fill=col, width=2 * S if tick == 0 else S)
        draw_text_right(d, px0 - 12 * S, ty, f"{tick:+d}" if tick != 0 else "0", f_axis, TEXT_MUTED)

    # Right axis (Win Rate 0~100%)
    for pct in [0, 20, 40, 60, 80, 100]:
        ty = y_win(pct)
        draw_text_left(d, px1 + 12 * S, ty, f"{pct}%", f_axis, (194, 65, 12))

    # Bars & line points
    n = len(order)
    step = (px1 - px0) / n
    bar_w = step * 0.48
    pts = []

    zero_y = y_econ(0.0)
    for i, (key, lbl) in enumerate(order):
        r = row_map[key]
        cx = px0 + (i + 0.5) * step
        econ = float(r["avg_net_econ"])
        wr = float(r["win_rate_pct"])

        by = y_econ(econ)
        if econ >= 0:
            fill_c = (37, 99, 235) if key == "Full_V2" else (96, 165, 250)
            d.rounded_rectangle([cx - bar_w / 2, by, cx + bar_w / 2, zero_y], radius=6 * S, fill=fill_c)
            draw_text_centered(d, cx, by - 16 * S, f"{econ:+.0f}", f_val, (30, 64, 175))
        else:
            fill_c = (148, 163, 184) if key == "VanillaNearest" else (248, 113, 113)
            d.rounded_rectangle([cx - bar_w / 2, zero_y, cx + bar_w / 2, by], radius=6 * S, fill=fill_c)
            draw_text_centered(d, cx, by + 16 * S, f"{econ:+.0f}", f_val, (185, 28, 28) if key != "VanillaNearest" else TEXT_MUTED)

        pts.append((cx, y_win(wr), wr))

        # X-axis multi-line label
        lines = lbl.split("\n")
        for li, line in enumerate(lines):
            draw_text_centered(d, cx, py1 + 26 * S + li * 20 * S, line, f_label if li == 0 else f_axis, TEXT_DARK)

    # Line chart overlay
    for i in range(len(pts) - 1):
        d.line([(pts[i][0], pts[i][1]), (pts[i + 1][0], pts[i + 1][1])], fill=(234, 88, 12), width=4 * S)
    for i, (cx, wy, wr) in enumerate(pts):
        rad = 7 * S
        d.ellipse([cx - rad, wy - rad, cx + rad, wy + rad], fill=(255, 255, 255), outline=(234, 88, 12), width=3 * S)
        tx, ty = cx, wy - 24 * S
        if i == 2:
            tx = cx - 22 * S
        draw_text_centered(d, tx, ty, f"{wr:.1f}%", f_val, (194, 65, 12))

    # Callout annotations for the 2 big structural insights
    # Callout 1: L1/L2 trap (place neatly in whitespace above L1/L2)
    c1x = px0 + 1.5 * step
    c1y = y_econ(3400)
    d.rounded_rectangle([c1x - 150 * S, c1y - 17 * S, c1x + 150 * S, c1y + 17 * S], radius=8 * S, fill=(254, 242, 242), outline=(248, 113, 113), width=S)
    draw_text_centered(d, c1x, c1y, "无 AllocHp 陷阱：全局集火反而扎堆鞭尸!", f_note, (185, 28, 28))

    # Callout 2: L3 leap
    c2x = px0 + 3.0 * step
    c2y = y_win(77.5) - 62 * S
    d.rounded_rectangle([c2x - 125 * S, c2y - 16 * S, c2x + 125 * S, c2y + 16 * S], radius=8 * S, fill=(239, 246, 255), outline=(96, 165, 250), width=S)
    draw_text_centered(d, c2x, c2y, "第一跃升：胜率 +42.1pp / 经济 +9,663", f_note, (29, 78, 216))

    save_supersampled(img, out_path, S)


# ============================================================================
# Figure 3: Module x Scenario Contribution Heatmap
# ============================================================================

def plot_fig3_scenario_heatmap(ov_all: pd.DataFrame, sc_df: pd.DataFrame, out_path: Path) -> None:
    S = 2
    W, H = 1560 * S, 900 * S
    img = Image.new("RGB", (W, H), BG_COLOR)
    d = ImageDraw.Draw(img)

    f_title = load_font(28 * S, bold=True)
    f_sub = load_font(15 * S)
    f_hdr = load_font(13 * S, bold=True)
    f_row = load_font(14 * S, bold=True)
    f_cell = load_font(13 * S, bold=True)
    f_small = load_font(12 * S)

    d.text((52 * S, 26 * S), "图 3：模块 × 场景边际经济贡献热力矩阵（定位各模块的“主战场”）", font=f_title, fill=TEXT_DARK)
    d.text(
        (52 * S, 66 * S),
        "每格数值为 Full_V2 − 剔除该模块后的单局净经济差（Credits，n=30 局/格）；蓝色越深表示该模块在此场景越关键，淡红表示存在轻度保守溢伤",
        font=f_sub,
        fill=TEXT_MUTED,
    )

    loo_order = ov_all[ov_all["group"] == "loo"].sort_values("econ_contrib_mean", ascending=False)
    scens = [
        ("S1_ArmorSkirmish", "S1\n装甲会战"),
        ("S2_MixedArms_AOE", "S2\n合成+AOE"),
        ("S3_SuicideRush", "S3\n自爆冲锋"),
        ("S4_SpecialSynergy", "S4\n特种协同"),
        ("S5_CliffStandoff", "S5\n悬崖高地"),
        ("S6_HostageRescue", "S6\n心控人质"),
        ("S7_ArmorCounter_Bld", "S7\n异甲克制"),
        ("S8_MeleeFF_SlowTurn", "S8\n绞肉友伤"),
    ]
    piv = sc_df.pivot(index="variant_key", columns="scenario_name", values="econ_contrib_mean")
    piv_sig = sc_df.pivot(index="variant_key", columns="scenario_name", values="sig")

    gx0, gy0 = 235 * S, 165 * S
    gx1, gy1 = 1500 * S, 825 * S
    n_rows = len(loo_order)
    n_cols = len(scens)
    cw = (gx1 - gx0) / n_cols
    rh = (gy1 - gy0) / n_rows

    # Group headers: Core S1~S5 vs Stress S6~S8
    core_x1 = gx0 + 5 * cw
    d.rounded_rectangle([gx0 + 4 * S, 102 * S, core_x1 - 6 * S, 126 * S], radius=6 * S, fill=(219, 234, 254))
    draw_text_centered(d, (gx0 + core_x1) / 2, 114 * S, "原版核心基准套件（Core S1 ~ S5，与 C++ 源码 100% 同构）", f_small, (30, 64, 175))
    d.rounded_rectangle([core_x1 + 6 * S, 102 * S, gx1 - 4 * S, 126 * S], radius=6 * S, fill=(243, 232, 255))
    draw_text_centered(d, (core_x1 + gx1) / 2, 114 * S, "扩展压力套件（Stress S6 ~ S8）", f_small, (107, 33, 168))

    # Column headers
    for ci, (_, title) in enumerate(scens):
        cx = gx0 + (ci + 0.5) * cw
        lines = title.split("\n")
        draw_text_centered(d, cx, 142 * S, lines[0], f_hdr, TEXT_DARK)
        draw_text_centered(d, cx, 158 * S, lines[1], f_small, TEXT_MUTED)

    # Cells
    for ri, (_, r) in enumerate(loo_order.iterrows()):
        vkey = r["variant_key"]
        cy = gy0 + (ri + 0.5) * rh
        draw_text_right(d, gx0 - 16 * S, cy, r["short_label"], f_row, TEXT_DARK)
        for ci, (sname, _) in enumerate(scens):
            val = float(piv.loc[vkey, sname])
            sig = str(piv_sig.loc[vkey, sname])
            x0 = gx0 + ci * cw + 3 * S
            y0 = gy0 + ri * rh + 3 * S
            x1 = gx0 + (ci + 1) * cw - 3 * S
            y1 = gy0 + (ri + 1) * rh - 3 * S

            if abs(val) < 10.0:
                bg = (248, 250, 252)
                fg = (148, 163, 184)
            elif val > 0:
                # Non-linear sqrt scaling so both +500 and +19000 are visually distinguishable
                t = min(1.0, (val / 16000.0) ** 0.48)
                bg = lerp_color((239, 246, 255), (29, 78, 216), t)
                fg = (255, 255, 255) if t > 0.55 else TEXT_DARK
            else:
                t = min(1.0, (abs(val) / 3000.0) ** 0.6)
                bg = lerp_color((254, 242, 242), (220, 38, 38), t * 0.7)
                fg = (255, 255, 255) if t > 0.7 else (153, 27, 27)

            d.rounded_rectangle([x0, y0, x1, y1], radius=6 * S, fill=bg, outline=GRID_COLOR, width=S)
            val_txt = "0" if abs(val) < 1.0 else f"{val:+.0f}"
            if sig != "ns" and abs(val) >= 1.0:
                val_txt += f" {sig}"
            draw_text_centered(d, (x0 + x1) / 2, (y0 + y1) / 2, val_txt, f_cell, fg)

    # Vertical dashed divider between Core S5 and Stress S6
    for y in range(int(gy0), int(gy1), 14 * S):
        d.line([(core_x1, y), (core_x1, min(y + 8 * S, gy1))], fill=(100, 116, 139), width=2 * S)

    # Colorbar legend at bottom
    by = 856 * S
    draw_text_left(d, gx0, by, "图例：", f_small, TEXT_MUTED)
    swatch_x = gx0 + 55 * S
    for label, col in [
        ("轻度负值 (保守溢伤)", (252, 165, 165)),
        ("无触发 / 0", (248, 250, 252)),
        ("中等正贡献 (+300~+1500)", (147, 197, 253)),
        ("强正贡献 (+2000~+8000)", (59, 130, 246)),
        ("决定胜负 (>+10000)", (29, 78, 216)),
    ]:
        d.rounded_rectangle([swatch_x, by - 8 * S, swatch_x + 22 * S, by + 8 * S], radius=4 * S, fill=col, outline=GRID_COLOR, width=S)
        d.text((swatch_x + 28 * S, by - 9 * S), label, font=f_small, fill=TEXT_DARK)
        tw, _ = text_size(d, label, f_small)
        swatch_x += tw + 52 * S

    save_supersampled(img, out_path, S)


# ============================================================================
# Figure 4: Core vs Stress Comparison & Quality Metrics (FF, Hostage, Retargets)
# ============================================================================

def plot_fig4_quality_and_suites(ov: pd.DataFrame, sc_df: pd.DataFrame, out_path: Path) -> None:
    S = 2
    W, H = 1540 * S, 800 * S
    img = Image.new("RGB", (W, H), BG_COLOR)
    d = ImageDraw.Draw(img)

    f_title = load_font(26 * S, bold=True)
    f_sub = load_font(14 * S)
    f_panel = load_font(18 * S, bold=True)
    f_label = load_font(13 * S, bold=True)
    f_axis = load_font(12 * S)
    f_val = load_font(12 * S, bold=True)

    d.text((48 * S, 24 * S), "图 4：基准/压力套件对照与关键战术安全指标（友伤、人质保护、切靶防抖）", font=f_title, fill=TEXT_DARK)
    d.text(
        (48 * S, 60 * S),
        "左图对比各模块在原版 Core (S1~S5) 与扩展 Stress (S6~S8) 下的经济贡献；右图展示三大典型安全与稳定性机制的实测降损效果",
        font=f_sub,
        fill=TEXT_MUTED,
    )

    # --- Left Panel: Core vs Stress Top Modules ---
    lp0, lpy0, lp1, lpy1 = 48 * S, 105 * S, 810 * S, 760 * S
    d.rounded_rectangle([lp0, lpy0, lp1, lpy1], radius=12 * S, fill=CARD_BG, outline=GRID_COLOR, width=S)
    d.text((lp0 + 24 * S, lpy0 + 18 * S), "A. 原版核心套件 (S1~S5) vs 压力套件 (S6~S8) 贡献对比", font=f_panel, fill=TEXT_DARK)

    # Legend
    d.rounded_rectangle([lp0 + 24 * S, lpy0 + 54 * S, lp0 + 44 * S, lpy0 + 68 * S], radius=3 * S, fill=(37, 99, 235))
    d.text((lp0 + 52 * S, lpy0 + 52 * S), "Core S1~S5 (n=150)", font=f_axis, fill=TEXT_DARK)
    d.rounded_rectangle([lp0 + 220 * S, lpy0 + 54 * S, lp0 + 240 * S, lpy0 + 68 * S], radius=3 * S, fill=(147, 51, 234))
    d.text((lp0 + 248 * S, lpy0 + 52 * S), "Stress S6~S8 (n=90)", font=f_axis, fill=TEXT_DARK)

    ov_core = ov[(ov["suite"] == "core") & (ov["group"] == "loo")].set_index("variant_key")
    ov_stress = ov[(ov["suite"] == "stress") & (ov["group"] == "loo")].set_index("variant_key")
    ov_all_loo = ov[(ov["suite"] == "all") & (ov["group"] == "loo")].sort_values("econ_contrib_mean", ascending=False)

    ax0, ay0, ax1, ay1 = lp0 + 145 * S, lpy0 + 88 * S, lp1 - 36 * S, lpy1 - 45 * S
    xmax = 11200.0
    xmin = -600.0

    def lx_of(v: float) -> float:
        return ax0 + (v - xmin) / (xmax - xmin) * (ax1 - ax0)

    for tick in [0, 2000, 4000, 6000, 8000, 10000]:
        tx = lx_of(tick)
        d.line([(tx, ay0), (tx, ay1)], fill=AXIS_COLOR if tick == 0 else GRID_COLOR, width=2 * S if tick == 0 else S)
        draw_text_centered(d, tx, ay1 + 18 * S, f"{tick:+d}" if tick > 0 else "0", f_axis, TEXT_MUTED)

    rh = (ay1 - ay0) / len(ov_all_loo)
    bh = rh * 0.34
    for i, (_, r) in enumerate(ov_all_loo.iterrows()):
        vk = r["variant_key"]
        cy = ay0 + (i + 0.5) * rh
        cv = float(ov_core.loc[vk, "econ_contrib_mean"])
        sv = float(ov_stress.loc[vk, "econ_contrib_mean"])
        draw_text_right(d, ax0 - 10 * S, cy, r["short_label"], f_label, TEXT_DARK)

        # Core bar (upper)
        x0 = lx_of(0)
        xc = lx_of(cv)
        d.rounded_rectangle([min(x0, xc), cy - bh - 1 * S, max(x0, xc), cy - 1 * S], radius=3 * S, fill=(37, 99, 235))
        if abs(cv) >= 150:
            draw_text_left(d, max(x0, xc) + 5 * S, cy - bh / 2 - 1 * S, f"{cv:+.0f}", f_axis, (30, 64, 175))
        # Stress bar (lower)
        xs = lx_of(sv)
        d.rounded_rectangle([min(x0, xs), cy + 1 * S, max(x0, xs), cy + bh + 1 * S], radius=3 * S, fill=(147, 51, 234))
        if abs(sv) >= 150:
            draw_text_left(d, max(x0, xs) + 5 * S, cy + bh / 2 + 1 * S, f"{sv:+.0f}", f_axis, (107, 33, 168))

    # --- Right Panel: 3 Stacked Mini-Charts for Tactical Safety & Stability ---
    rp0, rpy0, rp1, rpy1 = 835 * S, 105 * S, 1492 * S, 760 * S
    d.rounded_rectangle([rp0, rpy0, rp1, rpy1], radius=12 * S, fill=CARD_BG, outline=GRID_COLOR, width=S)
    d.text((rp0 + 24 * S, rpy0 + 18 * S), "B. 专项安全与稳定性指标实测对比", font=f_panel, fill=TEXT_DARK)

    def get_sc(vk: str, sname: str, col: str) -> float:
        sub = sc_df[(sc_df["variant_key"] == vk) & (sc_df["scenario_name"] == sname)]
        return float(sub.iloc[0][col])

    mini_charts = [
        (
            "① S8 贴身重炮友军误伤（越低越安全，HP）",
            [
                ("原版就近", get_sc("VanillaNearest", "S8_MeleeFF_SlowTurn", "avg_ff_dmg"), (239, 68, 68)),
                ("去友伤防护", get_sc("LOO_no_ff_guard", "S8_MeleeFF_SlowTurn", "avg_ff_dmg"), (249, 115, 22)),
                ("完整 V2", get_sc("Full_V2", "S8_MeleeFF_SlowTurn", "avg_ff_dmg"), (16, 185, 129)),
            ],
            3200.0,
            "{:.0f} HP",
        ),
        (
            "② S6 心控人质被我军误杀数（越低越安全，台/局）",
            [
                ("原版就近", get_sc("VanillaNearest", "S6_HostageRescue", "avg_hostages_killed"), (239, 68, 68)),
                ("去语义分级", get_sc("LOO_no_semantic_tiers", "S6_HostageRescue", "avg_hostages_killed"), (249, 115, 22)),
                ("完整 V2", get_sc("Full_V2", "S6_HostageRescue", "avg_hostages_killed"), (16, 185, 129)),
            ],
            8.0,
            "{:.2f} 台",
        ),
        (
            "③ 全 8 场景平均切靶次数（防抖收敛指标，次/局）",
            [
                ("去切靶防抖", float(ov[(ov["suite"] == "all") & (ov["variant_key"] == "LOO_no_anti_chatter")].iloc[0]["avg_retargets"]), (249, 115, 22)),
                ("去射手排序", float(ov[(ov["suite"] == "all") & (ov["variant_key"] == "LOO_no_shooter_sort")].iloc[0]["avg_retargets"]), (14, 165, 233)),
                ("完整 V2", float(ov[(ov["suite"] == "all") & (ov["variant_key"] == "Full_V2")].iloc[0]["avg_retargets"]), (37, 99, 235)),
            ],
            160.0,
            "{:.1f} 次",
        ),
    ]

    sub_h = (rpy1 - (rpy0 + 62 * S)) / 3.0
    for mi, (title, items, vmax, fmt) in enumerate(mini_charts):
        sy0 = rpy0 + 62 * S + mi * sub_h
        if mi > 0:
            d.line([(rp0 + 24 * S, sy0 - 4 * S), (rp1 - 24 * S, sy0 - 4 * S)], fill=GRID_COLOR, width=S)
        d.text((rp0 + 24 * S, sy0 + 8 * S), title, font=f_label, fill=TEXT_DARK)
        bx0 = rp0 + 135 * S
        bx1 = rp1 - 95 * S
        row_step = (sub_h - 46 * S) / len(items)
        for ii, (lbl, val, col) in enumerate(items):
            cy = sy0 + 42 * S + (ii + 0.5) * row_step
            draw_text_right(d, bx0 - 12 * S, cy, lbl, f_axis, TEXT_DARK)
            bw = max(4 * S, (val / vmax) * (bx1 - bx0))
            d.rounded_rectangle([bx0, cy - 11 * S, bx0 + bw, cy + 11 * S], radius=4 * S, fill=col)
            draw_text_left(d, bx0 + bw + 8 * S, cy, fmt.format(val), f_val, col)

    save_supersampled(img, out_path, S)


def main() -> None:
    base = Path(__file__).resolve().parent
    res_dir = base / "results"
    chart_dir = base / "charts"
    chart_dir.mkdir(parents=True, exist_ok=True)

    ov = pd.read_csv(res_dir / "summary_overall.csv")
    sc = pd.read_csv(res_dir / "summary_by_scenario.csv")
    ov_all = ov[ov["suite"] == "all"].copy()

    plot_fig1_loo_contribution(ov_all, chart_dir / "fig1_loo_contribution.png")
    plot_fig2_cumulative_ladder(ov_all, chart_dir / "fig2_cumulative_ladder.png")
    plot_fig3_scenario_heatmap(ov_all, sc, chart_dir / "fig3_scenario_heatmap.png")
    plot_fig4_quality_and_suites(ov, sc, chart_dir / "fig4_quality_and_suites.png")
    print("Generated 4 charts in", chart_dir)


if __name__ == "__main__":
    main()
