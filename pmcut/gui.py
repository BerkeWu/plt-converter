from __future__ import annotations
import os, sys, threading, logging, math
from PySide6 import QtCore, QtGui, QtWidgets as W
from PySide6.QtCore import Qt, Signal
from . import settings as S
from .hpgl import parse_hpgl
from .model import build_pieces, classify_counts
from .job import (CutSettings, LayoutParams, DeviceProfile, run_layout, build_segments, validate,
                  save_single, save_split)
from .nest import min_gap
from . import sender
from .sender import Conn

log = logging.getLogger("pmcut")
RED, BLUE, GREY = QtGui.QColor("#B3261E"), QtGui.QColor("#1F5FD6"), QtGui.QColor("#8A91A0")
QSS = """
QWidget{font-family:'Microsoft YaHei UI','Noto Sans SC',sans-serif;font-size:13px;color:#1F2430}
QMainWindow,QDialog{background:#F3F4F6}
QGroupBox{background:#fff;border:1px solid #D9DCE1;border-radius:8px;margin-top:14px;padding:14px 10px 10px 10px;font-weight:700}
QGroupBox::title{subcontrol-origin:margin;left:12px;padding:0 4px}
QPushButton{height:30px;padding:0 14px;border:1px solid #B8BDC8;border-radius:6px;background:#fff}
QPushButton:disabled{background:#E3E5EA;color:#7A8294}
QPushButton#primary{background:#1F5FD6;color:#fff;border-color:#1F5FD6}
QPushButton#primary:disabled{background:#E3E5EA;color:#7A8294;border-color:#E3E5EA}
QPushButton:checked{background:#E8F0FE;border-color:#1F5FD6;color:#1A4FB5;font-weight:700}
QDoubleSpinBox,QSpinBox,QLineEdit,QComboBox{min-height:28px;border:1px solid #B8BDC8;border-radius:6px;padding:0 6px;background:#fff}
QLabel#muted{color:#5B6475;font-size:12px;font-weight:400}
QLabel#warn{background:#FFF4D6;color:#7A4B00;border-radius:6px;padding:6px 8px}
QLabel#err{background:#FDECEA;color:#8A1C14;border-radius:6px;padding:6px 8px}
QLabel#ok{color:#1E7B3A;font-weight:600}
"""


def muted(t):
    l = W.QLabel(t); l.setObjectName("muted"); l.setWordWrap(True); return l


def dspin(v, lo, hi, step=1.0, dec=1):
    s = W.QDoubleSpinBox(); s.setRange(lo, hi); s.setSingleStep(step); s.setDecimals(dec); s.setValue(v); return s


class State:
    """全部可保存的设置与当前任务。"""
    def __init__(self):
        raw = S.load()
        self.lp = LayoutParams(**{k: v for k, v in raw.get("lp", {}).items() if k in LayoutParams.__dataclass_fields__})
        self.lp.angles = tuple(self.lp.angles)
        self.cs = CutSettings(**{k: v for k, v in raw.get("cs", {}).items() if k in CutSettings.__dataclass_fields__})
        self.dev = DeviceProfile(**{k: v for k, v in raw.get("dev", {}).items() if k in DeviceProfile.__dataclass_fields__})
        c = raw.get("conn", {})
        self.conn = Conn(port=c.get("port", "COM3"), baud=c.get("baud", 115200), flow=c.get("flow", "xon-xoff"), last_test=c.get("last_test", "未测试"))
        self.method = raw.get("method", "send")
        self.files: dict[str, list] = {}
        self.paths: dict[str, str] = {}

    def save(self):
        from dataclasses import asdict
        S.save({"lp": {**asdict(self.lp), "angles": list(self.lp.angles)}, "cs": asdict(self.cs), "dev": asdict(self.dev),
                "conn": {"port": self.conn.port, "baud": self.conn.baud, "flow": self.conn.flow, "last_test": self.conn.last_test},
                "method": self.method})


