import os

from SCons.Script import DefaultEnvironment

# Ép PlatformIO luôn bật màu ANSI trong mọi luồng con
os.environ["PLATFORMIO_FORCE_ANSI"] = "true"

env = DefaultEnvironment()
current_env = env["PIOENV"]

env.AddCustomTarget(
    name="upload_and_sdi_monitor",
    title="Upload and Monitor SDI",
    dependencies=[],
    actions=[
        f"pio run -t upload -e {current_env}",
        f"pio run -t sdi_printf_monitor -e {current_env}"
    ],
)

# ------------------------------------------------------------------
# Updater CH32 (docs/ch32-updater.md): app link ở 0x0800, updater ở 0x0000
# ------------------------------------------------------------------
if current_env == "ch32v003_power_manager":
    import importlib.util

    _spec = importlib.util.spec_from_file_location(
        "ch32_combine", os.path.join(env.subst("$PROJECT_DIR"), "tools", "ch32_combine.py"))
    ch32_combine = importlib.util.module_from_spec(_spec)
    _spec.loader.exec_module(ch32_combine)

    build_dir = env.subst("$BUILD_DIR")
    swio_bin = os.path.join(build_dir, "firmware_swio.bin")
    full_bin = os.path.join(build_dir, "ch32_full.bin")
    updater_bin = os.path.join(env.subst("$PROJECT_BUILD_DIR"), "ch32v003_updater", "firmware.bin")

    def ch32_after_bin(source, target, env):
        with open(str(target[0]), "rb") as f:
            app = f.read()
        # Ảnh SWIO của app: đệm 0xFF tới hết flash để xóa metadata cũ (updater sẽ tin app vừa nạp)
        with open(swio_bin, "wb") as f:
            f.write(ch32_combine.pad_app(app))
        print("CH32 " + ch32_combine.info(app))
        if os.path.isfile(updater_bin):
            with open(updater_bin, "rb") as f:
                upd = f.read()
            with open(full_bin, "wb") as f:
                f.write(ch32_combine.combine(upd, app))
            print("CH32 updater %d B; ch32_full.bin: minichlink -w %s flash -b" % (len(upd), full_bin))
        else:
            print("CH32: chưa có %s, build env ch32v003_updater trước để có ch32_full.bin" % updater_bin)

    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", ch32_after_bin)

    # Upload SWIO chỉ ghi vùng app + metadata, không đụng updater ở 0x08000000
    env.Replace(UPLOADCMD='$UPLOADER $UPLOADERFLAGS -w "%s" 0x08000800 -b' % swio_bin)
