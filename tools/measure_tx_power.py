#!/usr/bin/env python3
"""Đo năng lượng mỗi lần thức của sender theo mức công suất phát (dBm).

Đọc luồng D,<ms>,<mV>,<uA>,<uW>,<range>,<load> của bàn đo dòng (repo current-bench,
đọc bằng minichlink -T). Công suất P tự tính = mV * uA / 1000 (uW) vì cột uW của bàn đo
là thanh ghi công suất INA226 khi offset tắt (lượng tử hoá thô) và bị ép 0 khi offset
bật mà dòng đã trừ nền <= 0; tự tính thì nhất quán cả hai chế độ.

Cách dùng:
  python3 tools/measure_tx_power.py --dbm 17 --cycles 5            # tự nạp mức khác thì bỏ --flash
  python3 tools/measure_tx_power.py --dbm 10 --flash uart          # nạp firmware với mức 10 dBm rồi đo
  minichlink -T | python3 tools/measure_tx_power.py --dbm 5 --stdin
  python3 tools/measure_tx_power.py --dbm 17 --replay raw.csv      # chạy lại từ file raw (thử offline)
  python3 tools/measure_tx_power.py --summary                      # bảng so sánh mọi mức
  python3 tools/measure_tx_power.py --sweep [--levels 0,5,10,15,17,20.5] [--cycles 5] \\
      [--env esp01s_sender_uart]                                   # đo luân phiên nhiều mức trong MỘT phiên minichlink
  python3 tools/measure_tx_power.py --sweep --replay raw.csv       # thử offline (đọc file thay minichlink; --replay-delay giả lập chậm)

Chế độ --sweep: mở minichlink -T một lần (bàn đo chỉ reset một lần đầu phiên). Mỗi mức: nhắc cắm
mạch nạp -> Enter để nạp (s = bỏ qua nạp, q = thoát) -> rút mạch nạp, Enter để đo -> lưu CSV. Cuối
cùng in bảng như --summary. Nếu stdin không phải tty thì đọc lệnh từng dòng từ stdin (để test).

Mỗi lần thức: bắt đầu khi dòng > ngưỡng, kết thúc khi dưới ngưỡng liên tục >= 50 ms.
Kết quả: logs/tx_<dbm>_raw.csv và logs/tx_<dbm>_cycles.csv.
"""

import argparse
import csv
import glob
import os
import queue
import subprocess
import sys
import threading
import time

MINICHLINK = os.path.expanduser("~/.platformio/packages/tool-minichlink/minichlink")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QUIET_MS = 50       # dưới ngưỡng liên tục bao lâu thì coi là hết lần thức
MAX_GAP_MS = 300    # mẫu cách nhau quá mức này trong lần thức => bỏ lần thức
FIELDS = ["cycle", "start_ms", "duration_ms", "energy_mJ", "charge_uAh", "charge_mC",
          "peak_mA", "avg_mA", "min_V", "samples"]


def fmt_dbm(d):
    return "%g" % float(d)


def parse_line(line):
    """Trả (ms, mV, uA) hoặc None nếu không phải dòng D hợp lệ."""
    line = line.strip()
    if not line.startswith("D,"):
        return None
    p = line.split(",")
    if len(p) != 7:
        return None
    try:
        return int(p[1]), int(p[2]), int(p[3])
    except ValueError:
        return None


def integrate(win):
    """Tích phân hình thang trên list (ms, mV, uA). Trả (mJ, uAh, mC)."""
    e = q = 0.0
    for (t0, v0, i0), (t1, v1, i1) in zip(win, win[1:]):
        dt = t1 - t0
        p0, p1 = v0 * i0 / 1000.0, v1 * i1 / 1000.0   # uW
        e += (p0 + p1) / 2 * dt / 1e6                  # uW*ms = nJ -> mJ
        q += (i0 + i1) / 2 * dt                        # uA*ms = nC
    return e, q / 3.6e6, q / 1e6


