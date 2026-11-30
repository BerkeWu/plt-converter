"""纸样模型：从解析结果分组为裁片，并自动分类。"""
from __future__ import annotations
from dataclasses import dataclass, field
from shapely.geometry import Polygon, Point, LineString
from .hpgl import Parsed, Stroke, Label

MIN_LINE_MM = 15.0  # 短于该值的线一律归喷墨（FR-01-9 ④）


@dataclass
class Piece:
    name: str
    outer: Polygon                 # 裁片外轮廓（原轮廓线）
    ink_strokes: list = field(default_factory=list)   # 其余喷墨线（内孔、省道、布纹线…）
    labels: list = field(default_factory=list)
    source: str = ""
    unrecognized: int = 0

    @property
    def area(self):
        return self.outer.area


def poly_of(st: Stroke) -> Polygon | None:
    try:
        p = Polygon(st.pts)
        if not p.is_valid:
            p = p.buffer(0)
        return p if p.area > 1 else None
    except Exception:
        return None


def build_pieces(parsed: Parsed, source: str) -> list:
    closed = []
    others = []
    for st in parsed.strokes:
        p = poly_of(st) if st.closed else None
        if p is not None:
            closed.append((st, p))
        else:
            others.append(st)
    # 按面积从大到小；不被任何更大闭合链包含的 = 外轮廓
    closed.sort(key=lambda t: -t[1].area)
    outers = []
    inner = []
    for st, p in closed:
        if any(o.contains(p.representative_point()) for _, o in outers):
            inner.append(st)
        else:
            outers.append((st, p))
    pieces = [Piece(name=f"{source}-{i + 1}", outer=p, source=source)
              for i, (st, p) in enumerate(outers)]

    def owner(pt):
        for pc in pieces:
            if pc.outer.buffer(0.5).contains(Point(pt)):
                return pc
        return None

    for st in inner + others:
        pc = owner(st.pts[len(st.pts) // 2])
        if pc is None:
            # 不在任何裁片内的线：归最近裁片并标“未识别”
            if not pieces:
                continue
            pt = Point(st.pts[0])
            pc = min(pieces, key=lambda q: q.outer.distance(pt))
            pc.unrecognized += 1
        pc.ink_strokes.append(st)
    for lb in parsed.labels:
        pc = owner((lb.x, lb.y)) or (min(pieces, key=lambda q: q.outer.distance(Point(lb.x, lb.y))) if pieces else None)
        if pc:
            pc.labels.append(lb)
    return pieces


def classify_counts(pieces):
    n_outer = len(pieces)
    holes = sum(1 for p in pieces for s in p.ink_strokes if s.closed)
    other = sum(1 for p in pieces for s in p.ink_strokes if not s.closed) + sum(len(p.labels) for p in pieces)
    return n_outer, holes, other
