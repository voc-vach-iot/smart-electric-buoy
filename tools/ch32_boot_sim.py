#!/usr/bin/env python3
"""Kiểm chéo giao thức nạp CH32 (include/ch32_boot_protocol.h) trên máy tính, không cần phần cứng.

  1. Đọc hằng số từ include/ch32_boot_protocol.h (không chép tay).
  2. Mô hình phía sender (Python) sinh khung PING, START, PAGE 0..N-1, END từ ch32.bin.
  3. Mô hình updater (Python, theo src/ch32v003_updater/updater.c) giải mã từng khung, kiểm CRC khung,
     ghi vào flash giả 16 KB, END kiểm magic APPH + CRC32 toàn ảnh, rồi trả ACK/NAK/READY.
     Thêm các ca lỗi: khung hỏng -> NAK FRAME, END sai CRC -> NAK CRC, ảnh thiếu APPH -> NAK IMAGE, PAGE trước START -> NAK STATE.
  4. Nếu có trình biên dịch C (cc/gcc): biên dịch một chương trình nhỏ dùng chính các hàm sender dùng trong header
     (ch32_boot_frame, ch32_boot_page_payload, ch32_boot_rx_feed) để sinh khung và giải mã trả lời của updater,
     rồi so từng byte với mô hình Python.

Dùng:  python tools/ch32_boot_sim.py [ch32.bin] [--golden out.txt]
(mặc định .pio/build/ch32v003_power_manager/firmware.bin). --golden ghi các khung dạng hex để đối chiếu tay.
Thoát mã 0 nếu mọi kiểm tra đạt.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(ROOT, "include", "ch32_boot_protocol.h")
DEFAULT_BIN = os.path.join(ROOT, ".pio", "build", "ch32v003_power_manager", "firmware.bin")


def load_defines(path):
    """#define TÊN giá_trị -> dict, tính được biểu thức đơn giản (số, hậu tố UL/U, tên đã có, + - * / ( ))."""
    defs = {}
    for line in open(path, encoding="utf-8"):
        m = re.match(r"\s*#define\s+(CH32_\w+)\s+(.+?)\s*$", line.split("//")[0])
        if not m:
            continue
        expr = re.sub(r"\b(0x[0-9A-Fa-f]+|\d+)U?L?\b", r"\1", m.group(2))
        expr = re.sub(r"\b(CH32_\w+)\b", lambda t: str(defs[t.group(1)]) if t.group(1) in defs else t.group(1), expr)
        try:
            defs[m.group(1)] = int(eval(expr.replace("/", "//"), {"__builtins__": {}}))
        except Exception:
            pass
    return defs


D = load_defines(HEADER)
crc32 = zlib.crc32  # ch32_crc32() là CRC32 zlib


def frame(sof, code, payload=b""):
    body = bytes([code]) + payload
    return bytes([sof]) + body + crc32(body).to_bytes(4, "little")


# ---------------------------------------------------------------- Mô hình sender
def sender_frames(image):
    req = D["CH32_BOOT_SOF_REQ"]
    n = len(image)
    pages = (n + D["CH32_PAGE_SIZE"] - 1) // D["CH32_PAGE_SIZE"]
    out = [("PING", frame(req, D["CH32_BOOT_CMD_PING"])),
           ("START", frame(req, D["CH32_BOOT_CMD_START"], n.to_bytes(4, "little")))]
    ps = D["CH32_PAGE_SIZE"]
    for i in range(pages):
        data = image[i * ps:(i + 1) * ps].ljust(ps, b"\xff")
        out.append(("PAGE %d" % i, frame(req, D["CH32_BOOT_CMD_PAGE"], bytes([i]) + data)))
    out.append(("END", frame(req, D["CH32_BOOT_CMD_END"], n.to_bytes(4, "little") + crc32(image).to_bytes(4, "little"))))
    return out