class Detector:
    """Tách lần thức từ luồng mẫu; gọi feed() từng mẫu."""

    def __init__(self, thr_ua, on_cycle, on_warn):
        self.thr = thr_ua
        self.on_cycle = on_cycle
        self.on_warn = on_warn
        self.prev = None        # mẫu liền trước
        self.win = None         # mẫu của lần thức đang mở (kèm 1 mẫu đứng trước)
        self.last_above = None  # chỉ số mẫu cuối còn > ngưỡng trong win
        self.n = 0
        self.base_sum = 0.0     # nền: tổng uA*ms ngoài lần thức
        self.base_ms = 0.0

    def feed(self, s):
        t, v, i = s
        if self.win is None:
            if i > self.thr:
                if self.prev is None:
                    self.on_warn("lần thức đầu luồng bị cắt cụt (không có mẫu nền trước), bỏ")
                    self.win = []   # đánh dấu bỏ
                    self.truncated = True
                else:
                    self.win = [self.prev, s]
                    self.truncated = False
                self.last_above = len(self.win) - 1
            else:
                if self.prev is not None and t - self.prev[0] <= MAX_GAP_MS * 5:
                    dt = t - self.prev[0]
                    self.base_sum += (self.prev[2] + i) / 2 * dt
                    self.base_ms += dt
        else:
            self.win.append(s)
            if i > self.thr:
                self.last_above = len(self.win) - 1
            elif t - self.win[self.last_above][0] >= QUIET_MS:
                self._close()
        self.prev = s

    def _close(self):
        win, la = self.win, self.last_above
        self.win = None
        if self.truncated:
            return
        # win[0]=nền trước, win[la]=mẫu > ngưỡng cuối, win[-1]=mẫu đã đủ yên lặng
        gaps = [b[0] - a[0] for a, b in zip(win, win[1:la + 1])]
        if gaps and max(gaps) > MAX_GAP_MS:
            self.on_warn("mẫu cách nhau %d ms trong lần thức, bỏ" % max(gaps))
            return
        core = win[: la + 2]  # đến mẫu đầu tiên dưới ngưỡng sau lần thức
        e, uah, mc = integrate(core)
        act = win[1:la + 1]
        dur = act[-1][0] - act[0][0]
        peak = max(x[2] for x in act) / 1000.0
        # dòng TB theo thời gian trên cửa sổ tích phân
        span = core[-1][0] - core[0][0]
        avg = (mc * 1e6 / span / 1000.0) if span > 0 else 0.0
        self.n += 1
        self.on_cycle({"cycle": self.n, "start_ms": act[0][0], "duration_ms": dur,
                       "energy_mJ": round(e, 4), "charge_uAh": round(uah, 4),
                       "charge_mC": round(mc, 4), "peak_mA": round(peak, 2),
                       "avg_mA": round(avg, 2),
                       "min_V": round(min(x[1] for x in act) / 1000.0, 3),
                       "samples": len(act)})

    def baseline_uA(self):
        return self.base_sum / self.base_ms if self.base_ms else float("nan")


def flash(dbm, env_name):
    """Nạp firmware với mức dbm; trả mã lỗi của pio."""
    env = dict(os.environ, PLATFORMIO_BUILD_FLAGS="-D SENDER_TX_POWER_DBM=%s" % fmt_dbm(dbm))
    cmd = ["pio", "run", "-e", env_name, "-t", "upload"]
    print("Nạp firmware: %s (SENDER_TX_POWER_DBM=%s)" % (" ".join(cmd), fmt_dbm(dbm)))
    return subprocess.run(cmd, cwd=ROOT, env=env).returncode


def run_flash(dbm, mode):
    rc = flash(dbm, "esp01s_sender_" + mode)
    if rc != 0:
        sys.exit("Nạp firmware lỗi (mã %d), dừng." % rc)


def print_setup_hint():
    # minichlink -T reset bàn đo => Log PC về Off, tải tắt, dải Auto. Chờ người dùng chỉnh lại
    print("Bàn đo vừa bị reset. Trên bàn đo hãy:")
    print("  1. Menu -> Dải: 0.1R (cố định, dòng gửi ~300 mA)")
    print("  2. Menu -> Log PC: On")
    print("  3. Bấm ngắn bật tải (Load)")
    print("Đang chờ log với dải 0.1R và tải bật...")


