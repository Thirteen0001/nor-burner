# -*- coding: utf-8 -*-
import argparse
import sys
import threading
import time
import serial
import serial.tools.list_ports

BAUD = 115200
FORBIDDEN = ("COM1", "COM1:")

PIN_MAP = [
    ("CE1", "PG6", "ce"),
    ("CE2", "PG7", "ce"),
    ("CE3", "PG8", "ce"),
    ("CE4", "PG9", "ce"),
    ("CE5", "PG10", "ce"),
    ("RESET", "PG11", "ctl"),
    ("OE", "PD4", "ctl"),
    ("WE", "PD5", "ctl"),
    ("A0", "PF0", "addr"),
    ("A1", "PF1", "addr"),
    ("A2", "PF2", "addr"),
    ("A3", "PF3", "addr"),
    ("A4", "PF4", "addr"),
    ("A5", "PF5", "addr"),
    ("A6", "PF12", "addr"),
    ("A7", "PF13", "addr"),
    ("A8", "PF14", "addr"),
    ("A9", "PF15", "addr"),
    ("A10", "PG0", "addr"),
    ("A11", "PG1", "addr"),
    ("A12", "PG2", "addr"),
    ("A13", "PG3", "addr"),
    ("A14", "PG4", "addr"),
    ("A15", "PG5", "addr"),
    ("A16", "PG12", "addr"),
    ("A17", "PC0", "addr"),
    ("A18", "PC1", "addr"),
    ("A19", "PE3", "addr"),
    ("A20", "PE4", "addr"),
    ("A21", "PE5", "addr"),
    ("A22", "PE6", "addr"),
    ("DQ0", "PD14", "dq"),
    ("DQ1", "PD15", "dq"),
    ("DQ2", "PD0", "dq"),
    ("DQ3", "PD1", "dq"),
    ("DQ4", "PE7", "dq"),
    ("DQ5", "PE8", "dq"),
    ("DQ6", "PE9", "dq"),
    ("DQ7", "PE10", "dq"),
    ("DQ8", "PE11", "dq"),
    ("DQ9", "PE12", "dq"),
    ("DQ10", "PE13", "dq"),
    ("DQ11", "PE14", "dq"),
    ("DQ12", "PE15", "dq"),
    ("DQ13", "PD8", "dq"),
    ("DQ14", "PD9", "dq"),
    ("DQ15", "PD10", "dq"),
]
PIN_BY_NET = {n: (m, g) for n, m, g in PIN_MAP}

def list_ports():
    found = []
    for p in serial.tools.list_ports.comports():
        name = (p.device or "").upper()
        if name in ("COM1", "COM1:"):
            continue
        found.append(p)
    def score(p):
        d = ((p.description or "") + " " + (p.hwid or "") + " " + (p.device or "")).upper()
        vid = getattr(p, "vid", None)
        pid = getattr(p, "pid", None)
        s = 0
        if vid == 0x0483 and pid == 0x5740:
            s += 100
        if "STM32" in d or "VIRTUAL COMPORT" in d or "VID_0483" in d:
            s += 50
        if "COM5" in d:
            s += 20
        for k in ("USB", "CDC", "CH340", "CP210", "STM", "SERIAL"):
            if k in d:
                s += 5
        if "FTDI" in d or "VID_0403" in d or "0403:6001" in d:
            s -= 40
        return -s

    found.sort(key=score)
    return found

def auto_port():
    found = list_ports()
    if not found:
        return None
    return found[0].device

