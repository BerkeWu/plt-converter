"""自动排版：每份 PLT 占一个沿走纸方向（Y）的条带，条带之间留分割线。
坐标：X = 纸宽方向，Y = 走纸方向（单位 mm）。间距均按切割线（外轮廓外偏后）计算。"""
from __future__ import annotations
from dataclasses import dataclass, field
from shapely import affinity, STRtree
from shapely.geometry import Polygon, MultiPolygon
from .model import Piece

BLADE_DIA = 3.175
SAFETY = 1.0
MIN_GAP = BLADE_DIA + SAFETY   # 4.2175 -> 文档写 4.2


def min_gap() -> float:
    return 4.2


@dataclass
class Placed:
    piece: Piece
    ang: int
    ox: float      # 平移量（作用于旋转后的几何）
    oy: float
    outer: Polygon     # 变换后的原轮廓
    cut: Polygon       # 变换后的切割线内部（外轮廓外偏）


@dataclass
class Strip:
    source: str
    placed: list
    y0: float
    y1: float
    split_y: float | None = None


@dataclass
class Layout:
    paper_w: float
    margin: float
    strips: list = field(default_factory=list)
    errors: list = field(default_factory=list)


def cut_polygon(outer: Polygon, offset: float) -> Polygon | None:
    if offset <= 0:
        return outer
    g = outer.buffer(offset, join_style=2, mitre_limit=2.0)
    if isinstance(g, MultiPolygon):
        return None
    return g


def _rot(poly, ang):
    return affinity.rotate(poly, ang, origin=(0, 0)) if ang else poly


def nest_strip(pieces, paper_w, margin, y_start, gap, offset, angles, step=4.0):
    placed, errors = [], []
    xmin, xmax = margin, paper_w - margin
    order = sorted(pieces, key=lambda p: -p.outer.area)
    geoms = []   # 已放置的切割多边形
    for pc in order:
        base_cut = cut_polygon(pc.outer, offset)
        if base_cut is None:
            errors.append(f"{pc.name}：偏移后的切割线出现自交或分裂，请减小切割线偏移")
            continue
        best = None
        tree = STRtree(geoms) if geoms else None
        for ang in angles:
            c0 = _rot(base_cut, ang)
            o0 = _rot(pc.outer, ang)
            bx0, by0, bx1, by1 = c0.bounds
            w, h = bx1 - bx0, by1 - by0
            if w > xmax - xmin + 1e-6:
                continue
            nc = affinity.translate(c0, xmin - bx0, y_start - by0)  # 左下角
            found = None
            y = 0.0
            ylim = sum(g.bounds[3] - g.bounds[1] for g in geoms) + h + 200
            while y <= ylim and found is None:
                x = 0.0
                while xmin + x + w <= xmax + 1e-6:
                    cand = affinity.translate(nc, x, y)
                    if tree is None or len(tree.query(cand, predicate="dwithin", distance=gap - 1e-6)) == 0:
                        found = (x, y, cand)
                        break
                    x += step
                y += step
            if found is None:
                continue
            x, y, cand = found
            # 细化：先下后左，1mm 步长
            for dx, dy in ((0, -1.0), (-1.0, 0)):
                while True:
                    nx, ny = x + dx * 1, y + dy * 1
                    if ny < 0 or xmin + nx < xmin - 1e-9 or nx < 0:
                        break
                    t = affinity.translate(nc, nx, ny)
                    if tree is not None and len(tree.query(t, predicate="dwithin", distance=gap - 1e-6)) > 0:
                        break
                    x, y, cand = nx, ny, t
            top = cand.bounds[3]
            key = (round(top, 3), round(cand.bounds[1], 3), round(cand.bounds[0], 3))
            if best is None or key < best[0]:
                tx = xmin - bx0 + x
                ty = y_start - by0 + y
                best = (key, ang, tx, ty, cand, affinity.translate(o0, tx, ty))
        if best is None:
            errors.append(f"{pc.name}：放不进可用宽度（纸宽 {paper_w:g} − 2×边距 {margin:g}）")
            continue
        _, ang, tx, ty, cand, outer_t = best
        geoms.append(cand)
        placed.append(Placed(pc, ang, tx, ty, outer_t, cand))
    return placed, errors


def nest_all(files: dict, paper_w, margin, gap, reserve, offset, angles, max_job=2000.0):
    """files: {来源名: [Piece, ...]}（按导入顺序）。"""
    lay = Layout(paper_w, margin)
    y = margin
    items = list(files.items())
    for i, (src, pieces) in enumerate(items):
        placed, errs = nest_strip(pieces, paper_w, margin, y, gap, offset, angles)
        lay.errors += errs
        if placed:
            y1 = max(p.cut.bounds[3] for p in placed)
        else:
            y1 = y
        st = Strip(src, placed, y, y1)
        if i < len(items) - 1:
            st.split_y = y1 + reserve
            y = y1 + 2 * reserve
        lay.strips.append(st)
        if st.y1 - st.y0 > max_job:
            lay.errors.append(f"{src}：条带长度 {st.y1 - st.y0:.0f}mm 超过最大作业长度 {max_job:.0f}mm")
    return lay
