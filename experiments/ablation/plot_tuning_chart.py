"""Render high-DPI 2x-supersampled Chinese comparison figure for V2.1 tuning & Head-to-Head duel."""

from __future__ import annotations

import json
import os
import shutil

from PIL import Image, ImageDraw, ImageFont

FONT_REG = r"C:\Windows\Fonts\msyh.ttc"
FONT_BOLD = r"C:\Windows\Fonts\msyhbd.ttc"


def font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(FONT_BOLD if bold else FONT_REG, size)


def draw_centered(draw: ImageDraw.ImageDraw, text: str, cx: float, cy: float, fnt, fill) -> None:
    bbox = draw.textbbox((0, 0), text, font=fnt)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    draw.text((cx - tw / 2, cy - th / 2 - bbox[1] / 2), text, font=fnt, fill=fill)


def draw_right(draw: ImageDraw.ImageDraw, text: str, rx: float, cy: float, fnt, fill) -> None:
    bbox = draw.textbbox((0, 0), text, font=fnt)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    draw.text((rx - tw, cy - th / 2 - bbox[1] / 2), text, font=fnt, fill=fill)


def main() -> None:
    base_dir = os.path.dirname(__file__)
    p2_path = os.path.join(base_dir, "results", "tuning_phase2.json")
    data = json.load(open(p2_path, encoding="utf-8"))
    by_name = {r["name"]: r for r in data}

    v2 = by_name["Full_V2"]
    v21 = by_name["V2.1_Full_Exact"]

    # 2x supersampling canvas: final 1600x920 -> draw on 3200x1840
    S = 2
    W, H = 1600 * S, 920 * S
    img = Image.new("RGB", (W, H), (248, 250, 252))
    d = ImageDraw.Draw(img)

    # Header bar
    d.rectangle([0, 0, W, 118 * S], fill=(15, 23, 42))
    d.text((44 * S, 24 * S), "V2.1 智能火控微调实战：Holdout 全新种子大考 & 镜像强强对决", font=font(26 * S, True), fill=(255, 255, 255))
    d.text(
        (44 * S, 70 * S),
        "全新未见种子池 (n=320 vs 原版就近 + n=160 蓝红换边镜像对轰原版 Full_V2) | 配对 Wilcoxon 显著性检验 p < 0.001 (***)",
        font=font(15 * S, False),
        fill=(148, 163, 184),
    )

    # Top KPI banner cards (4 cards)
    cards = [
        ("镜像对决原版 V2 胜率", "92% 胜 / 2% 负", "vs 原版 Full_V2 (160局换边, +3,828 ***)", (16, 185, 129)),
        ("全 8 场景常规胜率", "91.6% → 96.6%", "再提 +5.0 pp (S5 悬崖升至 100% 全胜)", (37, 99, 235)),
        ("全 8 场景平均净经济", "+9,769 → +11,262", "较原版 Full_V2 再净赚 +1,493 ***", (124, 58, 237)),
        ("全场景重炮友军误伤", "108 → 17 (-84%)", "S8 友伤 823→139 | S6 零误杀人质", (234, 88, 12)),
    ]
    cw = 360 * S
    gap = 24 * S
    start_x = 44 * S
    cy0 = 140 * S
    ch = 112 * S
    for idx, (label, big, sub, accent) in enumerate(cards):
        x0 = start_x + idx * (cw + gap)
        d.rounded_rectangle([x0, cy0, x0 + cw, cy0 + ch], radius=12 * S, fill=(255, 255, 255), outline=(226, 232, 240), width=2)
        d.rounded_rectangle([x0, cy0, x0 + 8 * S, cy0 + ch], radius=4 * S, fill=accent)
        d.text((x0 + 22 * S, cy0 + 14 * S), label, font=font(14 * S, True), fill=(71, 85, 105))
        d.text((x0 + 22 * S, cy0 + 40 * S), big, font=font(24 * S, True), fill=accent)
        d.text((x0 + 22 * S, cy0 + 80 * S), sub, font=font(12 * S, False), fill=(100, 116, 139))

    # =========================================================================
    # LEFT PANEL: Per-scenario Net Economy Delta (V2.1 vs Full_V2, 8 scenarios)
    # =========================================================================
    lx0, ly0, lx1, ly1 = 44 * S, 276 * S, 816 * S, 880 * S
    d.rounded_rectangle([lx0, ly0, lx1, ly1], radius=14 * S, fill=(255, 255, 255), outline=(226, 232, 240), width=2)
    d.text((lx0 + 24 * S, ly0 + 20 * S), "① 全 8 场景相对原版 Full_V2 净经济提升 (Track A: vs 原版就近)", font=font(17 * S, True), fill=(15, 23, 42))
    d.text((lx0 + 24 * S, ly0 + 48 * S), "7 个场景大幅正增长（S3 暴涨 +3,832、S5 升至全胜），仅 S4 微调 -219 且稳守 100% 胜率", font=font(13 * S, False), fill=(100, 116, 139))

    scen_labels = [
        ("S3_SuicideRush", "S3 自爆卡车冲锋"),
        ("S5_CliffStandoff", "S5 悬崖高低地对峙"),
        ("S6_HostageRescue", "S6 残血心控人质解救"),
        ("S7_ArmorCounter_Bld", "S7 异甲克制+建筑干扰"),
        ("S8_MeleeFF_SlowTurn", "S8 贴身重炮友伤+慢转向"),
        ("S1_ArmorSkirmish", "S1 装甲会战"),
        ("S2_MixedArms_AOE", "S2 合成军团+重炮AOE"),
        ("S4_SpecialSynergy", "S4 特种三通道协同"),
    ]
    deltas = []
    for k, cn in scen_labels:
        b = v2["van_by_scen"][k]
        v = v21["van_by_scen"][k]
        deltas.append((cn, v["econ"] - b["econ"], b["wr"], v["wr"]))

    # Zero axis
    plot_l = lx0 + 215 * S
    plot_r = lx1 - 95 * S
    min_v, max_v = -600.0, 4200.0
    zero_x = plot_l + (0.0 - min_v) / (max_v - min_v) * (plot_r - plot_l)

    top_y = ly0 + 96 * S
    row_h = 58 * S
    # Grid lines
    for gv in (0, 1000, 2000, 3000, 4000):
        gx = plot_l + (gv - min_v) / (max_v - min_v) * (plot_r - plot_l)
        col = (148, 163, 184) if gv == 0 else (241, 245, 249)
        d.line([(gx, top_y - 10 * S), (gx, top_y + 8 * row_h - 6 * S)], fill=col, width=2 if gv == 0 else 1)
        draw_centered(d, f"{gv:+d}" if gv > 0 else "0", gx, top_y + 8 * row_h + 12 * S, font(12 * S), (100, 116, 139))

    for i, (cn, dv, wr0, wr1) in enumerate(deltas):
        cy = top_y + i * row_h + 24 * S
        draw_right(d, cn, plot_l - 14 * S, cy, font(13.5 * S, True), (30, 41, 59))
        bar_x = plot_l + (dv - min_v) / (max_v - min_v) * (plot_r - plot_l)
        bh = 28 * S
        if dv >= 0:
            col = (16, 185, 129) if dv >= 1000 else (59, 130, 246)
            d.rounded_rectangle([zero_x, cy - bh / 2, bar_x, cy + bh / 2], radius=6 * S, fill=col)
            wr_tag = f" ({wr0:.1f}%→{wr1:.1f}%)" if abs(wr1 - wr0) >= 1.0 else ""
            d.text((bar_x + 8 * S, cy - 10 * S), f"+{dv:.0f}{wr_tag}", font=font(12.5 * S, True), fill=(15, 23, 42))
        else:
            d.rounded_rectangle([bar_x, cy - bh / 2, zero_x, cy + bh / 2], radius=6 * S, fill=(244, 63, 94))
            d.text((zero_x + 8 * S, cy - 10 * S), f"{dv:.0f} (100%胜)", font=font(12.5 * S, True), fill=(190, 18, 60))

    # =========================================================================
    # RIGHT TOP PANEL: Head-to-Head Mirror Duel (V2.1 vs Full_V2)
    # =========================================================================
    rx0, ry0, rx1, ry1 = 840 * S, 276 * S, 1556 * S, 588 * S
    d.rounded_rectangle([rx0, ry0, rx1, ry1], radius=14 * S, fill=(255, 255, 255), outline=(226, 232, 240), width=2)
    d.text((rx0 + 24 * S, ry0 + 20 * S), "② 镜像强强对决：V2.1 vs 原版 Full_V2 (蓝红换边 160 局)", font=font(17 * S, True), fill=(15, 23, 42))

    # Legend
    leg_y = ry0 + 52 * S
    for lx_off, col, txt in [(24, (16, 185, 129), "V2.1 胜"), (120, (148, 163, 184), "平局"), (200, (244, 63, 94), "原版 V2 胜")]:
        d.rounded_rectangle([rx0 + lx_off * S, leg_y, rx0 + (lx_off + 14) * S, leg_y + 14 * S], radius=3 * S, fill=col)
        d.text((rx0 + (lx_off + 20) * S, leg_y - 2 * S), txt, font=font(12.5 * S, False), fill=(71, 85, 105))

    h2h_rows = [
        ("全部 4 图汇总", v21["h2h_wr"], v21["h2h_draw"], v21["h2h_loss"], v21["h2h_econ"], True),
        ("S1 装甲会战", v21["h2h_by_scen"]["S1_ArmorSkirmish"]["wr"], v21["h2h_by_scen"]["S1_ArmorSkirmish"]["draw"], v21["h2h_by_scen"]["S1_ArmorSkirmish"]["loss"], v21["h2h_by_scen"]["S1_ArmorSkirmish"]["econ"], False),
        ("S2 合成军团+AOE", v21["h2h_by_scen"]["S2_MixedArms_AOE"]["wr"], v21["h2h_by_scen"]["S2_MixedArms_AOE"]["draw"], v21["h2h_by_scen"]["S2_MixedArms_AOE"]["loss"], v21["h2h_by_scen"]["S2_MixedArms_AOE"]["econ"], False),
        ("S5 悬崖高低地", v21["h2h_by_scen"]["S5_CliffStandoff"]["wr"], v21["h2h_by_scen"]["S5_CliffStandoff"]["draw"], v21["h2h_by_scen"]["S5_CliffStandoff"]["loss"], v21["h2h_by_scen"]["S5_CliffStandoff"]["econ"], False),
        ("S8 贴身重炮绞肉", v21["h2h_by_scen"]["S8_MeleeFF_SlowTurn"]["wr"], v21["h2h_by_scen"]["S8_MeleeFF_SlowTurn"]["draw"], v21["h2h_by_scen"]["S8_MeleeFF_SlowTurn"]["loss"], v21["h2h_by_scen"]["S8_MeleeFF_SlowTurn"]["econ"], False),
    ]
    bx0, bx1 = rx0 + 160 * S, rx1 - 115 * S
    bw = bx1 - bx0
    hy0 = ry0 + 90 * S
    h_step = 42 * S
    for i, (lbl, w_pct, d_pct, l_pct, hecon, is_tot) in enumerate(h2h_rows):
        cy = hy0 + i * h_step + 14 * S
        draw_right(d, lbl, bx0 - 12 * S, cy, font(13 * S, True if is_tot else False), (15, 23, 42) if is_tot else (51, 65, 85))
        bh = 26 * S if is_tot else 22 * S
        wx = bx0 + bw * (w_pct / 100.0)
        dx_end = wx + bw * (d_pct / 100.0)
        if w_pct > 0:
            d.rectangle([bx0, cy - bh / 2, wx, cy + bh / 2], fill=(16, 185, 129))
            if w_pct >= 20:
                draw_centered(d, f"{w_pct:.0f}%", (bx0 + wx) / 2, cy, font(12 * S, True), (255, 255, 255))
        if d_pct > 0:
            d.rectangle([wx, cy - bh / 2, dx_end, cy + bh / 2], fill=(148, 163, 184))
            if d_pct >= 12:
                draw_centered(d, f"{d_pct:.0f}%", (wx + dx_end) / 2, cy, font(11 * S, True), (255, 255, 255))
        if l_pct > 0:
            d.rectangle([dx_end, cy - bh / 2, bx1, cy + bh / 2], fill=(244, 63, 94))
        d.text((bx1 + 10 * S, cy - 9 * S), f"+{hecon:.0f}", font=font(13 * S, True), fill=(16, 185, 129))

    # =========================================================================
    # RIGHT BOTTOM PANEL: Evolution Ladder (Full_V2 -> T1 -> Lite -> Core4 -> V2.1)
    # =========================================================================
    by0, by1 = 608 * S, 880 * S
    d.rounded_rectangle([rx0, by0, rx1, by1], radius=14 * S, fill=(255, 255, 255), outline=(226, 232, 240), width=2)
    d.text((rx0 + 24 * S, by0 + 18 * S), "③ 渐进组装阶梯：5 项微调如何一步步叠加超加性收益", font=font(16.5 * S, True), fill=(15, 23, 42))

    ladder = [
        ("Full_V2", "原版 V2"),
        ("T1_Safety_1.03", "+齐射1.03"),
        ("V2.1_Lite", "+精确排序"),
        ("V2.1_Core4", "+T0分流+LOS"),
        ("V2.1_Full_Exact", "+严控友伤(V2.1)"),
    ]
    lx_pad = rx0 + 70 * S
    rx_pad = rx1 - 60 * S
    plot_top = by0 + 78 * S
    plot_bot = by1 - 56 * S

    # Two series: vsVan delta (0..1600) left axis? Better: show H2H econ bars + vsVan delta line!
    n_pts = len(ladder)
    xs = [lx_pad + i * (rx_pad - lx_pad) / (n_pts - 1) for i in range(n_pts)]
    bar_w = 56 * S

    max_h2h = 4400.0
    max_van = 1750.0
    pts_van = []
    for i, (key, lbl) in enumerate(ladder):
        r = by_name[key]
        h_e = r["h2h_econ"]
        v_d = r["van_econ"] - v2["van_econ"]
        # Bar for H2H Econ
        bh_px = (h_e / max_h2h) * (plot_bot - plot_top)
        d.rounded_rectangle([xs[i] - bar_w / 2, plot_bot - bh_px, xs[i] + bar_w / 2, plot_bot], radius=6 * S, fill=(219, 234, 254), outline=(96, 165, 250), width=2)
        draw_centered(d, f"镜像+{h_e:.0f}" if h_e > 0 else "基准0", xs[i], plot_bot - bh_px - 14 * S, font(11 * S, True), (37, 99, 235))
        draw_centered(d, lbl, xs[i], plot_bot + 18 * S, font(12 * S, True if i == n_pts - 1 else False), (30, 41, 59))
        # Point for vsVan delta
        vy = plot_bot - (v_d / max_van) * (plot_bot - plot_top)
        pts_van.append((xs[i], vy, v_d))

    # Draw line
    for i in range(n_pts - 1):
        d.line([pts_van[i][:2], pts_van[i + 1][:2]], fill=(234, 88, 12), width=4 * S)
    for i, (px, py, vd) in enumerate(pts_van):
        r_dot = 7 * S
        d.ellipse([px - r_dot, py - r_dot, px + r_dot, py + r_dot], fill=(234, 88, 12), outline=(255, 255, 255), width=2 * S)
        if i > 0:
            # Place label cleanly without colliding with blue bar-top labels or x-axis
            y_off = -18 * S if i == 1 else 20 * S
            draw_centered(d, f"常规+{vd:.0f}", px, py + y_off, font(11.5 * S, True), (194, 65, 12))

    # Legend for ladder
    d.rounded_rectangle([rx1 - 295 * S, by0 + 46 * S, rx1 - 281 * S, by0 + 60 * S], radius=3 * S, fill=(219, 234, 254), outline=(96, 165, 250), width=2)
    d.text((rx1 - 275 * S, by0 + 44 * S), "柱=镜像对决净赚", font=font(11.5 * S), fill=(37, 99, 235))
    d.line([(rx1 - 155 * S, by0 + 53 * S), (rx1 - 135 * S, by0 + 53 * S)], fill=(234, 88, 12), width=3 * S)
    d.text((rx1 - 130 * S, by0 + 44 * S), "线=常规8图再增", font=font(11.5 * S), fill=(194, 65, 12))

    # Downsample 2x with LANCZOS for crisp anti-aliased text
    out_img = img.resize((W // S, H // S), Image.Resampling.LANCZOS)
    chart_dir = os.path.join(base_dir, "charts")
    os.makedirs(chart_dir, exist_ok=True)
    out_repo = os.path.join(chart_dir, "fig5_v21_tuning_duel.png")
    out_img.save(out_repo, "PNG")

    artifact_dir = r"C:\Users\LENOVO\.gemini\antigravity\brain\0acfc9dd-c002-4d21-a172-5779eb3a8e3c"
    out_art = os.path.join(artifact_dir, "fig5_v21_tuning_duel.png")
    shutil.copy2(out_repo, out_art)
    print(f"Saved chart -> {out_repo}")
    print(f"Copied chart -> {out_art}")


if __name__ == "__main__":
    main()