class Board:
    def __init__(self, port=None):
        self.port = port
        self.ser = None
        self.lock = threading.Lock()

    def open(self, port=None):
        if port:
            self.port = port
        if not self.port:
            self.port = auto_port()
        if not self.port:
            raise RuntimeError("No serial port found (COM1 is skipped). Connect the board USB CDC.")
        if self.port.upper() in ("COM1", "COM1:"):
            raise RuntimeError("COM1 is the motherboard port and must not be used.")
        self.ser = serial.Serial(self.port, BAUD, timeout=0.2, dsrdtr=False, rtscts=False)
        try:
            use_dtr = False
            for info in serial.tools.list_ports.comports():
                if (info.device or "").upper() == self.port.upper():
                    d = ((info.description or "") + " " + (info.hwid or "")).upper()
                    vid = getattr(info, "vid", None)
                    if vid == 0x0483 or "STM32" in d or "VIRTUAL COMPORT" in d or "VID_0483" in d:
                        use_dtr = True
                    break
            self.ser.dtr = use_dtr
            self.ser.rts = False
        except Exception:
            pass
        time.sleep(0.3)
        self.drain()
        return self.port

    def close(self):
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None

    def drain(self):
        if not self.ser:
            return
        try:
            self.ser.reset_input_buffer()
        except Exception:
            pass

    def send(self, cmd, wait_end=False, wait_ok=True, timeout=3.0):
        if not self.ser:
            raise RuntimeError("not connected")
        with self.lock:
            self.ser.reset_input_buffer()
            self.ser.write((cmd + "\r\n").encode("ascii"))
            self.ser.flush()
            lines = []
            deadline = time.time() + timeout
            last = time.time()
            done = False
            while time.time() < deadline:
                raw = self.ser.readline()
                if not raw:
                    if lines and (time.time() - last) > 0.35 and not wait_end:
                        break
                    continue
                last = time.time()
                try:
                    s = raw.decode("utf-8", "replace").strip()
                except Exception:
                    s = raw.decode("latin1", "replace").strip()
                if not s:
                    continue
                lines.append(s)
                if s.startswith("[pin] END"):
                    done = True
                    break
                if wait_ok and (s.startswith("[pin] OK") or s.startswith("[pin] ERR") or s.startswith("[pin] ID")):
                    if not wait_end:
                        done = True
                        # still a short drain for extra ID/OK
                        extra_until = time.time() + 0.25
                        while time.time() < extra_until:
                            raw2 = self.ser.readline()
                            if not raw2:
                                continue
                            s2 = raw2.decode("utf-8", "replace").strip()
                            if s2:
                                lines.append(s2)
                        break
            return lines

    def safe(self):
        return self.send("SAFE")

    def hold(self, slot):
        return self.send("HOLD %d" % slot)

    def set_pin(self, net, level):
        lv = "H" if str(level).upper() in ("H", "HIGH", "1") else "L"
        return self.send("PIN %s %s" % (net, lv))

    def stat(self):
        return self.send("STAT", wait_end=True, wait_ok=False, timeout=5.0)

    def ident(self, slot):
        return self.send("ID %d" % slot, wait_ok=True, timeout=8.0)

    def keep(self):
        return self.send("KEEP", wait_ok=False, timeout=0.8)


def parse_stat(lines):
    header = {}
    nets = {}
    for s in lines:
        if s.startswith("[pin] STAT"):
            for tok in s.split():
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    header[k] = v
        elif s.startswith("[pin] NET"):
            parts = s.split()
            if len(parts) >= 6:
                rec = {"net": parts[2], "mcu": parts[3]}
                for tok in parts[4:]:
                    if "=" in tok:
                        k, v = tok.split("=", 1)
                        rec[k] = v
                nets[rec["net"]] = rec
    return header, nets

def print_lines(lines):
    for s in lines:
        print(s)

def hold_until_enter(board, title):
    print(title)
    print("Holding for DMM. Press Enter (or Ctrl+C) to release to safe idle.")
    stop = {0: False}
    def keeper():
        while not stop[0]:
            try:
                board.keep()
            except Exception:
                pass
            for _ in range(10):
                if stop[0]:
                    return
                time.sleep(0.1)
    th = threading.Thread(target=keeper, daemon=True)
    th.start()
    try:
        sys.stdin.readline()
    except KeyboardInterrupt:
        print()
    stop[0] = True
    print_lines(board.safe())

def run_cli(args):
    if args.list:
        found = list_ports()
        if not found:
            print("No usable serial ports (COM1 skipped).")
            return 2
        for p in found:
            print("%s  %s" % (p.device, p.description or ""))
        return 0
    b = Board(args.port)
    port = b.open(args.port)
    print("Opened %s @ %d" % (port, BAUD))
    try:
        cmd = (args.command or "stat").lower()
        if cmd in ("safe", "release", "restore"):
            print_lines(b.safe())
        elif cmd == "stat":
            print_lines(b.stat())
        elif cmd == "keep":
            print_lines(b.keep())
        elif cmd == "hold":
            if args.slot is None:
                print("hold requires slot 1..5")
                return 2
            print_lines(b.hold(args.slot))
            if not args.once:
                hold_until_enter(b, "CE hold slot %d" % args.slot)
        elif cmd == "set":
            if not args.net or args.level is None:
                print("set requires NET and H/L")
                return 2
            print_lines(b.set_pin(args.net, args.level))
            if not args.once:
                hold_until_enter(b, "PIN %s held" % args.net)
        elif cmd in ("id", "ident", "identify"):
            if args.slot is None:
                print("id requires slot 1..5")
                return 2
            print_lines(b.ident(args.slot))
            if not args.once:
                hold_until_enter(b, "After ID, pins re-applied; waiting to release")
        else:
            print("unknown command")
            return 2
    finally:
        if args.once or (args.command or "").lower() in ("safe", "release", "restore", "stat", "keep"):
            b.close()
        else:
            b.close()
    return 0


