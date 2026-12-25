# Kế hoạch: công suất phát, UART CH32↔ESP, logs, OTA

## Đã chốt
- Đo công suất phát: chỉ so năng lượng mỗi lần thức (mJ) và VCC thấp nhất, không tính gửi lại/ACK lỗi.
- 2 chân CH32↔ESP chuyển sang UART:
  - Pin1 (PD6) → RX ESP: USART phần cứng (remap TX ra PD6; kiểm lại datasheet).
  - Pin3 (PA2) ← GPIO0 ESP: serial mềm (PA2 không có USART).
- Mã lệnh 1 byte. CH32→ESP: 0x01 cạn, 0x02 đầy, 0x03 chế độ logs, 0x04+N byte bộ đếm. ESP→CH32: 0xA1 xong, 0xA2 lỗi gửi, 0xA3 đang OTA (giữ nguồn).
- Logs: bộ đếm trong RAM CH32, gửi kèm gói ESP-NOW → receiver → Blynk. Dự phòng: nối tắt 2 chân phao 2–3 s rồi thả → ESP phát softAP xem logs ~3 phút. Đóng cả 2 quá 10 s = lỗi phao, không bật ESP.
- OTA receiver và sender: tải từ GitHub Releases (`version.json` + `.bin`) bằng `ESPhttpUpdate`.
- OTA CH32: updater ~2 KB ở đầu flash chương trình (không dùng vùng BOOT vì phải reset làm thả nổi chân nguồn ESP). App gọi thẳng vào updater, không reset; updater kiểm CRC rồi nhảy sang app. Updater nạp lần đầu qua SWIO, không bao giờ bị ghi đè.

## Checklist
- [x] 1. Đo năng lượng mỗi lần thức theo mức phát 0/5/10/15/17/20.5 dBm (`-D SENDER_TX_POWER_DBM=`). Receiver đã đặt 20.5. Kết quả 24/12: mọi mức ~93–96 mJ/lần thức, khác nhau < 3% (trong sai số) → chốt sender 20.5 dBm. Công cụ: tools/measure_tx_power.py --sweep.
- [x] 2. UART CH32↔ESP + mã lệnh 1 byte (CH32 + sender).
- [x] 3. Bộ đếm logs CH32, gửi kèm ESP-NOW, hiện trên Blynk.
- [x] 4. Chế độ logs bằng nối tắt 2 chân phao + softAP. Nhánh `feat/logs-mode` bd5bd07 (từ 159a50d). CH32 4988→8148 B (2,3 KB do chia 64 bit trong ch32v003_power khi bật AWU), sender 434947 B. Chưa test phần cứng.
- [x] 5. OTA receiver từ GitHub. Nhánh `feat/ota-github` (01cc0b1).
- [x] 6. OTA sender từ GitHub (receiver báo cờ, CH32 giữ nguồn qua 0xA3). Nhánh `feat/ota-sender` (4e93392, 2e47c6c ngưỡng 3200 mV, 159a50d template ở portal + README chân ảo).
- [x] 7. Updater CH32 + OTA CH32 qua sender (code xong, chưa test phần cứng).
  - [x] 7a. Updater + bố cục flash + giao thức nạp. Nhánh `feat/ch32-updater` 319c542. Updater 1948/2048 B, app ở 0x800, metadata trang cuối 0x3FC0. Tài liệu `docs/ch32-updater.md`. Chưa test phần cứng.
  - [x] 7b. App gọi updater (0xA4), sender tải ch32.bin vào flash 0xF7000 rồi đẩy sang, chế độ cứu, receiver so phiên bản; OTA nén gzip receiver/sender. Nhánh `feat/ch32-ota` 2a3b501 (= bd5bd07 + 319c542 + 7b). tools/ch32_boot_sim.py ĐẠT. Kích thước: app CH32 8296 B, sender 442 KB (gz 325 KB), receiver 490 KB (gz 354 KB).

- Chưa test phần cứng: portal/template, OTA thật, remap PD6, serial mềm khi WiFi chạy, heap TLS.
- Chờ Hiếu: sửa phép chia 64 bit ở `ch32v003_power.c:69` (repo thư viện riêng, cần push) để bớt ~2,3 KB flash CH32.
- Việc tiếp: test phần cứng theo thứ tự (1) nạp ch32_full.bin, app chạy như cũ, dòng ngủ; (2) chế độ logs; (3) OTA receiver .gz; (4) OTA sender; (5) OTA CH32 trọn luồng + rút pin giữa chừng → chế độ cứu. Nạp receiver trước sender. Datastream V12 đổi sang String.
- Đã gộp main: merge 3fed318 (feat/ch32-ota), trước đó commit thay đổi dở của Hiếu (492f98d LED nháy số phút, 859be64 TX power, 3504d9e widget, b3776d8 tools/kế hoạch).

## Đợt 2 (25/12)
- [x] 8. Link ESP→CH32 dùng Serial1 phần cứng ở GPIO2 (đổi dây từ GPIO0), TX GPIO1 để debug. Nhánh `feat/link-v2` 915f681. ROM ESP in log boot 74880 ra GPIO2 → CH32 bỏ qua 200 ms đầu, 0xA4 phải tới 2 lần. Sender 438→432 KB.
- [x] 9. Lệnh 0xA5 (sửa lỗi OTA sender không áp dụng do lệnh eboot ở RTC mất khi cắt nguồn): sender OTA xong gửi 0xA5 rồi restart mềm, CH32 giữ nguồn, im 45 s, lệnh phải tới 2 lần; sender mới chờ khung 60 s sau restart mềm. b5a7330, đã gộp main 4d097fc. CH32 app 8592 B, sender 432 KB. Lưu ý: CH32 phải chạy app từ bản này trở lên trước khi OTA sender (app cũ có thể cắt nguồn giữa lúc eboot chép).
- [x] 10. Widget Blynk: thẻ thiết bị V9–V12 (f9f5d0c, đã gộp main). Chưa thử trong app Blynk: nút V11 có nhả ngay khi receiver đặt về 0 không (nếu không thì nhả sau 60 s).
  - Ghi chú: sau đó đã gộp V12 vào V10 (`rx N / tx N / ch32 N`), bỏ V12; datastream còn V0–V11.
