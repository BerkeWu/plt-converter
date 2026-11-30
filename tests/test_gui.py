import os, sys, time
os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, os.path.dirname(os.path.dirname(__file__))); sys.path.insert(0, os.path.dirname(__file__))
from PySide6 import QtWidgets as W
from pmcut import gui
from pmcut.job import build_segments, run_layout
from test_core import pieces_from

app = W.QApplication.instance() or W.QApplication([])


def make_state():
    st = gui.State(); st.conn = gui.Conn(port="loop://", flow="none", last_test="通过")
    st.files = {"A": pieces_from(3), "B": pieces_from(2, "B")}
    return st


def test_main_window_and_layout():
    w = gui.MainWindow(); w.st.files = make_state().files; w.refresh_files(); w.relayout()
    assert len(w.segs) == 2 and not w.ck.blocking
    w.set_cut(False); assert all(s.cut == "" for s in w.segs)
    w.set_cut(True); w.set_split(False); assert w.segs[0].split == ""


def test_run_dialog_loopback(monkeypatch):
    st = make_state(); lay = run_layout(st.files, st.lp, st.cs); segs = build_segments(lay, st.cs, st.dev, st.lp)
    monkeypatch.setattr(W.QMessageBox, "warning", lambda *a, **k: W.QMessageBox.Ok)
    d = gui.RunDialog(st, segs)
    t0 = time.time()
    while d.th.is_alive() and time.time() - t0 < 20:
        app.processEvents(); time.sleep(0.02)
    app.processEvents()
    assert d.stage.text() == "全部数据已发送", d.logv.toPlainText()
    assert "已确认换刀" in d.logv.toPlainText() and d.closeb.isEnabled()


def test_run_dialog_cancel(monkeypatch):
    st = make_state(); lay = run_layout(st.files, st.lp, st.cs); segs = build_segments(lay, st.cs, st.dev, st.lp)
    monkeypatch.setattr(W.QMessageBox, "warning", lambda *a, **k: W.QMessageBox.Cancel)
    d = gui.RunDialog(st, segs)
    t0 = time.time()
    while d.th.is_alive() and time.time() - t0 < 20:
        app.processEvents(); time.sleep(0.02)
    app.processEvents()
    assert d.stage.text() == "已取消"


def test_output_blocked_until_tested():
    st = make_state(); st.conn.last_test = "未测试"
    lay = run_layout(st.files, st.lp, st.cs); segs = build_segments(lay, st.cs, st.dev, st.lp)
    from pmcut.job import validate
    ck = validate(lay, st.lp, st.cs)
    o = gui.OutputDialog(st, lay, segs, ck)
    o.rs.setChecked(True); o.refresh(); assert not o.go.isEnabled()
    o.skip.setChecked(True)
    for a in o.acks: a.setChecked(True)
    assert o.go.isEnabled()
    o.skip.setChecked(False); assert not o.go.isEnabled()
    o.rv.setChecked(True); o.refresh(); assert o.go.isEnabled()       # 保存不受连接状态影响