def run_gui(default_port=None):
    import tkinter as tk
    from tkinter import ttk, messagebox, font as tkfont

    board = Board(default_port)
    keep_on = {0: False}
    var_st = {}

    T_TITLE = "上位机 - IQ-R/Q 扩展板引脚控制"
    T_PORT = "串口"
    T_CONN = "连接"
    T_DISC = "断开"
    T_REFRESH = "刷新状态"
    T_SAFE = "全部释放 / 恢复总线"
    T_HOLD = "保持该片选"
    T_ID = "只读识别"
    T_HIGH = "高"
    T_LOW = "低"
    T_CE = "片选 CE1-CE5（低有效）"
    T_CTL = "控制线 RESET# / OE# / WE#"
    T_ADDR = "地址线 A0-A22"
    T_DQ = "数据线 DQ0-DQ15"
    T_OCC = "占用"
    T_VAC = "空槽"
    T_SLOT = "槽"
    NOTE1 = "WP# 在原理图上已接到 VIO，不是软件脚；PG8 是 CE3，不是 WP。"
    NOTE2 = "断线或 5 秒无通信将自动回到安全态：全部 CE 拉高，RESET# / OE# / WE# 为高，并恢复 FSMC。"
    NOTE3 = "WE# 在任意 CE 为低时禁止拉低，以免对 Flash 写入。驱动 DQ 之前会先把 OE#、WE# 置高。"
    NOTE4 = "识别为只读 CFI/ID，会短暂使用总线，完成后回到当前保持状态。万用表测量请对 GND 测对应 MCU 脚。"
    NOTE5 = "本板槽 1/2/4 为占用，槽 3/5 为空槽。"

    def log(lines):
        if isinstance(lines, str):
            lines = [lines]
        for s in lines:
            txt.insert("end", s + "\n")
        txt.see("end")

    def do_keep():
        while keep_on[0]:
            try:
                if board.ser:
                    board.keep()
            except Exception:
                pass
            for _ in range(10):
                if not keep_on[0]:
                    return
                time.sleep(0.1)

    def start_keep():
        if keep_on[0]:
            return
        keep_on[0] = True
        threading.Thread(target=do_keep, daemon=True).start()

    def stop_keep():
        keep_on[0] = False

    def apply_stat(lines):
        header, nets = parse_stat(lines)
        st.set("manual=%s  held_ce=%s  remain_ms=%s" % (header.get("manual", "?"), header.get("held_ce", "0"), header.get("remain_ms", "")))
        for net, (mcu, _g) in PIN_BY_NET.items():
            rec = nets.get(net)
            if rec:
                var_st[net].set("%s %s  %s  ODR=%s IDR=%s" % (net, rec.get("mcu", mcu), rec.get("mode", ""), rec.get("odr", "?"), rec.get("idr", "?")))
            else:
                var_st[net].set("%s %s" % (net, mcu))

    def call(fn, *a):
        try:
            lines = fn(*a)
            log(lines)
            if any(s.startswith("[pin] NET") for s in lines):
                apply_stat(lines)
            else:
                apply_stat(board.stat())
        except Exception as e:
            log("ERR: %s" % e)
            messagebox.showerror(T_TITLE, str(e))

    def on_connect():
        try:
            used = board.open(port_var.get().strip() or None)
            port_var.set(used)
            start_keep()
            log("Opened %s" % used)
            call(board.stat)
        except Exception as e:
            messagebox.showerror(T_TITLE, str(e))

    def on_disc():
        try:
            if board.ser:
                try:
                    log(board.safe())
                except Exception:
                    pass
        finally:
            stop_keep()
            board.close()
            log("Disconnected (SAFE sent if possible)")

    def on_close():
        on_disc()
        root.destroy()

    root = tk.Tk()
    root.title(T_TITLE)
    try:
        ui_font = tkfont.Font(family="Microsoft YaHei", size=10)
        root.option_add("*Font", ui_font)
    except Exception:
        pass
    root.geometry("1000x800")
    root.protocol("WM_DELETE_WINDOW", on_close)

    top = ttk.Frame(root, padding=8)
    top.pack(fill="x")
    ttk.Label(top, text=T_PORT).pack(side="left")
    port_var = tk.StringVar(value=default_port or "")
    combo = ttk.Combobox(top, textvariable=port_var, width=16)
    combo.pack(side="left", padx=4)
    values = [p.device for p in list_ports()]
    combo["values"] = values
    if values and not port_var.get():
        port_var.set(values[0])
    ttk.Button(top, text=T_CONN, command=on_connect).pack(side="left", padx=2)
    ttk.Button(top, text=T_DISC, command=on_disc).pack(side="left", padx=2)
    ttk.Button(top, text=T_REFRESH, command=lambda: call(board.stat)).pack(side="left", padx=2)
    ttk.Button(top, text=T_SAFE, command=lambda: call(board.safe)).pack(side="left", padx=2)
    st = tk.StringVar(value="")
    ttk.Label(top, textvariable=st).pack(side="left", padx=8)

    note = ttk.Frame(root, padding=(8, 0, 8, 4))
    note.pack(fill="x")
    for s in (NOTE1, NOTE2, NOTE3, NOTE4, NOTE5):
        ttk.Label(note, text=s, wraplength=960, foreground="#333333").pack(anchor="w")

    mid = ttk.Frame(root, padding=8)
    mid.pack(fill="x")
    ttk.Label(mid, text=T_SLOT).pack(side="left")
    slot_var = tk.IntVar(value=1)
    for i in range(1, 6):
        tag = T_OCC if i in (1, 2, 4) else T_VAC
        ttk.Radiobutton(mid, text="%d (%s)" % (i, tag), variable=slot_var, value=i).pack(side="left", padx=4)
    ttk.Button(mid, text=T_HOLD, command=lambda: call(board.hold, slot_var.get())).pack(side="left", padx=8)
    ttk.Button(mid, text=T_ID, command=lambda: call(board.ident, slot_var.get())).pack(side="left", padx=2)

    def add_pin_row(parent, net, mcu):
        row = ttk.Frame(parent)
        row.pack(fill="x", pady=1)
        v = tk.StringVar(value="%s  %s" % (net, mcu))
        var_st[net] = v
        ttk.Label(row, textvariable=v, width=42, anchor="w").pack(side="left")
        ttk.Button(row, text=T_HIGH, width=6, command=lambda n=net: call(board.set_pin, n, "H")).pack(side="left", padx=2)
        ttk.Button(row, text=T_LOW, width=6, command=lambda n=net: call(board.set_pin, n, "L")).pack(side="left")

    body = ttk.Frame(root, padding=8)
    body.pack(fill="both", expand=True)
    col1 = ttk.LabelFrame(body, text=T_CE)
    col2 = ttk.LabelFrame(body, text=T_CTL)
    col1.pack(side="left", fill="y", padx=4)
    col2.pack(side="left", fill="y", padx=4)
    for net, mcu, g in PIN_MAP:
        if g == "ce":
            add_pin_row(col1, net, mcu)
        elif g == "ctl":
            add_pin_row(col2, net, mcu)

    lower = ttk.Frame(root, padding=8)
    lower.pack(fill="both", expand=True)
    fa = ttk.LabelFrame(lower, text=T_ADDR)
    fd = ttk.LabelFrame(lower, text=T_DQ)
    fa.pack(side="left", fill="both", expand=True, padx=4)
    fd.pack(side="left", fill="both", expand=True, padx=4)
    # scrollable lists
    def scroll_box(parent):
        canvas = tk.Canvas(parent, highlightthickness=0)
        sb = ttk.Scrollbar(parent, orient="vertical", command=canvas.yview)
        inner = ttk.Frame(canvas)
        inner.bind("<Configure>", lambda e: canvas.configure(scrollregion=canvas.bbox("all")))
        canvas.create_window((0, 0), window=inner, anchor="nw")
        canvas.configure(yscrollcommand=sb.set)
        canvas.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")
        return inner
    inner_a = scroll_box(fa)
    inner_d = scroll_box(fd)
    for net, mcu, g in PIN_MAP:
        if g == "addr":
            add_pin_row(inner_a, net, mcu)
        elif g == "dq":
            add_pin_row(inner_d, net, mcu)

    txt = tk.Text(root, height=10, wrap="word")
    txt.pack(fill="both", padx=8, pady=(0, 8))
    root.mainloop()

def main():
    ap = argparse.ArgumentParser(description="IQ-R/Q expansion-board pin control host")
    ap.add_argument("--port", help="serial port, auto-enumerated (never COM1)")
    ap.add_argument("--list", action="store_true", help="list serial ports")
    ap.add_argument("--once", action="store_true", help="do not wait/keepalive after hold or set")
    ap.add_argument("command", nargs="?", help="safe|stat|hold|set|id|keep  (omit for GUI)")
    ap.add_argument("rest", nargs="*", help="slot 1..5, or NET H/L for set")
    args = ap.parse_args()
    args.slot = None
    args.net = None
    args.level = None
    rest = list(args.rest)
    if args.command in ("hold", "id", "ident", "identify") and rest:
        try:
            args.slot = int(rest[0])
        except ValueError:
            args.slot = None
    elif args.command == "set":
        if rest:
            args.net = rest[0]
        if len(rest) > 1:
            args.level = rest[1]
    if args.list or args.command:
        return run_cli(args)
    return run_gui(args.port)

if __name__ == "__main__":
    sys.exit(main() or 0)