# ---------------------------------------------------------------- 设备配置
class DeviceDialog(W.QDialog):
    def __init__(self, st: State, parent=None):
        super().__init__(parent); self.st = st
        self.setWindowTitle("设备配置 · 斯米特 ST-1200PQ"); self.resize(720, 780)
        lay = W.QVBoxLayout(self)
        g = W.QGroupBox("串口连接"); f = W.QFormLayout(g)
        self.port = W.QComboBox(); self.port.setEditable(True)
        rb = W.QPushButton("刷新"); rb.clicked.connect(self.refresh)
        h = W.QHBoxLayout(); h.addWidget(self.port, 1); h.addWidget(rb); f.addRow("端口", h)
        self.baud = W.QComboBox(); self.baud.addItems(["115200", "38400", "19200"]); self.baud.setCurrentText(str(st.conn.baud))
        f.addRow("波特率", self.baud)
        f.addRow("", muted("须与机器面板设置一致，软件不会自动切换波特率。数据位 8、校验 N、停止位 1 固定。"))
        self.flow = {k: W.QRadioButton(t) for k, t in (("xon-xoff", "XON/XOFF（默认）"), ("rts-cts", "RTS/CTS"), ("none", "无"))}
        hh = W.QHBoxLayout()
        for k, r in self.flow.items():
            hh.addWidget(r); r.toggled.connect(self.changed)
        self.flow[st.conn.flow].setChecked(True); f.addRow("流控", hh)
        self.flowwarn = W.QLabel("选择“无”时，大文件可能丢数据"); self.flowwarn.setObjectName("warn"); f.addRow("", self.flowwarn)
        self.refresh(); self.port.setCurrentText(st.conn.port)
        self.port.currentTextChanged.connect(self.changed); self.baud.currentTextChanged.connect(self.changed)
        lay.addWidget(g)
        t = W.QGroupBox("连接测试"); tl = W.QVBoxLayout(t)
        tl.addWidget(muted("打开串口并发送一个 10mm 方块（只喷墨，不动刀）。HP-GL 是单向链路，软件无法自行确认机器收到，需要你确认机器是否动作。"))
        row = W.QHBoxLayout(); self.tb = W.QPushButton("测试连接"); self.tb.clicked.connect(self.test)
        self.tst = W.QLabel(); row.addWidget(self.tb); row.addWidget(self.tst, 1); tl.addLayout(row)
        self.tmsg = W.QLabel(); self.tmsg.setWordWrap(True); self.tmsg.setObjectName("err"); self.tmsg.hide(); tl.addWidget(self.tmsg)
        lay.addWidget(t); self.show_state(); self._ready = True; self.flowwarn.setVisible(self.cur_flow() == 'none')
        c = W.QGroupBox("设备能力（只读）"); cl = W.QFormLayout(c)
        for a, b in (("刀压 / 切割速度", "软件不下发，请在 ST-1200PQ 面板设置"), ("半切、虚线切", "不支持"), ("机器完成状态查询", "关闭，需人工确认（待实机验证）"),
                     ("工具切换", "暂停，提示操作员在面板切换（SP 自动切换待实机验证后开放）")):
            cl.addRow(a, W.QLabel(b))
        lay.addWidget(c)
        a = W.QGroupBox("高级：笔号映射与刀尖"); al = W.QFormLayout(a)
        self.ip = W.QSpinBox(); self.ip.setRange(1, 8); self.ip.setValue(st.dev.ink_pen)
        self.kp = W.QSpinBox(); self.kp.setRange(1, 8); self.kp.setValue(st.dev.knife_pen)
        self.tip = dspin(st.dev.tip_offset, 0, 10, 0.1, 2); self.oc = dspin(st.dev.overcut, 0, 10, 0.1, 2)
        for n, w in (("喷墨笔号", self.ip), ("切刀笔号", self.kp), ("刀尖偏距（mm）", self.tip), ("过切量（mm）", self.oc)):
            al.addRow(n, w)
        al.addRow("", muted("默认值是保守值。刀尖偏距和过切请用标定矩形实测后填写；切割线偏移在主界面“切割设置”里设置。"))
        lay.addWidget(a)
        bb = W.QDialogButtonBox(W.QDialogButtonBox.Save | W.QDialogButtonBox.Cancel); bb.accepted.connect(self.ok); bb.rejected.connect(self.reject)
        lay.addWidget(bb)

    def refresh(self):
        cur = self.port.currentText(); self.port.clear(); self.port.addItems(sender.list_ports() or ["COM3"])
        if cur: self.port.setCurrentText(cur)

    def cur_flow(self):
        return next(k for k, r in self.flow.items() if r.isChecked())

    def changed(self, *_):
        if not getattr(self, '_ready', False): return
        self.flowwarn.setVisible(self.cur_flow() == "none")
        c = self.st.conn
        if (self.port.currentText(), int(self.baud.currentText()), self.cur_flow()) != c.key():
            c.last_test = "未测试"; self.show_state()

    def show_state(self):
        col = {"未测试": "#5B6475", "通过": "#1E7B3A", "未通过": "#B3261E"}[self.st.conn.last_test]
        self.tst.setText(f"<span style='color:{col}'>{self.st.conn.last_test}</span>")

    def apply(self):
        c = self.st.conn; c.port, c.baud, c.flow = self.port.currentText(), int(self.baud.currentText()), self.cur_flow()

    def test(self):
        self.tmsg.hide(); self.apply()
        ok, msg = sender.test_connection(self.st.conn)
        if not ok:
            self.st.conn.last_test = "未通过"; self.tmsg.setText(f"无法打开或发送：{msg}\n排查：核对机器面板的波特率和流控，检查串口线和端口号。"); self.tmsg.show(); self.show_state(); return
        r = W.QMessageBox.question(self, "连接测试", "测试图已发送。机器是否已动作（喷出方块）？", W.QMessageBox.Yes | W.QMessageBox.No)
        if r == W.QMessageBox.Yes:
            self.st.conn.last_test = "通过"
        else:
            self.st.conn.last_test = "未通过"
            self.tmsg.setText("排查：① 核对机器面板的波特率和流控，与本页一致；② 检查串口线和端口号；③ 确认机器处于待机状态、纸已装好。"); self.tmsg.show()
        log.info("连接测试 %s %s", self.st.conn.port, self.st.conn.last_test); self.show_state()

    def ok(self):
        self.apply(); d = self.st.dev
        d.ink_pen, d.knife_pen, d.tip_offset, d.overcut = self.ip.value(), self.kp.value(), self.tip.value(), self.oc.value()
        self.st.save(); self.accept()


