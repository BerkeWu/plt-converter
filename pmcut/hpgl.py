"""HP-GL/PLT 解析与生成。1 plotter unit = 0.025 mm（40 单位 = 1 mm）。"""
from __future__ import annotations
import re
from dataclasses import dataclass, field

UNITS_PER_MM = 40.0


@dataclass
class Stroke:
    pen: int
    pts: list  # [(x_mm, y_mm), ...]

    @property
    def closed(self) -> bool:
        if len(self.pts) < 4:
            return False
        (x0, y0), (x1, y1) = self.pts[0], self.pts[-1]
        return abs(x0 - x1) < 0.2 and abs(y0 - y1) < 0.2


@dataclass
class Label:
    pen: int
    x: float
    y: float
    text: str


@dataclass
class Parsed:
    strokes: list = field(default_factory=list)
    labels: list = field(default_factory=list)


def _dec(t: str) -> str:
    try:
        return t.encode("latin-1").decode("gbk")
    except Exception:
        return t


def _enc(t: str) -> str:
    return t.encode("gbk", errors="replace").decode("latin-1")


def parse_hpgl(data: str | bytes) -> Parsed:
    if isinstance(data, bytes):
        data = data.decode("latin-1")
    out = Parsed()
    pen, down, x, y = 1, False, 0.0, 0.0
    cur: Stroke | None = None
    i, n = 0, len(data)

    def finish():
        nonlocal cur
        if cur is not None and len(cur.pts) >= 2:
            out.strokes.append(cur)
        cur = None

    def move(nx, ny):
        nonlocal x, y, cur
        x, y = nx, ny
        if down:
            if cur is None:
                cur = Stroke(pen, [(x, y)])
            else:
                cur.pts.append((x, y))
        else:
            finish()

    while i < n:
        ch = data[i]
        if ch in "\r\n\t ;":
            i += 1
            continue
        mn = data[i:i + 2].upper()
        i += 2
        if mn == "LB":
            j = data.find("\x03", i)
            j = n if j < 0 else j
            out.labels.append(Label(pen, x, y, _dec(data[i:j])))
            i = j + 1
            continue
        j = data.find(";", i)
        j = n if j < 0 else j
        args = data[i:j]
        i = j + 1
        nums = [float(v) for v in re.findall(r"-?\d+\.?\d*", args)]
        if mn == "IN":
            finish(); down = False; pen = 1
        elif mn == "SP":
            finish()
            pen = int(nums[0]) if nums else 0
        elif mn == "PU":
            down = False; finish()
            if len(nums) >= 2:
                move(nums[-2] / UNITS_PER_MM, nums[-1] / UNITS_PER_MM)
        elif mn == "PD":
            if not down:
                down = True
                cur = Stroke(pen, [(x, y)])
            for k in range(0, len(nums) - 1, 2):
                move(nums[k] / UNITS_PER_MM, nums[k + 1] / UNITS_PER_MM)
        elif mn in ("PA", "PR"):
            for k in range(0, len(nums) - 1, 2):
                nx, ny = nums[k] / UNITS_PER_MM, nums[k + 1] / UNITS_PER_MM
                if mn == "PR":
                    nx, ny = x + nx, y + ny
                move(nx, ny)
    finish()
    return out


def _u(v: float) -> int:
    return int(round(v * UNITS_PER_MM))


def path_cmds(pts, pen_down_first=True) -> str:
    """一条折线 -> PU x,y;PD x,y,...;PU;"""
    if len(pts) < 2:
        return ""
    s = f"PU{_u(pts[0][0])},{_u(pts[0][1])};PD"
    s += ",".join(f"{_u(x)},{_u(y)}" for x, y in pts[1:])
    return s + ";PU;"


def label_cmd(x, y, text, rot=0) -> str:
    d = "DI1,0;" if rot % 180 == 0 and rot % 360 == 0 else "DI0,1;"
    if rot % 360 == 180:
        d = "DI-1,0;"
    elif rot % 360 == 270:
        d = "DI0,-1;"
    return f"{d}PU{_u(x)},{_u(y)};LB{_enc(text)}\x03;"
