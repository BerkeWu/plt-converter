import os, sys, threading, re
sys.path.insert(0, os.path.dirname(os.path.dirname(__file__)))
from pmcut.hpgl import parse_hpgl, path_cmds
from pmcut.model import build_pieces
from pmcut.job import *
from pmcut.nest import Layout
from pmcut import sender


def rect(x, y, w, h, hole=True):
    s = path_cmds([(x, y), (x + w, y), (x + w, y + h), (x, y + h), (x, y)])
    if hole:
        s += path_cmds([(x + 20, y + 20), (x + 40, y + 20), (x + 40, y + 40), (x + 20, y + 40), (x + 20, y + 20)])
        s += path_cmds([(x + 10, y + h / 2), (x + w - 10, y + h / 2)])
    return s


def make(src, n, w=300, h=200):
    d = "IN;SP1;"
    for i in range(n):
        d += rect(i * 5, 0 + i * 5, w, h)
        # 摊开到不重叠的位置
    return d


def pieces_from(n, src="A", w=300, h=200):
    d = "IN;SP1;" + "".join(rect(i * (w + 20), 0, w, h) for i in range(n)) + "SP1;PU20,20;LB前片\x03;"
    return build_pieces(parse_hpgl(d), src)


def test_parse_group():
    ps = pieces_from(3)
    assert len(ps) == 3
    assert all(len(p.ink_strokes) == 2 for p in ps)   # 内孔 + 布纹线
    assert ps[0].labels


def test_nest_gap_and_offset():
    files = {"A": pieces_from(4), "B": pieces_from(2, "B")}
    lp, cs = LayoutParams(), CutSettings()
    lay = run_layout(files, lp, cs)
    assert not lay.errors
    cuts = [p.cut for s in lay.strips for p in s.placed]
    for i, a in enumerate(cuts):
        assert a.bounds[0] >= lp.margin - 1e-6 and a.bounds[2] <= lp.paper_w - lp.margin + 1e-6
        for b in cuts[i + 1:]:
            assert a.distance(b) >= lp.gap - 1e-3
    # 切割线 = 原轮廓外偏 2mm
    p = lay.strips[0].placed[0]
    assert abs((p.cut.bounds[2] - p.cut.bounds[0]) - (p.outer.bounds[2] - p.outer.bounds[0]) - 4) < 0.05
    # 分割线在两条带之间，两侧各 reserve
    s0, s1 = lay.strips
    assert abs(s0.split_y - s0.y1 - lp.reserve) < 1e-6 and abs(s1.y0 - s0.split_y - lp.reserve) < 1e-6
    ck = validate(lay, lp, cs)
    assert not ck.blocking


def test_hpgl_order_and_offset0():
    files = {"A": pieces_from(2), "B": pieces_from(1, "B")}
    lp = LayoutParams()
    lay = run_layout(files, lp, CutSettings())
    segs = build_segments(lay, CutSettings(), DeviceProfile(), lp)
    assert len(segs) == 2 and segs[0].split and not segs[1].split
    assert "SP1;" in segs[0].ink and "SP2;" in segs[0].cut and "SP1" not in segs[0].cut
    # 切割为关：不含切割内容
    cs = CutSettings(cut_on=False)
    lay2 = run_layout(files, lp, cs)
    s2 = build_segments(lay2, cs, DeviceProfile(), lp)
    assert all(s.cut == "" and s.split == "" for s in s2)
    # 分割线不切
    cs3 = CutSettings(split_cut=False)
    s3 = build_segments(run_layout(files, lp, cs3), cs3, DeviceProfile(), lp)
    assert s3[0].split == ""


def test_too_wide_blocks():
    big = pieces_from(1, "A", w=1300, h=1250)
    lay = run_layout({"A": big}, LayoutParams(), CutSettings())
    assert lay.errors


def test_save_roundtrip(tmp_path):
    files = {"A": pieces_from(3), "B": pieces_from(2, "B")}
    lp, cs, dev = LayoutParams(), CutSettings(), DeviceProfile()
    lay = run_layout(files, lp, cs)
    segs = build_segments(lay, cs, dev, lp)
    f = tmp_path / "x.plt"
    save_single(segs, str(f), dev)
    back = parse_hpgl(f.read_bytes())
    n_ink = sum(1 for s in back.strokes if s.pen == 1)
    n_cut = sum(1 for s in back.strokes if s.pen == 2)
    assert n_cut == 5 + 1          # 5 裁片 + 1 分割线
    assert n_ink >= 5 * 3
    fs = save_split(segs, str(tmp_path), "春季款", dev)
    assert all(os.path.basename(p).isascii() and len(os.path.splitext(os.path.basename(p))[0]) <= 8 for p in fs)
    for p in fs:
        pens = {s.pen for s in parse_hpgl(open(p, "rb").read()).strokes}
        assert len(pens) == 1


def test_blocks_boundaries():
    d = "IN;" + "".join(path_cmds([(i, 0), (i, 5)]) for i in range(2000))
    bl = split_blocks(d, 4096)
    assert "".join(bl) == d and all(re.search(r"PU[^;]*;$", b) for b in bl)
    assert max(len(b) for b in bl) < 4096 + 200


class Sim:
    def __init__(self): self.buf = bytearray(); self.closed = False; self.limit = None
    def write(self, b): self.buf += b; return len(b)
    def flush(self): pass
    def close(self): self.closed = True


def test_run_job_order_and_confirm():
    files = {"A": pieces_from(2), "B": pieces_from(1, "B")}
    lp, cs, dev = LayoutParams(), CutSettings(), DeviceProfile()
    segs = build_segments(run_layout(files, lp, cs), cs, dev, lp)
    sim = Sim(); events = []
    def confirm(i):
        # 确认前，切割数据一个字节都不能发出
        assert bytes(sim.buf).count(b"SP2") == (2 if i == 1 else 0)
        events.append(("confirm", i)); return True
    sd = sender.run_job(sender.Conn(), segs, True, confirm, opener=lambda c: sim)
    data = bytes(sim.buf).decode("latin-1")
    assert data.index("SP2") > data.index("SP1")
    assert len(events) == 2 and sim.closed
    # 取消 → 不发切割
    sim2 = Sim()
    sender.run_job(sender.Conn(), segs, True, lambda i: False, opener=lambda c: sim2)
    assert b"SP2" not in bytes(sim2.buf)
    # 切割关：不需要确认
    sim3 = Sim()
    sender.run_job(sender.Conn(), segs, False, lambda i: (_ for _ in ()).throw(AssertionError()), opener=lambda c: sim3)
    assert b"SP2" not in bytes(sim3.buf)


def test_stop_and_connection_errors():
    sim = Sim(); ev = []
    holder = {}
    def opener(c): return sim
    files = {"A": pieces_from(6)}
    lp, cs, dev = LayoutParams(), CutSettings(), DeviceProfile()
    segs = build_segments(run_layout(files, lp, cs), cs, dev, lp)
    sd = sender.Sender(sender.Conn(), block=64, opener=opener); sd.open()
    sd.stop()
    try:
        sd.send(segs[0].ink); assert False
    except sender.Stopped:
        assert sd.sent == 0
    ok, msg = sender.test_connection(sender.Conn(port="/dev/definitely_not_here"))
    assert not ok and msg
    ok, msg = sender.test_connection(sender.Conn(), opener=lambda c: sim)
    assert ok and b"PD" in bytes(sim.buf)


def test_loopback_serial():
    ok, _ = sender.test_connection(sender.Conn(port="loop://", flow="none"))
    assert ok