def check_state(rng, load, hinted):
    """True nếu bàn đo đúng dải 0.1R và tải bật; không thì in gợi ý (mỗi loại một lần)."""
    if rng == "2" and load == "1":
        return True
    key = "range" if rng != "2" else "load"
    if key not in hinted:
        hinted.add(key)
        print("  Đã có log nhưng " + ("dải chưa là 0.1R" if key == "range" else "tải chưa bật"))
    return False


def capture(stream, tag, args):
    """Đọc dòng D từ stream (iterable), ghi raw, tách lần thức, lưu cycles. Dùng chung --dbm và --sweep.
    Trả (số lần thức, bị Ctrl+C)."""
    os.makedirs(args.out, exist_ok=True)
    raw_path = os.path.join(args.out, "tx_%s_raw.csv" % tag)
    cyc_path = os.path.join(args.out, "tx_%s_cycles.csv" % tag)
    rows = []
    done = False

    def on_cycle(c):
        nonlocal done
        rows.append(c)
        print("[%d/%d] thức %d ms | %.3f mJ | %.4f uAh (%.3f mC) | đỉnh %.1f mA | TB %.1f mA | áp min %.3f V"
              % (c["cycle"], args.cycles, c["duration_ms"], c["energy_mJ"], c["charge_uAh"],
                 c["charge_mC"], c["peak_mA"], c["avg_mA"], c["min_V"]))
        if len(rows) >= args.cycles:
            done = True

    det = Detector(args.threshold_ma * 1000, on_cycle,
                   lambda m: print("CẢNH BÁO: " + m, file=sys.stderr))
    interrupted = False
    warned_state = False
    with open(raw_path, "w") as raw:
        try:
            for line in stream:
                s = parse_line(line)
                if s is None:
                    continue
                f = line.strip().split(",")
                if f[5] != "2" or f[6] != "1":
                    if not warned_state:
                        warned_state = True
                        print("CẢNH BÁO: dải khác 0.1R hoặc tải tắt giữa chừng, số liệu có thể sai", file=sys.stderr)
                raw.write(line.strip() + "\n")
                det.feed(s)
                if done:
                    break
        except KeyboardInterrupt:
            interrupted = True
            print("\nDừng theo Ctrl+C.")

    with open(cyc_path, "w", newline="") as f:
        w = csv.DictWriter(f, FIELDS)
        w.writeheader()
        w.writerows(rows)
    b = det.baseline_uA()
    print("Dòng nền standby TB giữa các lần thức: %s" %
          ("%.1f uA" % b if b == b else "không đủ dữ liệu"))
    print("Đã lưu %s và %s (%d lần thức)" % (raw_path, cyc_path, len(rows)))
    return len(rows), interrupted


def measure(args):
    tag = fmt_dbm(args.dbm)
    if args.replay:
        stream, proc = open(args.replay), None
    else:
        if args.flash:
            run_flash(args.dbm, args.flash)
        else:
            print("Không có --flash: hãy chắc chắn sender đã nạp đúng mức %s dBm." % tag)
        if args.stdin:
            stream, proc = sys.stdin, None
        else:
            proc = subprocess.Popen([args.minichlink, "-T"], stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, text=True, bufsize=1)
            stream = proc.stdout
        print_setup_hint()
        hinted = set()
        try:
            for line in stream:
                f = line.strip().split(",")
                if len(f) != 7 or f[0] != "D":
                    continue
                if check_state(f[5], f[6], hinted):
                    break
        except KeyboardInterrupt:
            if proc:
                proc.terminate()
            return
        print("Đang đo %s dBm, cần %d lần thức. Hãy gạt phao (Ctrl+C để dừng)." % (tag, args.cycles))
    try:
        capture(stream, tag, args)
    finally:
        if proc:
            proc.terminate()