# ---------------------------------------------------------------- Mô hình updater
class Updater:
    def __init__(self, reason=0, old_app=b""):
        self.flash = bytearray(b"\xff" * D["CH32_FLASH_SIZE"])
        a = D["CH32_APP_OFFSET"]
        self.flash[a:a + len(old_app)] = old_app
        self.reason = reason
        self.started = False
        self.done = False

    def _hdr(self, word):
        off = D["CH32_APP_OFFSET"] + D["CH32_APP_HEADER_OFFSET"] + 4 * word
        return int.from_bytes(self.flash[off:off + 4], "little")

    def _meta(self, state, length, crc, ver):
        m = D["CH32_META_OFFSET"]
        self.flash[m:m + 64] = b"\xff" * 64
        for i, w in enumerate((state, length, crc, ver)):
            self.flash[m + 4 * i:m + 4 * i + 4] = (w & 0xFFFFFFFF).to_bytes(4, "little")

    def _rsp(self, code, payload):
        return frame(D["CH32_BOOT_SOF_RSP"], code, payload)

    def ready(self):
        v = self._hdr(1) & 0xFFFF if self._hdr(0) == D["CH32_APP_MAGIC"] else D["CH32_BOOT_APP_VERSION_UNKNOWN"]
        return self._rsp(D["CH32_BOOT_RSP_READY"], bytes([D["CH32_BOOT_PROTO_VERSION"], self.reason, v & 0xFF, v >> 8,
                                                          D["CH32_PAGE_SIZE"], D["CH32_APP_MAX_PAGES"]]))

    def ack(self, cmd, arg=0):
        return self._rsp(D["CH32_BOOT_RSP_ACK"], bytes([cmd, arg]))

    def nak(self, cmd, err):
        return self._rsp(D["CH32_BOOT_RSP_NAK"], bytes([cmd, err]))

    def _len_ok(self, n):
        return D["CH32_APP_HEADER_OFFSET"] + 16 < n <= D["CH32_APP_MAX_SIZE"]

    def receive(self, f):
        """Một khung ESP -> CH32 (đúng như trên dây). Trả khung trả lời."""
        assert f[0] == D["CH32_BOOT_SOF_REQ"], "SOF sai"
        cmd = f[1]
        plen = {D["CH32_BOOT_CMD_PAGE"]: D["CH32_BOOT_LEN_PAGE"], D["CH32_BOOT_CMD_END"]: D["CH32_BOOT_LEN_END"],
                D["CH32_BOOT_CMD_START"]: D["CH32_BOOT_LEN_START"]}.get(cmd, 0)
        body, crc = f[1:2 + plen], f[2 + plen:6 + plen]
        if len(f) != plen + D["CH32_BOOT_FRAME_OVERHEAD"] or int.from_bytes(crc, "little") != crc32(body):
            return self.nak(cmd, D["CH32_BOOT_ERR_FRAME"])
        pl = body[1:]
        if cmd == D["CH32_BOOT_CMD_PING"]:
            return self.ready()
        if cmd == D["CH32_BOOT_CMD_EXIT"]:
            return self.ack(cmd)
        if cmd == D["CH32_BOOT_CMD_START"]:
            if not self._len_ok(int.from_bytes(pl, "little")):
                return self.nak(cmd, D["CH32_BOOT_ERR_RANGE"])
            self._meta(D["CH32_META_UPDATING"], int.from_bytes(pl, "little"), 0xFFFFFFFF, 0xFFFFFFFF)
            self.started = True
            return self.ack(cmd)
        if cmd == D["CH32_BOOT_CMD_PAGE"]:
            if not self.started:
                return self.nak(cmd, D["CH32_BOOT_ERR_STATE"])
            idx = pl[0]
            if idx >= D["CH32_APP_MAX_PAGES"]:
                return self.nak(cmd, D["CH32_BOOT_ERR_RANGE"])
            a = D["CH32_APP_OFFSET"] + idx * D["CH32_PAGE_SIZE"]
            self.flash[a:a + D["CH32_PAGE_SIZE"]] = pl[1:]
            return self.ack(cmd, idx)
        if cmd == D["CH32_BOOT_CMD_END"]:
            if not self.started:
                return self.nak(cmd, D["CH32_BOOT_ERR_STATE"])
            n, c = int.from_bytes(pl[:4], "little"), int.from_bytes(pl[4:], "little")
            a = D["CH32_APP_OFFSET"]
            if not self._len_ok(n):
                return self.nak(cmd, D["CH32_BOOT_ERR_RANGE"])
            if self._hdr(0) != D["CH32_APP_MAGIC"]:
                return self.nak(cmd, D["CH32_BOOT_ERR_IMAGE"])
            if crc32(bytes(self.flash[a:a + n])) != c:
                return self.nak(cmd, D["CH32_BOOT_ERR_CRC"])
            self._meta(D["CH32_META_VALID"], n, c, self._hdr(1))
            self.done = True
            return self.ack(cmd)
        return self.nak(cmd, D["CH32_BOOT_ERR_UNKNOWN"])