# ---------------------------------------------------------------- 运行
class RunDialog(W.QDialog):
    ev = Signal(str, object)
    ask = Signal(int)

    def __init__(self, st, segs, parent=None):
        super().__init__(parent); self.st, self.segs = st, segs
        self.setWindowTitle("作业运行"); self.resize(640, 560); self.setModal(True)
        lay = W.QVBoxLayout(self)
        self.stage = W.QLabel("准备中…"); self.stage.setStyleSheet("font-weight:700;font-size:15px"); lay.addWidget(self.stage)
        self.bar = W.QProgressBar(); lay.addWidget(self.bar)
        self.logv = W.QPlainTextEdit(); self.logv.setReadOnly(True); lay.addWidget(self.logv, 1)
        self.note = W.QLabel("停止只会让软件不再发送后续数据；机器缓冲里已有的指令仍会执行，请用机器面板暂停或急停。")
        self.note.setObjectName("warn"); self.note.setWordWrap(True); lay.addWidget(self.note)
        h = W.QHBoxLayout(); self.stopb = W.QPushButton("停止"); self.stopb.setStyleSheet("background:#B3261E;color:#fff;border:none")
        self.closeb = W.QPushButton("关闭"); self.closeb.setEnabled(False); h.addWidget(self.stopb); h.addStretch(); h.addWidget(self.closeb); lay.addLayout(h)
        self.stopb.clicked.connect(self.do_stop); self.closeb.clicked.connect(self.accept)
        self.total = sum(len(s.ink) + len(s.cut) + len(s.split) for s in segs); self.bar.setMaximum(max(1, self.total))
        self.ev.connect(self.on_ev); self.ask.connect(self.on_ask)
        self.gate = threading.Event(); self.answer = False
        self.sd = None; self.stopped = False
        self.th = threading.Thread(target=self.work, daemon=True); self.th.start()

    def say(self, t):
        self.logv.appendPlainText(t); log.info(t)

    def work(self):
        c = self.st.conn
        holder = {}
        def opener(cn):
            s = sender.open_port(cn); holder["s"] = s; return s
        def confirm(i):
            self.gate.clear(); self.ask.emit(i); self.gate.wait(); return self.answer and not self.stopped
        # Sender 在 run_job 内创建；这里用事件拿到 stop 句柄
        self._sd_ready = None
        import types
        orig = sender.Sender
        outer = self
        class Hook(orig):
            def __init__(s2, *a, **k):
                super().__init__(*a, **k); outer.sd = s2
        sender.Sender = Hook
        try:
            sender.run_job(c, self.segs, self.st.cs.cut_on, confirm, on_event=lambda k, v: self.ev.emit(k, v))
        finally:
            sender.Sender = orig

    def on_ask(self, i):
        self.stage.setText(f"段 {i + 1}：喷墨完成，等待换刀")
        r = W.QMessageBox.warning(self, "请确认机器已停止，并切换到切刀",
                                  f"段 {i + 1} 喷墨数据已发完。\n请等机器完全停止，在机器面板把工具切换为切刀，然后点“确认”继续。\n点“取消”将不再发送切割数据。",
                                  W.QMessageBox.Ok | W.QMessageBox.Cancel)
        self.answer = r == W.QMessageBox.Ok
        self.say(f"段 {i + 1}：操作员{'已确认换刀' if self.answer else '取消，不发送切割数据'}")
        self.gate.set()

    def on_ev(self, k, v):
        names = {"ink": "喷墨", "cut": "沿切割线切裁片", "split": "切分割线"}
        if k == "stage":
            i, s = v; self.stage.setText(f"段 {i + 1}：{names[s]}"); self.say(f"段 {i + 1} {names[s]} 开始发送")
        elif k == "bytes":
            self.bar.setValue(min(self.total, v))
        elif k == "start": self.say("串口已打开，开始发送")
        elif k == "done": self.stage.setText("全部数据已发送"); self.say(f"完成，共发送 {v} 字节。请在机器上确认实际执行完毕。"); self.fin()
        elif k == "stopped": self.stage.setText("已停止"); self.say(f"已停止，已发送 {v} 字节。机器可能仍在执行缓冲中的指令，请用面板暂停或急停。"); self.fin()
        elif k == "cancel": self.stage.setText("已取消"); self.fin()
        elif k == "error": self.stage.setText("出错"); self.say("错误：" + str(v)); self.fin()

    def fin(self):
        self.stopb.setEnabled(False); self.closeb.setEnabled(True)

    def do_stop(self):
        self.stopped = True
        if self.sd: self.sd.stop()
        self.answer = False; self.gate.set(); self.say("用户点击停止")
        self.stage.setText("正在停止…")

    def reject(self):
        if self.closeb.isEnabled(): super().reject()