class Reader(threading.Thread):
    """Thread daemon đọc liên tục luồng D (minichlink hoặc file replay) để ống không nghẽn.
    Luôn giữ mẫu mới nhất (latest = (range, load)); chỉ đẩy dòng vào queue khi đang ở pha đo."""

    def __init__(self, stream=None, replay=None, delay=0.0):
        super().__init__(daemon=True)
        self.stream, self.replay, self.delay = stream, replay, delay
        self.q = queue.Queue()
        self.measuring = threading.Event()
        self.go = threading.Event()     # chỉ replay: bắt đầu đọc file từ đầu cho một mức
        self.latest = None
        self.stamp = 0.0
        if replay:   # replay: lấy trạng thái từ dòng D đầu file
            with open(replay) as f:
                for line in f:
                    self._note(line)
                    if self.latest:
                        break

    def _note(self, line):
        f = line.strip().split(",")
        if len(f) == 7 and f[0] == "D":
            self.latest = (f[5], f[6])
            self.stamp = time.time()
            return True
        return False

    def _pump(self, lines):
        for line in lines:
            if self._note(line) and self.measuring.is_set():
                self.q.put(line)
            if self.delay:
                time.sleep(self.delay)
        self.q.put(None)    # hết luồng

    def run(self):
        if self.replay:
            while True:
                self.go.wait()
                self.go.clear()
                with open(self.replay) as f:
                    self._pump(f)
        else:
            self._pump(self.stream)

    def begin(self):
        while not self.q.empty():
            try:
                self.q.get_nowait()
            except queue.Empty:
                break
        self.measuring.set()
        self.go.set()

    def end(self):
        self.measuring.clear()

    def lines(self):
        while True:
            try:
                line = self.q.get(timeout=0.5)
            except queue.Empty:
                continue
            if line is None:
                return
            yield line


def ask(prompt):
    """Hỏi một dòng: tty thì input(), không thì đọc từ stdin (EOF = q)."""
    if sys.stdin.isatty():
        return input(prompt).strip().lower()
    print(prompt)
    line = sys.stdin.readline()
    return line.strip().lower() if line else "q"


def sweep(args):
    try:
        levels = [float(x) for x in args.levels.split(",") if x.strip()]
    except ValueError:
        sys.exit("--levels không hợp lệ: " + args.levels)
    proc = None
    if args.replay:
        rd = Reader(replay=args.replay, delay=args.replay_delay)
    else:
        proc = subprocess.Popen([args.minichlink, "-T"], stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL, text=True, bufsize=1)
        rd = Reader(stream=proc.stdout)
    rd.start()
    try:
        if not args.replay:
            print_setup_hint()
        hinted = set()
        while not (rd.latest and check_state(rd.latest[0], rd.latest[1], hinted)):
            time.sleep(0.2)
        print("Bàn đo sẵn sàng (0.1R, tải bật).")

        for lv in levels:
            tag = fmt_dbm(lv)
            a = ask("Mức %s dBm: cắm mạch nạp USB-TTL vào sender (GPIO0 xuống GND nếu cần), "
                    "nhấn Enter để nạp (s = bỏ qua nạp, q = thoát): " % tag)
            if a == "q":
                break
            while a != "s":
                if flash(lv, args.env) == 0:
                    print("Nạp xong.")
                    break
                a = ask("Nạp lỗi. r = thử lại, s = bỏ qua nạp, q = thoát: ")
                if a == "q":
                    return
                if a != "s":
                    a = ""
            if ask("Rút mạch nạp khỏi sender rồi nhấn Enter để đo (q = thoát): ") == "q":
                break
            warned = False
            while not (rd.latest and rd.latest[0] == "2" and rd.latest[1] == "1"):
                if not warned:
                    warned = True
                    print("CẢNH BÁO: bàn đo không còn dải 0.1R hoặc tải tắt, hãy chỉnh lại...")
                time.sleep(0.2)
            print("Đang đo %s dBm, cần %d lần thức. Hãy gạt phao (Ctrl+C để dừng)." % (tag, args.cycles))
            rd.begin()
            try:
                _, interrupted = capture(rd.lines(), tag, args)
            finally:
                rd.end()
            if interrupted:
                if ask("c = tiếp mức sau, q = thoát: ") == "q":
                    break
    except (KeyboardInterrupt, EOFError):
        print("\nThoát.")
    finally:
        if proc:
            proc.terminate()
    print()
    summary(args)