def decode_rsp(f):
    """Giải mã khung CH32 -> ESP như ch32_boot_rx_feed: (mã, payload) hoặc None."""
    if len(f) < D["CH32_BOOT_FRAME_OVERHEAD"] or f[0] != D["CH32_BOOT_SOF_RSP"]:
        return None
    body = f[1:-4]
    if int.from_bytes(f[-4:], "little") != crc32(body):
        return None
    return body[0], body[1:]


# ---------------------------------------------------------------- Chạy thử
def run_session(image, upd):
    """Sender gửi lần lượt, chờ trả lời đúng cho từng khung (như bootTransact). Trả danh sách (tên, khung, trả lời)."""
    log = []
    for name, f in sender_frames(image):
        rsp = upd.receive(f)
        code, pl = decode_rsp(rsp)
        cmd = f[1]
        if cmd == D["CH32_BOOT_CMD_PING"]:
            assert code == D["CH32_BOOT_RSP_READY"], name
        else:
            expect_arg = f[2] if cmd == D["CH32_BOOT_CMD_PAGE"] else 0
            assert code == D["CH32_BOOT_RSP_ACK"] and pl == bytes([cmd, expect_arg]), "%s: %s" % (name, rsp.hex())
        log.append((name, f, rsp))
    return log


def check(cond, msg, fails):
    print(("  OK   " if cond else "  LỖI  ") + msg)
    if not cond:
        fails.append(msg)


