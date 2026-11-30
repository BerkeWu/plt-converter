"""由排版结果生成作业段、HPGL 和校验结果。"""
from __future__ import annotations
import re
from dataclasses import dataclass, field
from shapely.geometry import LineString, Point
from shapely import affinity
from .hpgl import path_cmds, label_cmd, UNITS_PER_MM
from .nest import Layout, nest_all, min_gap


@dataclass
class CutSettings:
    cut_on: bool = True
    cut_offset: float = 2.0       # 切割线外偏（mm）
    split_cut: bool = True        # 分割线 切/不切


@dataclass
class LayoutParams:
    paper_w: float = 1200.0
    margin: float = 10.0
    gap: float = 5.0              # 裁片间距（切割线之间）
    reserve: float = 5.0          # 分割线预留间距
    angles: tuple = (0, 90)
    max_job: float = 2000.0
    split_overrun: float = 5.0
    mark_clear: float = 1.0
    eff_width: float = 1200.0     # 机器有效幅宽


@dataclass
class DeviceProfile:
    ink_pen: int = 1
    knife_pen: int = 2
    tip_offset: float = 0.0       # 刀尖偏距（预留，OPEN-01）
    overcut: float = 0.0          # 过切量（mm）


@dataclass
class Segment:
    index: int
    name: str
    length: float
    ink: str
    cut: str
    split: str


@dataclass
class Check:
    blocking: list = field(default_factory=list)
    warnings: list = field(default_factory=list)


def _xf(pts, pl, y0):
    """把裁片原坐标点变换到排版坐标（再减去段起点）。"""
    from shapely.geometry import MultiPoint
    out = []
    ang, ox, oy = pl.ang, pl.ox, pl.oy
    import math
    c, s = math.cos(math.radians(ang)), math.sin(math.radians(ang))
    for x, y in pts:
        xr, yr = x * c - y * s, x * s + y * c
        out.append((xr + ox, yr + oy - y0))
    return out


def _nn_order(rings):
    if not rings:
        return []
    rest = list(rings)
    cur = (0, 0)
    out = []
    while rest:
        k = min(range(len(rest)), key=lambda i: (rest[i][0][0] - cur[0]) ** 2 + (rest[i][0][1] - cur[1]) ** 2)
        r = rest.pop(k)
        out.append(r)
        cur = r[-1]
    return out


def _with_overcut(ring, oc):
    if oc <= 0 or len(ring) < 3:
        return ring
    (x0, y0), (x1, y1) = ring[0], ring[1]
    d = ((x1 - x0) ** 2 + (y1 - y0) ** 2) ** 0.5 or 1
    return ring + [(x0 + (x1 - x0) / d * oc, y0 + (y1 - y0) / d * oc)]


def build_segments(lay: Layout, cs: CutSettings, dev: DeviceProfile, lp: LayoutParams):
    segs = []
    for i, st in enumerate(lay.strips):
        y0 = st.y0
        ink_parts, rings = [], []
        for pl in st.placed:
            ink_parts.append(list(pl.outer.exterior.coords))          # 原轮廓线 → 喷墨
            ink_parts[-1] = [(x, y - y0) for x, y in ink_parts[-1]]
            for s in pl.piece.ink_strokes:
                ink_parts.append(_xf(s.pts, pl, y0))
            if cs.cut_on:
                ring = [(x, y - y0) for x, y in pl.cut.exterior.coords]
                rings.append(ring)
        ink = f"IN;SP{dev.ink_pen};" + "".join(path_cmds(p) for p in ink_parts)
        for pl in st.placed:
            for lb in pl.piece.labels:
                (x, y), = _xf([(lb.x, lb.y)], pl, y0)
                ink += label_cmd(x, y, lb.text, pl.ang)
        ink += "PU;"
        cut = ""
        if cs.cut_on:
            cut = f"SP{dev.knife_pen};" + "".join(path_cmds(_with_overcut(r, dev.overcut)) for r in _nn_order(rings)) + "PU;"
        split = ""
        if cs.cut_on and cs.split_cut and st.split_y is not None:
            e = max(0.0, min(lp.split_overrun, (lp.eff_width - lay.paper_w) / 2))
            ys = st.split_y - y0
            split = f"SP{dev.knife_pen};" + path_cmds([(-e, ys), (lay.paper_w + e, ys)]) + "PU;"
        segs.append(Segment(i, st.source, st.y1 - st.y0, ink, cut, split))
    return segs