# ---------------------------------------------------------------- 输出确认
class OutputDialog(W.QDialog):
    def __init__(self, st: State, lay, segs, ck, parent=None):
        super().__init__(parent); self.st, self.lay, self.segs, self.ck = st, lay, segs, ck
        self.setWindowTitle("输出确认"); self.resize(760, 700)
        v = W.QVBoxLayout(self)
        g = W.QGroupBox("任务摘要"); f = W.QFormLayout(g); lp, cs = st.lp, st.cs
        f.addRow("纸宽 / 边距", W.QLabel(f"{lp.paper_w:g}mm / {lp.margin:g}mm"))
        f.addRow("作业段", W.QLabel(f"{len(segs)} 段（" + "，".join(f"{s.name} 约 {s.length:.0f}mm" for s in segs) + "）"))
        f.addRow("工序", W.QLabel("喷墨 → 沿切割线切裁片 → 切分割线" if cs.cut_on else "只喷墨"))
        f.addRow("切割设置", W.QLabel(f"切割：开 · 切割线偏移：外偏 {cs.cut_offset:g}mm · 分割线：{'切' if cs.split_cut else '不切'}" if cs.cut_on else "切割：关"))
        v.addWidget(g)
        r = W.QGroupBox("校验结果"); rl = W.QVBoxLayout(r)
        if ck.blocking:
            for b in ck.blocking:
                l = W.QLabel("✖ " + b); l.setObjectName("err"); l.setWordWrap(True); rl.addWidget(l)
        else:
            l = W.QLabel("● 无阻塞项，可以输出"); l.setObjectName("ok"); rl.addWidget(l)
        self.acks = []
        v.addWidget(r)
        m = W.QGroupBox("输出方式"); ml = W.QVBoxLayout(m)
        self.rs = W.QRadioButton("发送到机器：经串口分块发送并按流控等待。运行时可随时点“停止”，已发出的指令需用机器面板暂停或急停")
        self.rv = W.QRadioButton("保存 PLT 文件：不需要连接机器。默认单个文件，可按工序拆成多个供 U 盘脱机执行")
        (self.rs if st.method == "send" else self.rv).setChecked(True)
        for x in (self.rs, self.rv): x.toggled.connect(self.refresh); ml.addWidget(x)
        self.sendbox = W.QWidget(); sl = W.QVBoxLayout(self.sendbox); sl.setContentsMargins(20, 0, 0, 0)
        self.conn_l = W.QLabel(); sl.addWidget(self.conn_l)
        self.skip = W.QCheckBox("本次跳过连接测试（记入日志）"); self.skip.toggled.connect(self.refresh); sl.addWidget(self.skip)
        for t in ck.warnings:
            cb = W.QCheckBox(t); cb.setStyleSheet("background:#FFF4D6;padding:4px;color:#5C3800"); cb.toggled.connect(self.refresh); self.acks.append(cb); sl.addWidget(cb)
        ml.addWidget(self.sendbox)
        self.savebox = W.QWidget(); fl = W.QFormLayout(self.savebox)
        self.dir = W.QLineEdit(S.load().get("save_dir", os.path.expanduser("~")))
        bd = W.QPushButton("浏览…"); bd.clicked.connect(self.pick); hh = W.QHBoxLayout(); hh.addWidget(self.dir, 1); hh.addWidget(bd); fl.addRow("保存位置", hh)
        self.name = W.QLineEdit("排版结果.plt"); fl.addRow("文件名", self.name)
        self.split = W.QCheckBox("按作业段和工序拆成多个文件（文件名用 8.3 规则，并附执行顺序清单）"); fl.addRow("", self.split)
        ml.addWidget(self.savebox); v.addWidget(m); v.addStretch()
        h = W.QHBoxLayout(); self.hint = muted(""); h.addWidget(self.hint, 1)
        self.go = W.QPushButton("开始输出"); self.go.setObjectName("primary"); self.go.clicked.connect(self.run)
        cb = W.QPushButton("返回修改"); cb.clicked.connect(self.reject); h.addWidget(cb); h.addWidget(self.go); v.addLayout(h)
        self.refresh()

    def pick(self):
        d = W.QFileDialog.getExistingDirectory(self, "选择保存位置", self.dir.text())
        if d: self.dir.setText(d)

    def sending(self): return self.rs.isChecked()

    def conn_ok(self):
        c = self.st.conn
        if c.last_test == "通过": return True, "● 连接测试：通过"
        if self.skip.isChecked(): return True, "连接测试：本次已跳过"
        return False, f"✖ 连接测试：{c.last_test}。请先到“设备配置”完成连接测试，或勾选“本次跳过”"

    def refresh(self, *_):
        s = self.sending(); self.sendbox.setVisible(s); self.savebox.setVisible(not s)
        ok, msg = self.conn_ok(); self.conn_l.setText(f"{msg}（{self.st.conn.port} · {self.st.conn.baud}）")
        self.conn_l.setObjectName("ok" if ok else "err"); self.conn_l.setStyleSheet("")
        self.conn_l.setStyleSheet("color:#1E7B3A" if ok else "background:#FDECEA;color:#8A1C14;padding:4px")
        self.skip.setVisible(not self.st.conn.last_test == "通过")
        blocked = bool(self.ck.blocking)
        if s:
            ready = (not blocked) and ok and all(a.isChecked() for a in self.acks)
            self.go.setText("开始输出"); self.go.setEnabled(ready)
            self.hint.setText("全部警告项已确认" if ready else ("存在阻塞项" if blocked else "请先通过连接测试并确认全部警告项"))
        else:
            self.go.setText("保存 PLT 文件"); self.go.setEnabled(not blocked); self.hint.setText("保存后显示完整文件路径")

    def run(self):
        st = self.st; st.method = "send" if self.sending() else "save"; st.save()
        if self.sending():
            if self.skip.isChecked() and st.conn.last_test != "通过": log.warning("本次跳过连接测试")
            RunDialog(st, self.segs, self).exec(); self.accept(); return
        try:
            folder = self.dir.text(); os.makedirs(folder, exist_ok=True)
            d = S.load(); d["save_dir"] = folder; S.save(d)
            if self.split.isChecked():
                files = save_split(self.segs, folder, os.path.splitext(self.name.text())[0], st.dev)
            else:
                nm = self.name.text() if self.name.text().lower().endswith((".plt", ".hpg", ".hgl")) else self.name.text() + ".plt"
                files = save_single(self.segs, os.path.join(folder, nm), st.dev)
        except Exception as e:
            W.QMessageBox.critical(self, "保存失败", str(e)); return
        log.info("保存 PLT：%s", files)
        W.QMessageBox.information(self, "已保存", "已保存：\n" + "\n".join(files)); self.accept()