C_HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "ch32_boot_protocol.h"
static void hex(const char* tag, const uint8_t* p, uint32_t n)
{ printf("%s ", tag); for (uint32_t i = 0; i < n; i++) printf("%02x", p[i]); printf("\n"); }
int main(int argc, char** argv)
{
    static uint8_t img[CH32_APP_MAX_SIZE + CH32_PAGE_SIZE];
    if (argc < 2) return 2;
    FILE* fp = fopen(argv[1], "rb");
    if (!fp) return 2;
    const uint32_t len = (uint32_t)fread(img, 1, sizeof(img), fp);
    fclose(fp);
    uint8_t f[CH32_BOOT_FRAME_OVERHEAD + CH32_BOOT_LEN_PAGE], pl[CH32_BOOT_LEN_PAGE];
    /* Giống sender.cpp: bootSend + ch32Flash */
    hex("TX", f, ch32_boot_frame(f, CH32_BOOT_SOF_REQ, CH32_BOOT_CMD_PING, 0, 0));
    ch32_put_u32le(pl, len);
    hex("TX", f, ch32_boot_frame(f, CH32_BOOT_SOF_REQ, CH32_BOOT_CMD_START, pl, CH32_BOOT_LEN_START));
    for (uint32_t i = 0; i < ch32_boot_page_count(len); i++)
    {
        ch32_boot_page_payload(pl, i, img + i * CH32_PAGE_SIZE, len);
        hex("TX", f, ch32_boot_frame(f, CH32_BOOT_SOF_REQ, CH32_BOOT_CMD_PAGE, pl, CH32_BOOT_LEN_PAGE));
    }
    ch32_put_u32le(pl, len);
    ch32_put_u32le(pl + 4, ch32_crc32(img, len));
    hex("TX", f, ch32_boot_frame(f, CH32_BOOT_SOF_REQ, CH32_BOOT_CMD_END, pl, CH32_BOOT_LEN_END));
    /* Giải mã luồng trả lời của updater (stdin, hex) bằng ch32_boot_rx_feed như bootRecv */
    ch32_boot_rx_t rx = {0};
    unsigned v;
    while (scanf("%2x", &v) == 1)
    {
        const uint8_t code = ch32_boot_rx_feed(&rx, (uint8_t)v);
        if (code) printf("RX %02x %02x%02x\n", code, rx.buf[2], rx.buf[3]);
    }
    return 0;
}
'''


def c_crosscheck(bin_path, log, fails):
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("  BỎ QUA  không có trình biên dịch C: chỉ có khung mẫu Python")
        return
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = os.path.join(tmp, "h.c"), os.path.join(tmp, "h")
        open(src, "w").write(C_HARNESS)
        subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "include"), src, "-o", exe],
                       check=True)
        # Luồng trả lời có chèn rác + một khung hỏng CRC, bộ nhận phải bỏ qua và bắt lại SOF
        bad = bytearray(log[0][2])
        bad[-1] ^= 0xFF
        stream = b"\x00\xa5\x77" + bytes(bad) + b"".join(r for _, _, r in log)
        out = subprocess.run([exe, bin_path], input=stream.hex(), capture_output=True, text=True, check=True).stdout
    tx = [bytes.fromhex(l[3:]) for l in out.splitlines() if l.startswith("TX ")]
    rx = [l[3:].split() for l in out.splitlines() if l.startswith("RX ")]
    check(tx == [f for _, f, _ in log], "C (hàm header sender dùng) sinh %d khung, trùng từng byte với mô hình Python" % len(tx), fails)
    exp = []
    for _, _, r in log:
        code, pl = decode_rsp(r)
        exp.append(["%02x" % code, pl[:2].hex()])
    check(rx == exp, "ch32_boot_rx_feed giải mã đủ %d trả lời của updater, bỏ qua rác + khung hỏng CRC" % len(exp), fails)


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    golden = argv[argv.index("--golden") + 1] if "--golden" in argv else None
    if golden in args:
        args.remove(golden)
    bin_path = args[0] if args else DEFAULT_BIN
    image = open(bin_path, "rb").read()
    fails = []
    hoff = D["CH32_APP_HEADER_OFFSET"]
    ver = int.from_bytes(image[hoff + 4:hoff + 8], "little")
    pages = (len(image) + 63) // 64
    print("Ảnh %s: %d B, %d trang, CRC32 0x%08X, phiên bản %d" % (bin_path, len(image), pages, crc32(image), ver))

    print("Phiên nạp đầy đủ (sender Python -> updater Python):")
    old = bytes(range(256)) * 20
    upd = Updater(reason=1, old_app=old)
    log = run_session(image, upd)
    a = D["CH32_APP_OFFSET"]
    check(len(log) == pages + 3, "số khung = PING + START + %d PAGE + END" % pages, fails)
    check(all(len(f) == D["CH32_BOOT_LEN_PAGE"] + 6 for n, f, _ in log if n.startswith("PAGE")), "khung PAGE dài 71 B", fails)
    check(upd.done and bytes(upd.flash[a:a + len(image)]) == image, "flash giả có đúng ảnh, END ACK", fails)
    pad_end = a + pages * 64
    check(all(b == 0xFF for b in upd.flash[a + len(image):pad_end]), "trang cuối đệm 0xFF", fails)
    m = D["CH32_META_OFFSET"]
    meta = [int.from_bytes(upd.flash[m + 4 * i:m + 4 * i + 4], "little") for i in range(4)]
    check(meta == [D["CH32_META_VALID"], len(image), crc32(image), ver], "metadata VALID, độ dài, CRC, phiên bản", fails)
    code, pl = decode_rsp(log[0][2])
    check(pl[1] == 1 and pl[2] | pl[3] << 8 == D["CH32_BOOT_APP_VERSION_UNKNOWN"], "READY lý do 1, app cũ không rõ phiên bản", fails)

    print("Ca lỗi:")
    frames = sender_frames(image)
    u = Updater()
    check(decode_rsp(u.receive(frames[2][1]))[1] == bytes([D["CH32_BOOT_CMD_PAGE"], D["CH32_BOOT_ERR_STATE"]]), "PAGE trước START -> NAK STATE", fails)
    bad = bytearray(frames[1][1]); bad[3] ^= 1
    check(decode_rsp(u.receive(bytes(bad)))[1][1] == D["CH32_BOOT_ERR_FRAME"], "khung hỏng 1 bit -> NAK FRAME", fails)
    u = Updater()
    for _, f in frames[:-1]:
        u.receive(f)
    req = D["CH32_BOOT_SOF_REQ"]
    wrong = frame(req, D["CH32_BOOT_CMD_END"], len(image).to_bytes(4, "little") + (crc32(image) ^ 1).to_bytes(4, "little"))
    check(decode_rsp(u.receive(wrong))[1][1] == D["CH32_BOOT_ERR_CRC"] and not u.done, "END sai CRC -> NAK CRC", fails)
    noapph = bytearray(image); noapph[hoff] ^= 0xFF
    u = Updater()
    for _, f in sender_frames(bytes(noapph))[:-1]:
        u.receive(f)
    check(decode_rsp(u.receive(sender_frames(bytes(noapph))[-1][1]))[1][1] == D["CH32_BOOT_ERR_IMAGE"], "ảnh thiếu APPH -> NAK IMAGE", fails)

    print("Đối chiếu với C (header dùng chung):")
    c_crosscheck(bin_path, log, fails)

    if golden:
        with open(golden, "w") as g:
            for name, f, r in log:
                g.write("%-9s TX %s\n          RX %s\n" % (name, f.hex(), r.hex()))
        print("Đã ghi khung mẫu vào %s" % golden)
    print("KẾT QUẢ: %s" % ("ĐẠT" if not fails else "%d LỖI" % len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