def run_layout(files, lp: LayoutParams, cs: CutSettings):
    off = cs.cut_offset if cs.cut_on else 0.0
    return nest_all(files, lp.paper_w, lp.margin, lp.gap, lp.reserve, off, lp.angles, lp.max_job)


def validate(lay: Layout, lp: LayoutParams, cs: CutSettings, calibrated=False) -> Check:
    ck = Check()
    ck.blocking += lay.errors
    if lp.gap < min_gap():
        ck.blocking.append(f"裁片间距 {lp.gap:g}mm 低于下限 {min_gap():g}mm")
    if lp.reserve < lp.gap:
        ck.blocking.append("分割线预留间距不得小于裁片间距")
    if cs.cut_offset < 0:
        ck.blocking.append("切割线偏移不能为负")
    if cs.cut_on:
        # 辅助标记与切割线距离
        for st in lay.strips:
            for pl in st.placed:
                ring = pl.cut.exterior
                for s in pl.piece.ink_strokes:
                    if ring.distance(LineString(_xf(s.pts, pl, 0))) < lp.mark_clear - 1e-6:
                        ck.blocking.append(f"{pl.piece.name}：辅助标记离切割线不足 {lp.mark_clear:g}mm")
                        break
        if cs.split_cut and len(lay.strips) > 1:
            e = max(0.0, min(lp.split_overrun, (lp.eff_width - lp.paper_w) / 2))
            if e < lp.split_overrun:
                ck.warnings.append("分割线延伸量不足，纸边可能残留连接，需手动撕开")
        ck.warnings.append("立式机上切断的裁片可能脱落")
        if not calibrated:
            ck.warnings.append("尚未完成刀绘偏移校准，仍要继续")
    unrec = sum(p.piece.unrecognized for st in lay.strips for p in st.placed)
    if unrec:
        ck.warnings.append(f"{unrec} 个元素未识别（不在任何裁片内），已按喷墨处理")
    return ck


def split_blocks(data: str, size=6144):
    """按完整指令边界分块；块边界尽量落在抬笔指令（PU;）之后。"""
    cmds = re.findall(r"[^;]*;", data, flags=re.S)
    blocks, cur, last_pu = [], "", 0
    for c in cmds:
        cur += c
        if c.startswith("PU"):
            last_pu = len(cur)
        if len(cur) >= size and last_pu:
            blocks.append(cur[:last_pu])
            cur = cur[last_pu:]
            last_pu = 0
    if cur:
        blocks.append(cur)
    return blocks


def save_single(segs, path, dev: DeviceProfile):
    parts = ["IN;"]
    for s in segs:
        parts.append(s.ink.replace("IN;", "", 1))
        parts.append(s.cut)
        parts.append(s.split)
    with open(path, "w", encoding="latin-1", newline="") as f:
        f.write("".join(parts))
    return [path]


def save_split(segs, folder, base, dev: DeviceProfile):
    """按作业段 × 工序拆分，文件名 ASCII 大写 8.3。返回文件列表。"""
    import os
    stem = re.sub(r"[^A-Z0-9_]", "", base.upper())[:3] or "JOB"
    files, order = [], []
    for s in segs:
        for tag, body in (("I", s.ink), ("C", s.cut), ("S", s.split)):
            if not body:
                continue
            if not body.startswith("IN;"):
                body = "IN;" + body
            name = f"{stem}{s.index + 1:02d}{tag}.PLT"[:12]
            p = os.path.join(folder, name)
            with open(p, "w", encoding="latin-1", newline="") as f:
                f.write(body)
            files.append(p)
            order.append((name, {"I": "喷墨", "C": "切裁片", "S": "切分割线"}[tag], s.name))
    with open(os.path.join(folder, f"{stem}_ORDER.TXT"), "w", encoding="utf-8") as f:
        f.write("执行顺序（按行依次执行；每个文件只用一种工具）\n")
        for k, (n, t, src) in enumerate(order, 1):
            f.write(f"{k}. {n}  {t}  （{src}）\n")
    return files