# ---------------------------------------------------------------- 主窗口
class Preview(W.QGraphicsView):
    def __init__(self):
        super().__init__(); self.setScene(W.QGraphicsScene()); self.setRenderHint(QtGui.QPainter.Antialiasing)
        self.setBackgroundBrush(QtGui.QColor("#F7F8FA")); self.setDragMode(W.QGraphicsView.ScrollHandDrag)

    def wheelEvent(self, e):
        f = 1.15 if e.angleDelta().y() > 0 else 1 / 1.15; self.scale(f, f)

    def draw(self, lay, cs, lp):
        sc = self.scene(); sc.clear()
        if not lay.strips:
            sc.addText("请先导入 PLT 纸样文件"); return
        L = max(s.y1 for s in lay.strips) + lp.margin
        # 屏幕 x = 走纸方向，屏幕 y = 纸宽方向（与界面设计一致）
        sc.addRect(0, 0, L, lp.paper_w, QtGui.QPen(QtGui.QColor("#B8BDC8")), QtGui.QBrush(Qt.white))
        sc.addRect(0, lp.margin, L, lp.paper_w - 2 * lp.margin, QtGui.QPen(QtGui.QColor("#C6CBD5"), 0, Qt.DashLine))
        pb = QtGui.QPen(BLUE, 0); pb.setCosmetic(True); pr = QtGui.QPen(RED, 0); pr.setCosmetic(True); pr.setWidthF(1.6)
        def path(pts, close=False):
            p = QtGui.QPainterPath(QtCore.QPointF(pts[0][1], pts[0][0]))
            for x, y in pts[1:]: p.lineTo(y, x)
            return p
        for st in lay.strips:
            for pl in st.placed:
                import math as m
                c, s_ = m.cos(m.radians(pl.ang)), m.sin(m.radians(pl.ang))
                tr = lambda pts: [(x * c - y * s_ + pl.ox, x * s_ + y * c + pl.oy) for x, y in pts]
                sc.addPath(path(list(pl.outer.exterior.coords)), pb)
                for k in pl.piece.ink_strokes: sc.addPath(path(tr(k.pts)), pb)
                if cs.cut_on: sc.addPath(path(list(pl.cut.exterior.coords)), pr)
                t = sc.addSimpleText(pl.piece.name); t.setBrush(BLUE); t.setScale(2.0)
                cx, cy = pl.outer.centroid.x, pl.outer.centroid.y; t.setPos(cy - 40, cx)
            if st.split_y is not None:
                pen = QtGui.QPen(RED if (cs.cut_on and cs.split_cut) else GREY, 0, Qt.SolidLine if (cs.cut_on and cs.split_cut) else Qt.DashLine)
                pen.setCosmetic(True); pen.setWidthF(1.6)
                sc.addLine(st.split_y, 0, st.split_y, lp.paper_w, pen)
        self.setSceneRect(-20, -20, L + 40, lp.paper_w + 40); self.fitInView(self.sceneRect(), Qt.KeepAspectRatio)


