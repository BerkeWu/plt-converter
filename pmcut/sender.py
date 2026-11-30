"""串口发送、连接测试、作业运行。HP-GL 单向，无应答：软件只管发送，机器是否动作由人确认。"""
from __future__ import annotations
import threading, time, logging
from dataclasses import dataclass
import serial
from .job import split_blocks, Segment, DeviceProfile
from .hpgl import path_cmds

log = logging.getLogger("pmcut")


@dataclass
class Conn:
    port: str = "COM3"
    baud: int = 115200
    flow: str = "xon-xoff"    # xon-xoff / rts-cts / none
    last_test: str = "未测试"   # 未测试 / 通过 / 未通过

    def key(self):
        return (self.port, self.baud, self.flow)


def list_ports():
    from serial.tools import list_ports as lp
    return [p.device for p in lp.comports()]


def open_port(c: Conn, timeout=2, write_timeout=5):
    kw = dict(baudrate=c.baud, bytesize=8, parity="N", stopbits=1, timeout=timeout, write_timeout=write_timeout,
              xonxoff=(c.flow == "xon-xoff"), rtscts=(c.flow == "rts-cts"))
    if "://" in c.port:
        return serial.serial_for_url(c.port, **kw)
    return serial.Serial(c.port, **kw)


def explain(e: Exception) -> str:
    s = str(e)
    if "PermissionError" in s or "denied" in s.lower() or "拒绝访问" in s:
        return f"端口被占用或无权限：{s}"
    if "could not open" in s.lower() or "FileNotFound" in s or "找不到" in s:
        return f"端口不存在：{s}"
    return s


TEST_SQUARE = "IN;SP1;" + path_cmds([(20, 20), (30, 20), (30, 30), (20, 30), (20, 20)]) + "PU;"


class Stopped(Exception):
    pass


class Sender:
    def __init__(self, conn: Conn, block=6144, opener=open_port):
        self.conn, self.block, self.opener = conn, block, opener
        self.ser = None
        self.stop_ev = threading.Event()
        self.sent = 0

    def open(self):
        self.ser = self.opener(self.conn)

    def close(self):
        if self.ser:
            try:
                self.ser.close()
            finally:
                self.ser = None

    def stop(self):
        """立即停止发送后续数据；机器缓冲区里已有的指令仍会执行。"""
        self.stop_ev.set()

    def send(self, data: str, on_progress=None):
        for b in split_blocks(data, self.block):
            raw = b.encode("latin-1")
            off = 0
            while off < len(raw):
                if self.stop_ev.is_set():
                    raise Stopped()
                n = self.ser.write(raw[off:off + 1024])
                off += n if n else len(raw[off:off + 1024])
                self.sent += n if n else 0
                if on_progress:
                    on_progress(self.sent)
            try:
                self.ser.flush()
            except Exception:
                pass


def test_connection(conn: Conn, opener=open_port):
    """打开串口并发送 10mm 喷墨方块。返回 (ok, 提示)。机器是否动作由操作员确认。"""
    s = Sender(conn, opener=opener)
    try:
        s.open()
        s.send(TEST_SQUARE)
        return True, "测试图已发送"
    except Exception as e:
        return False, explain(e)
    finally:
        s.close()


def run_job(conn: Conn, segs, cut_on: bool, confirm_tool_switch, on_event=None, opener=open_port, block=6144):
    """逐段：喷墨 →（切割开）等人确认机器已停并换刀 → 切裁片 → 分割线。
    confirm_tool_switch(seg_index)->bool；返回 False 视为用户取消。返回 Sender（便于读取 sent）。"""
    sd = Sender(conn, block=block, opener=opener)
    ev = on_event or (lambda *a: None)
    try:
        sd.open()
        ev("start", None)
        for s in segs:
            ev("stage", (s.index, "ink"))
            sd.send(s.ink, lambda n: ev("bytes", n))
            if not cut_on:
                continue
            ev("wait", s.index)
            if not confirm_tool_switch(s.index):
                ev("cancel", s.index)
                return sd
            ev("stage", (s.index, "cut"))
            sd.send(s.cut, lambda n: ev("bytes", n))
            if s.split:
                ev("stage", (s.index, "split"))
                sd.send(s.split, lambda n: ev("bytes", n))
        ev("done", sd.sent)
    except Stopped:
        ev("stopped", sd.sent)
    except Exception as e:
        ev("error", explain(e))
        log.exception("发送失败")
    finally:
        sd.close()
    return sd
