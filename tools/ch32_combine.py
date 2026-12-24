#!/usr/bin/env python3
"""Ghép ảnh nạp SWIO cho CH32V003 (bố cục: include/ch32_boot_protocol.h, docs/ch32-updater.md).

  ch32_full.bin  = updater (đệm 0xFF tới 2 KB) + app + 0xFF tới hết 16 KB (metadata trống)
                   -> nạp chip mới:  minichlink -w ch32_full.bin flash -b
  firmware_swio.bin = app + 0xFF tới hết flash (xóa luôn metadata, updater sẽ tin app)
                   -> chỉ nạp lại app: minichlink -w firmware_swio.bin 0x08000800 -b

Dùng tay:  python tools/ch32_combine.py [updater.bin] [app.bin] [out_full.bin]
(mặc định lấy từ .pio/build/ch32v003_updater và .pio/build/ch32v003_power_manager)
"""
import os
import sys
import zlib

FLASH_SIZE = 16384
UPDATER_SIZE = 2048
PAGE_SIZE = 64
APP_MAX_SIZE = FLASH_SIZE - UPDATER_SIZE - PAGE_SIZE  # 14272
APP_HEADER_OFFSET = 0xC0
APP_MAGIC = 0x48505041  # "APPH"
UPDATER_MAGIC = 0x544F4F42  # "BOOT", word ở 0x08

BUILD = os.path.join(".pio", "build")
DEFAULT_UPDATER = os.path.join(BUILD, "ch32v003_updater", "firmware.bin")
DEFAULT_APP = os.path.join(BUILD, "ch32v003_power_manager", "firmware.bin")
DEFAULT_FULL = os.path.join(BUILD, "ch32v003_power_manager", "ch32_full.bin")


def _word(data, off):
    return int.from_bytes(data[off:off + 4], "little")


def check_app(app):
    if len(app) > APP_MAX_SIZE:
        raise ValueError("app %d B > %d B (vùng app)" % (len(app), APP_MAX_SIZE))
    if len(app) < APP_HEADER_OFFSET + 16 or _word(app, APP_HEADER_OFFSET) != APP_MAGIC:
        raise ValueError("app thiếu đầu ảnh APPH ở offset 0x%X (đúng là ảnh link ở 0x0800?)" % APP_HEADER_OFFSET)


def check_updater(upd):
    if len(upd) > UPDATER_SIZE:
        raise ValueError("updater %d B > %d B" % (len(upd), UPDATER_SIZE))
    if _word(upd, 8) != UPDATER_MAGIC:
        raise ValueError("updater thiếu magic BOOT ở 0x08")


def pad_app(app):
    check_app(app)
    return app + b"\xff" * (FLASH_SIZE - UPDATER_SIZE - len(app))


def combine(upd, app):
    check_updater(upd)
    return upd + b"\xff" * (UPDATER_SIZE - len(upd)) + pad_app(app)


def info(app):
    return "app %d B, CRC32 0x%08X, phiên bản %d, trống %d B" % (
        len(app), zlib.crc32(app), _word(app, APP_HEADER_OFFSET + 4), APP_MAX_SIZE - len(app))


def main(argv):
    upd_path = argv[1] if len(argv) > 1 else DEFAULT_UPDATER
    app_path = argv[2] if len(argv) > 2 else DEFAULT_APP
    out_path = argv[3] if len(argv) > 3 else DEFAULT_FULL
    with open(upd_path, "rb") as f:
        upd = f.read()
    with open(app_path, "rb") as f:
        app = f.read()
    full = combine(upd, app)
    with open(out_path, "wb") as f:
        f.write(full)
    print("updater %d B / %d B; %s" % (len(upd), UPDATER_SIZE, info(app)))
    print("Đã ghi %s (%d B). Nạp chip mới: minichlink -w %s flash -b" % (out_path, len(full), out_path))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