class MainWindow(W.QMainWindow):
    def __init__(self):
        super().__init__(); self.st = State(); self.setWindowTitle("纸样唛架排版切割 · 斯米特 ST-1200PQ"); self.resize(1360, 860)
        self.lay = None; self.segs = []; self.ck = None; self._busy = False
        root = W.QWidget(); self.setCentralWidget(root); g = W.QHBoxLayout(root)
        left = W.QVBoxLayout()
        lw = W.QWidget(); lw.setLayout(left)
        sa = W.QScrollArea(); sa.setWidget(lw); sa.setWidgetResizable(True); sa.setFixedWidth(390); sa.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff); sa.setFrameShape(W.QFrame.NoFrame); g.addWidget(sa)
        st = self.st
        b = W.QGroupBox("纸张"); f = W.QFormLayout(b)
        self.w = dspin(st.lp.paper_w, 300, 1200, 10, 0); self.m = dspin(st.lp.margin, 0, 100, 1, 0)
        f.addRow("纸宽（mm）", self.w); f.addRow("左右边距（mm）", self.m); f.addRow("", muted("最大 1200mm，窄卷可选 900mm")); left.addWidget(b)
        b = W.QGroupBox("纸样文件"); self.fl = W.QVBoxLayout(b)
        ib = W.QPushButton("导入 PLT…"); ib.clicked.connect(self.import_files); self.fl.addWidget(ib); left.addWidget(b)
        b = W.QGroupBox("排版参数"); f = W.QFormLayout(b)
        self.gap = dspin(st.lp.gap, 0, 100, 0.5); self.res = dspin(st.lp.reserve, 0, 100, 0.5)
        f.addRow("裁片间距（mm）", self.gap); f.addRow("分割线预留（mm）", self.res); f.addRow("", muted(f"裁片间距下限 {min_gap():g}mm"))
        hr = W.QHBoxLayout(); self.ang = {}
        for a in (0, 90, 180, 270):
            c = W.QCheckBox(f"{a}°"); c.setChecked(a in st.lp.angles); hr.addWidget(c); self.ang[a] = c
        f.addRow("允许旋转", hr); f.addRow("", muted("180°、270° 会使文字倒置"))
        rb = W.QPushButton("重新自动排版"); rb.setObjectName("primary"); rb.clicked.connect(self.relayout); f.addRow(rb)
        f.addRow(muted("<b>分割线预留的定义</b><br>分割线中心线到其两侧最近裁片切割线的距离，两侧各取该值。相邻条带之间的空白带宽度 = 2 × 预留值，分割线刀路在空白带中线。不得小于裁片间距。"))
        left.addWidget(b)
        b = W.QGroupBox("切割设置"); f = W.QFormLayout(b)
        h = W.QHBoxLayout(); self.on = W.QPushButton("开"); self.off = W.QPushButton("关")
        for x in (self.on, self.off): x.setCheckable(True); h.addWidget(x)
        f.addRow("切割", h)
        self.off_sp = dspin(st.cs.cut_offset, 0, 20, 0.5); f.addRow("切割线偏移（mm，外偏）", self.off_sp)
        f.addRow("", muted("切割线 = 外轮廓向外偏移该值，原轮廓线仍由喷墨绘制"))
        h = W.QHBoxLayout(); self.sc = W.QPushButton("切"); self.sn = W.QPushButton("不切")
        for x in (self.sc, self.sn): x.setCheckable(True); h.addWidget(x)
        f.addRow("分割线", h); self.hint = muted(""); f.addRow(self.hint); left.addWidget(b); left.addStretch()
        mid = W.QVBoxLayout(); g.addLayout(mid, 1); self.pv = Preview(); mid.addWidget(self.pv, 1); self.info = muted(""); mid.addWidget(self.info)
        right = W.QVBoxLayout(); rw = W.QWidget(); rw.setLayout(right); rw.setFixedWidth(280); g.addWidget(rw)
        b = W.QGroupBox("元素分类"); self.cls = W.QVBoxLayout(b); right.addWidget(b)
        b = W.QGroupBox("校验"); self.val = W.QVBoxLayout(b); right.addWidget(b)
        b = W.QGroupBox("作业段"); self.sg = W.QVBoxLayout(b); right.addWidget(b); right.addStretch()
        sb = self.statusBar(); self.summary = W.QLabel(); sb.addWidget(self.summary, 1)
        db = W.QPushButton("设备配置"); db.clicked.connect(self.device); sb.addPermanentWidget(db)
        nb = W.QPushButton("下一步：输出确认"); nb.setObjectName("primary"); nb.clicked.connect(self.output); sb.addPermanentWidget(nb)
        self.on.clicked.connect(lambda: self.set_cut(True)); self.off.clicked.connect(lambda: self.set_cut(False))
        self.sc.clicked.connect(lambda: self.set_split(True)); self.sn.clicked.connect(lambda: self.set_split(False))
        self.sync_buttons()
        self.timer = QtCore.QTimer(self); self.timer.setSingleShot(True); self.timer.timeout.connect(self.relayout)
        for wg in (self.w, self.m, self.gap, self.res, self.off_sp): wg.valueChanged.connect(lambda *_: self.timer.start(500))
        for c in self.ang.values(): c.toggled.connect(lambda *_: self.timer.start(300))

    def sync_buttons(self):
        cs = self.st.cs
        self.on.setChecked(cs.cut_on); self.off.setChecked(not cs.cut_on)
        self.sc.setChecked(cs.split_cut); self.sn.setChecked(not cs.split_cut)
        self.sc.setEnabled(cs.cut_on); self.sn.setEnabled(cs.cut_on); self.off_sp.setEnabled(cs.cut_on)
        self.hint.setText("先喷墨（含原轮廓线），再换刀沿切割线切裁片" if cs.cut_on else "只喷墨出图，不需要换刀")

    def set_cut(self, v): self.st.cs.cut_on = v; self.sync_buttons(); self.relayout()
    def set_split(self, v): self.st.cs.split_cut = v; self.sync_buttons(); self.relayout()

    def collect(self):
        lp, cs = self.st.lp, self.st.cs
        lp.paper_w, lp.margin, lp.gap, lp.reserve = self.w.value(), self.m.value(), self.gap.value(), self.res.value()
        lp.angles = tuple(a for a, c in self.ang.items() if c.isChecked()) or (0,)
        cs.cut_offset = self.off_sp.value()
        if any(a in lp.angles for a in (180, 270)) and not getattr(self, "_rot_ok", False):
            if W.QMessageBox.question(self, "文字会倒置", "180°、270° 会使文字倒置，确认开启？") == W.QMessageBox.Yes: self._rot_ok = True
            else:
                for a in (180, 270): self.ang[a].blockSignals(True); self.ang[a].setChecked(False); self.ang[a].blockSignals(False)
                lp.angles = tuple(a for a, c in self.ang.items() if c.isChecked()) or (0,)

    def import_files(self):
        fs, _ = W.QFileDialog.getOpenFileNames(self, "导入 PLT", S.load().get("open_dir", ""), "HPGL (*.plt *.hpg *.hgl *.PLT);;所有文件 (*)")
        for p in fs:
            try:
                name = os.path.splitext(os.path.basename(p))[0]
                if name in self.st.files: name += f"_{len(self.st.files)}"
                ps = build_pieces(parse_hpgl(open(p, "rb").read()), name)
                if not ps: W.QMessageBox.warning(self, "导入", f"{p} 中没有找到闭合的裁片轮廓"); continue
                self.st.files[name] = ps; self.st.paths[name] = p
            except Exception as e:
                log.exception("导入失败"); W.QMessageBox.critical(self, "导入失败", f"{p}\n{e}")
        if fs:
            d = S.load(); d["open_dir"] = os.path.dirname(fs[0]); S.save(d)
        self.refresh_files(); self.relayout()

    def refresh_files(self):
        while self.fl.count() > 1:
            it = self.fl.takeAt(0)
            if it.widget(): it.widget().deleteLater()
        for name, ps in self.st.files.items():
            r = W.QWidget(); h = W.QHBoxLayout(r); h.setContentsMargins(0, 0, 0, 0)
            h.addWidget(W.QLabel(f"{name}.plt\n{len(ps)} 个裁片"), 1)
            rb = W.QPushButton("移除"); rb.clicked.connect(lambda _=0, n=name: self.remove(n)); h.addWidget(rb)
            self.fl.insertWidget(self.fl.count() - 1, r)

    def remove(self, n): self.st.files.pop(n, None); self.refresh_files(); self.relayout()

    def relayout(self):
        if self._busy: return
        self._busy = True; W.QApplication.setOverrideCursor(Qt.WaitCursor)
        try:
            self.collect(); st = self.st
            self.lay = run_layout(st.files, st.lp, st.cs)
            self.segs = build_segments(self.lay, st.cs, st.dev, st.lp)
            self.ck = validate(self.lay, st.lp, st.cs, calibrated=False)
            self.pv.draw(self.lay, st.cs, st.lp); self.panels(); st.save()
        except Exception as e:
            log.exception("排版失败"); W.QMessageBox.critical(self, "排版失败", str(e))
        finally:
            self._busy = False; W.QApplication.restoreOverrideCursor()

    def clear(self, lay):
        while lay.count():
            it = lay.takeAt(0)
            if it.widget(): it.widget().deleteLater()

    def panels(self):
        n, holes, other = classify_counts([p for s in self.lay.strips for p in [x.piece for x in s.placed]])
        self.clear(self.cls)
        for a, b, c in (("外轮廓（外偏生成切割线）", f"切割 · {n}" if self.st.cs.cut_on else f"喷墨 · {n}", "#B3261E"), ("内孔、省道", f"喷墨 · {holes}", "#1A4FB5"), ("文字、布纹线、剪口、对位", f"喷墨 · {other}", "#1A4FB5")):
            l = W.QLabel(f"{a}　<b style='color:{c}'>{b}</b>"); l.setWordWrap(True); self.cls.addWidget(l)
        self.clear(self.val)
        ck = self.ck
        if ck.blocking:
            for t in ck.blocking: l = W.QLabel("✖ " + t); l.setObjectName("err"); l.setWordWrap(True); self.val.addWidget(l)
        else:
            l = W.QLabel("● 无阻塞项"); l.setObjectName("ok"); self.val.addWidget(l)
        for t in ck.warnings: l = W.QLabel(t); l.setObjectName("warn"); l.setWordWrap(True); self.val.addWidget(l)
        self.clear(self.sg)
        for s in self.segs: self.sg.addWidget(W.QLabel(f"段 {s.index + 1} · {s.name}　约 {s.length:.0f}mm"))
        total = max([s.y1 for s in self.lay.strips] or [0]) + self.st.lp.margin
        self.info.setText(f"纸宽 {self.st.lp.paper_w:g}mm（图中纵向）· 总长约 {total:.0f}mm · {len(self.segs)} 个作业段　　红线：切割线　蓝线：喷墨内容")
        cs = self.st.cs
        self.summary.setText(f"切割：开 · 偏移 {cs.cut_offset:g}mm · 分割线：{'切' if cs.split_cut else '不切'} · {len(self.segs)} 个作业段" if cs.cut_on else f"切割：关 · 只喷墨出图 · {len(self.segs)} 个作业段")

    def device(self): DeviceDialog(self.st, self).exec(); self.st.save()

    def output(self):
        if not self.segs: W.QMessageBox.information(self, "提示", "请先导入 PLT 纸样文件"); return
        self.relayout(); OutputDialog(self.st, self.lay, self.segs, self.ck, self).exec()


def main():
    S.setup_logging()
    app = W.QApplication(sys.argv); app.setStyleSheet(QSS)
    w = MainWindow(); w.show(); sys.exit(app.exec())