def summary(args):
    data = {}
    for p in glob.glob(os.path.join(args.out, "tx_*_cycles.csv")):
        name = os.path.basename(p)[3:-len("_cycles.csv")]
        try:
            d = float(name)
        except ValueError:
            continue
        with open(p, newline="") as f:
            rs = list(csv.DictReader(f))
        if rs:
            data[d] = rs
    if not data:
        sys.exit("Không có tx_*_cycles.csv trong %s" % args.out)

    def avg(rs, k):
        return sum(float(r[k]) for r in rs) / len(rs)

    ref = avg(data[17.0], "energy_mJ") if 17.0 in data else None
    print("%6s %4s %10s %9s %9s %9s %9s %8s %7s" %
          ("dBm", "n", "E_TB mJ", "E_min", "E_max", "t_TB ms", "Ipeak mA", "Vmin V", "%vs17"))
    for d in sorted(data):
        rs = data[d]
        e = avg(rs, "energy_mJ")
        es = [float(r["energy_mJ"]) for r in rs]
        pct = "%+.1f%%" % ((e / ref - 1) * 100) if ref else "-"
        print("%6s %4d %10.3f %9.3f %9.3f %9.0f %9.1f %8.3f %7s" %
              (fmt_dbm(d), len(rs), e, min(es), max(es), avg(rs, "duration_ms"),
               avg(rs, "peak_mA"), min(float(r["min_V"]) for r in rs), pct))
    if ref is None:
        print("(chưa có dữ liệu mức 17 dBm nên cột %vs17 trống)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dbm", type=float, help="mức công suất phát đang đo (0, 5, 10, 15, 17, 20.5)")
    ap.add_argument("--cycles", type=int, default=5, help="số lần thức cần thu (mặc định 5)")
    ap.add_argument("--flash", choices=["uart", "passthrough"], help="nạp sender với mức --dbm trước khi đo")
    ap.add_argument("--stdin", action="store_true", help="đọc từ stdin thay vì chạy minichlink -T")
    ap.add_argument("--replay", metavar="FILE", help="đọc file raw CSV thay vì phần cứng")
    ap.add_argument("--replay-delay", type=float, default=0.0, help="giây nghỉ giữa các dòng khi --sweep --replay")
    ap.add_argument("--threshold-ma", type=float, default=2.0, help="ngưỡng dòng coi là đang thức (mA)")
    ap.add_argument("--out", default="logs", help="thư mục lưu (mặc định logs/)")
    ap.add_argument("--summary", action="store_true", help="in bảng so sánh các mức từ tx_*_cycles.csv")
    ap.add_argument("--sweep", action="store_true", help="đo luân phiên nhiều mức trong một phiên minichlink")
    ap.add_argument("--levels", default="0,5,10,15,17,20.5", help="các mức dBm cho --sweep")
    ap.add_argument("--env", default="esp01s_sender_uart", help="môi trường PlatformIO để nạp (--sweep)")
    ap.add_argument("--max-gap-ms", type=int, default=MAX_GAP_MS,
                    help="bỏ lần thức nếu 2 mẫu cách nhau quá mức này (mặc định %(default)s)")
    ap.add_argument("--minichlink", default=MINICHLINK, help="đường dẫn minichlink")
    args = ap.parse_args()
    globals()['MAX_GAP_MS'] = args.max_gap_ms
    if args.summary:
        summary(args)
    elif args.sweep:
        sweep(args)
    elif args.dbm is None:
        ap.error("cần --dbm (hoặc --summary, --sweep)")
    else:
        measure(args)


if __name__ == "__main__":
    main()