- [x] 12. Test OTA receiver: release v1.1.0 (receiver v2, 429120b). Trước đó: receiver bản local ghi sẵn token/mã chung/Wi-Fi cho bản release (7e774d7), CI lấy platform ch32v từ git ghim commit + bỏ CR khi đọc fw_version.h. Hiếu bấm V11, receiver lên bản mới sau ~1 phút (24/12).
- [x] 13. Test OTA sender + CH32 chung một release: tag v1.2.0 (tx 2, ch32 2; offset VCC 70, logs phát 8 dBm, thêm vcc_now). Cần pin phao >= 3,2 V. Kiểm V10 = "rx 2 / tx 2 / ch32 2". ĐẠT (24/12, 8132978): lên đủ v2; sau khi nạp CH32 báo cạn là do để hở 2 chân phao trên bàn, không phải lỗi.
- [x] 15. App CH32 báo khi khởi động (Hiếu chốt 24/12): sau nạp/mất nguồn, CH32 đọc phao và báo như thường nếu cạn/đầy (phòng lỡ lần phao đổi lúc đang nạp); phao giữa chừng thì gửi khung chỉ báo LINK_CH_BOOT_REPORT 0x05, sender gắn MSG_FLAG_REPORT_ONLY 0x02, receiver không đổi bơm, cập nhật V10/V1/V2/V9, log "CH32 vN khởi động". Kèm log V11 ghi cả tx/ch32 trên release. Release v1.3.0 (rx 3, tx 3, ch32 3). ĐẠT (25/12): sau nạp cứu có "🔄 CH32 v3 khởi động", V9 last=boot, bộ đếm về 0.
- [x] 16. V10 rõ tên (Receiver/Sender/CH32) + dấu (*vN) chờ cập nhật, (⬆vN) đã ra lệnh; log ✅ khi lên bản; receiver v4. ĐẠT (25/12, cae5658): thấy "CH32 v2 (⬆v3)" rồi "CH32 v3". Sửa thêm (chưa release): receiver kiểm cập nhật 10 s sau khởi động, rx 5 -> v1.4.1.
- [x] 17. Sender báo tiến trình OTA (OTA_REPORT): 📥 tải xong/bắt đầu nạp CH32, lỗi tải/nạp, 🛟 nạp từ ảnh lưu; sender v4. Release v1.4.0 (rx 4, tx 4, ch32 3); dùng lượt CH32 v2->v3 để thử bước 14 (rút ESP hoặc pin khi thấy 📥). ĐẠT (25/12): nhận "📥 ... bắt đầu nạp CH32" và "🛟 ... nạp lại từ ảnh đã lưu".
- [x] 14. Thử rút pin giữa lúc nạp CH32 (chế độ cứu), dùng luôn lượt nạp ch32 v3 của v1.3.0. ĐẠT (25/12, v1.4.0): rút ESP lúc nạp trang (sau 📥) -> CH32 vào chế độ cứu, ngủ 30 phút vì ESP chưa cắm; reset lại -> 🛟 nạp từ ảnh lưu (~6 s) -> CH32 v3. Chưa thử rút pin cả mạch.
- [x] 11. Thư viện ch32v003_power: bỏ chia 64 bit, thêm POWER_ENABLE_TIMER. Commit 287eabe nhánh `fix/no-64bit-div` ở /mnt/data/projects/hardware/ch32v003_power (v2.0.6), test host khớp 100%, app phao bớt 2500 B. Đã push main + tag v2.0.6 (24/12), project ghim `#v2.0.6`, app CH32 8764 -> 6260 B. Còn thử trên mạch: chập 2 chân phao để kiểm hẹn giờ thức lại (FLOAT_ERR_RECHECK_MS).
- [x] 18. CH32 v4 gửi lại khi gửi lỗi (Hiếu chốt 25/12): lỗi (0xA2 hoặc ESP im) thì không ghi là đã gửi, ngủ kèm hẹn giờ thử lại sau 1, 2, 5, 10, 30 phút rồi mỗi 60 phút tới khi gửi được; phao đổi thì vẫn thức gửi ngay. Lý do: receiver tự cập nhật/kiểm bản/mất điện thì lỡ gói, trước đây CH32 coi như đã gửi nên mất tới lần phao đổi sau. Commit 7bf48a4, release v1.5.0: app 6524 B, sim ĐẠT, build sender/receiver đạt. HIL (CH32V003F4P6, không cắm ESP, 25/12): hẹn 1 phút thức sau 63,3 s, 2 phút sau 126,6 s (LSI chậm ~5,5%), lịch 1->2->5 đúng. Mạch thật 25/12 ĐẠT: rút receiver, đổi phao rồi giữ nguyên, gửi hỏng 2 lần, cắm lại receiver thì lần thức hẹn giờ gửi được (V9 wake=2,fail=2, V3 bật bơm 09:08).
