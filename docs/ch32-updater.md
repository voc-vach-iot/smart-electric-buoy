# Updater (bootloader) CH32V003

Updater nằm ở đầu flash CH32V003J4M6. Khi khởi động nó kiểm app rồi chạy app. Khi app gọi (hoặc app hỏng), nó nhận firmware mới từ ESP-01 sender qua đúng 2 dây link đang dùng.
Không dùng vùng BOOT hệ thống của chip, vì phải reset mới vào được vùng đó, mà reset làm chân nguồn ESP (pin6) thả nổi giữa lúc cập nhật.

Định nghĩa dùng chung (C/C++): [`include/ch32_boot_protocol.h`](../include/ch32_boot_protocol.h). Mã nguồn: [`src/ch32v003_updater/updater.c`](../src/ch32v003_updater/updater.c).

## Bố cục flash (16 KB, trang 64 B)

| Vùng | Địa chỉ | Kích thước | Ghi chú |
|---|---|---|---|
| Updater | 0x0000–0x07FF | 2048 B (đang dùng 1948 B) | Chỉ nạp qua SWIO; updater không bao giờ ghi vùng này |
| App | 0x0800–0x3FBF | 14272 B = 223 trang (app hiện tại 8296 B) | `ch32.bin` trên release là ảnh vùng này |
| Metadata | 0x3FC0–0x3FFF | 64 B (trang cuối) | Xem bên dưới |

Flash người dùng được ánh xạ ở cả 0x00000000 và 0x08000000. Code link ở 0x0000xxxx; thanh ghi `FLASH->ADDR` khi xóa/ghi và minichlink dùng 0x0800xxxx.

Đầu updater (cố định):

| Offset | Nội dung |
|---|---|
| 0x00 | `j reset`: CPU chạy từ đây sau reset/cấp nguồn |
| 0x04 | `j update`: app nhảy vào đây để cập nhật (`CH32_BOOT_UPDATE_ENTRY`) |
| 0x08 | `CH32_BOOT_UPDATER_MAGIC` = 0x544F4F42 ("BOOT") |
| 0x0C | `CH32_BOOT_PROTO_VERSION` (hiện là 1) |

Đầu ảnh app (`ch32_app_header_t`, 16 B) ở **0x08C0** (app + `CH32_APP_HEADER_OFFSET` 0xC0, ngay sau bảng vector 0x800–0x89B): magic 0x48505041 ("APPH"), `version` = `FW_VERSION_CH32`, `proto`, word dự trữ. File [`src/ch32v003_app/app_header.c`](../src/ch32v003_app/app_header.c) tạo phần này. [`ld/ch32v003_app.ld`](../ld/ch32v003_app.ld) giữ nó cố định và báo lỗi khi link nếu sai chỗ. Updater đọc `version` ở đây để báo ESP. Ảnh không có magic thì bị từ chối ở bước END, nên nạp nhầm `ch32_full.bin` hay file lạ vào vùng app sẽ không được chấp nhận.

## Metadata (0x08003FC0)

| Word | Nội dung |
|---|---|
| 0 | Trạng thái: 0xFFFFFFFF trống / `UPDATING` 0x54445055 / `VALID` 0x4B4F5041 |
| 1 | Độ dài app (byte) |
| 2 | CRC32 app (zlib) |
| 3 | Phiên bản app (copy từ đầu ảnh) |
| 4–15 | 0xFF |

Quy tắc khi khởi động:
- **Trống** (vừa nạp SWIO): tin app nếu word đầu app khác 0xFFFFFFFF và có magic APPH. Không kiểm CRC (SWIO đã tự kiểm khi nạp). Vì vậy nạp SWIO lần đầu không cần công cụ tạo metadata.
- **VALID**: tin app nếu 0 < độ dài ≤ 14272 và CRC32 trên flash khớp. CPU chạy 8 MHz lúc reset, nên kiểm 5 KB mất khoảng 40–50 ms, kiểm cả vùng app khoảng 130 ms. Chỉ tốn thời gian này khi cấp nguồn/reset; thức dậy từ standby không đi qua bước này.
- **Giá trị khác** (UPDATING, rác): app hỏng, vào chế độ cứu.

Thứ tự ghi khi cập nhật: START xóa trang metadata và ghi UPDATING trước khi đụng tới trang app nào. END kiểm CRC xong mới xóa metadata và ghi VALID. Mất điện ở bất kỳ bước nào:
- trước START: app cũ còn nguyên;
- giữa các PAGE: UPDATING, vào chế độ cứu;
- sau khi END đã xóa metadata mà chưa ghi VALID: metadata trống, app đã đủ, nên vẫn chạy.

## Luồng khởi động

```
Reset/cấp nguồn -> 0x00
  PC2 (pin6) = HIGH ngay (tắt ESP; trước đó chân thả nổi vài µs)
  app hợp lệ? -> nhảy 0x0800 (handle_reset của app: sp, mtvec, .data/.bss, SystemInit...)
  không -> CHẾ ĐỘ CỨU, lặp:
      clock HSI 24 MHz, bật ESP, chờ 200 ms (ROM ESP in log boot ra GPIO2)
      phiên nạp (READY reason=1 mỗi 100 ms tới khi ESP lên tiếng)
      thành công -> tắt ESP -> reset phần mềm -> app mới
      thất bại (20 s không ai trả lời / 30 s im lặng / EXIT) -> tắt ESP, PD6 và PA2 về LOW
         -> standby, AWU ~30.7 s x 60 lần ≈ 30 phút (đếm bằng cờ EXTI9, không bật ngắt) -> thử lại

App gọi -> 0x04 (không reset; ESP đang bật)
  tắt MIE (ngắt của app), clock về HSI 24 MHz (tắt PLL), cấu hình lại PA2/PD6/USART
  phiên nạp (READY reason=0)
  xong (thành công hay không) -> tắt ESP -> reset phần mềm
     -> nhánh reset: app hợp lệ thì chạy; dở dang (UPDATING) thì vào chế độ cứu ngay
```

Updater không dùng ngắt, không có biến toàn cục (linker script báo lỗi nếu có `.data/.bss`), chỉ dùng stack.

## Ngắt của app: dùng mtvec riêng, không cần updater chuyển tiếp

- Startup của ch32v003fun (`handle_reset` trong `ch32fun/ch32fun.c`) tự ghi `mtvec = InterruptVector | 3`: chế độ bảng vector, mỗi mục là địa chỉ tuyệt đối. Link app ở 0x0800 thì bảng vector cũng nằm ở 0x0800. Disasm xác nhận: `auipc/addi a3 -> 0x800; ori a3,a3,3; csrw mtvec,a3`. Các mục trong bảng là địa chỉ tuyệt đối 0x0Fxx.
- QingKe V2A yêu cầu địa chỉ bảng vector căn 1 KB. 0x0800 thỏa điều kiện (căn 2 KB). Nếu sau này đổi kích thước updater thì phải giữ bội 1 KB.
- App hiện tại thật ra không bật ngắt nào: `ch32v003_power` chỉ dùng sự kiện EXTI/AWU (WFE), `SysTick_Handler` trỏ tới `DefaultIRQHandler`. Dù vậy, cách trên vẫn đúng cho mọi ngắt mà app thêm sau này.

Nguồn tham khảo:
- QingKeV2 Microprocessor Manual V1.2, mục mtvec: "BASEADDR[31:2] … needs to be 1KB aligned"; MODE1 = 1 là bảng địa chỉ tuyệt đối ([PDF](https://hubtronics.in/docs/ch32v003f4u6.pdf)).
- CH32V003 Reference Manual, mục 6.5.3.2 MTVEC ([PDF](https://ch32-riscv-ug.github.io/CH32V003/datasheet_en/CH32V003RM.PDF)).
- Dale Wheat, "CH32V00x – More Thoughts" (bảng vector đặt được trên mọi biên 1 KB qua mtvec) ([blog](https://www.dalewheat.com/blog/news/ch32v00x-more-thoughts-and-more-pcbs/)).
- `framework-ch32v003fun`: `ch32fun/ch32fun.c` (`handle_reset`, `DEFAULT_INTERRUPT_VECTOR_CONTENTS` trong `ch32v003hw.h`), trình tự xóa/ghi trang lấy theo `examples/flashtest/flashtest.c`.

## Giao thức khung

Dây và tốc độ giữ nguyên như app:
- ESP GPIO2 (UART1 TX, `Serial1`) → CH32 PA2 (pin3), 19200 8N1. Updater nhận bằng bit-bang. Link v2 đổi từ GPIO0 (serial mềm) sang GPIO2; phía CH32 không đổi nên updater giữ nguyên.
- CH32 PD6 (pin1, USART1 remap-2) → ESP RX, 115200 8N1.

Mọi khung có dạng `[SOF][mã][payload, độ dài cố định theo mã][CRC32 LE 4 B]`. CRC32 (zlib) tính trên `[mã][payload]`, dùng hàm `ch32_crc32()` trong header. SOF ESP→CH32 là 0x5A, CH32→ESP là 0xA5; cả hai khác các byte của giao thức app (`link_protocol.h`).

| ESP → CH32 | Mã | Payload | CH32 trả lời |
|---|---|---|---|
| PING | 0x50 | 0 B | READY |
| START | 0x53 | độ dài ảnh u32 | ghi metadata UPDATING → ACK / NAK(RANGE, FLASH) |
| PAGE | 0x44 | số trang u8 (0..222) + 64 B | xóa + ghi + đọc lại → ACK(arg = số trang) / NAK(STATE, RANGE, FLASH) |
| END | 0x45 | độ dài u32, CRC32 u32 | kiểm magic + CRC, ghi VALID → ACK, tắt ESP, reset / NAK(STATE, RANGE, IMAGE, CRC, FLASH) |
| EXIT | 0x58 | 0 B | ACK, tắt ESP, reset (app hỏng thì ngủ 30 phút rồi thử lại) |

| CH32 → ESP | Mã | Payload |
|---|---|---|
| READY | 0x52 | proto, lý do (0 = app gọi, 1 = cứu/cần firmware), phiên bản app u16 (0xFFFF = không rõ), 64, 223 |
| ACK | 0x06 | mã lệnh, arg |
| NAK | 0x15 | mã lệnh, mã lỗi: 1 FRAME (CRC khung sai), 2 RANGE, 3 STATE, 4 FLASH, 5 CRC (ảnh), 6 IMAGE (thiếu APPH), 7 UNKNOWN |

Thời gian:
- CH32 gửi READY tự phát mỗi 100 ms tới khi nhận được khung hợp lệ đầu tiên.
- Bỏ phiên nếu 20 s không có khung hợp lệ nào, hoặc đã liên lạc rồi mà 30 s không có khung nào. Trong lúc ESP còn tải ảnh, ESP gửi PING ít nhất 10 s một lần.
- Khoảng hở giữa 2 byte trong một khung không quá 5 ms.
- ESP chờ trả lời tối đa 500 ms, rồi gửi lại tối đa khoảng 5 lần. Mỗi PAGE mất khoảng 37 ms truyền + 6 ms xóa/ghi. END mất khoảng 25 ms tính CRC 5 KB (24 MHz).

Ảnh 5 KB = 79 trang, mất khoảng 4 s.

## Build và nạp lần đầu

```
pio run -e ch32v003_updater -e ch32v003_power_manager
```
(env updater đứng trước app trong `platformio.ini`, nên build đúng thứ tự)

Sau khi build, script `ch32v003_extra_scripts.py` tạo thêm trong `.pio/build/ch32v003_power_manager/`:
- `firmware.bin`: ảnh app (= `ch32.bin` của release, dùng cho OTA).
- `firmware_swio.bin`: app + 0xFF tới hết flash. Nạp file này thì metadata cũ cũng bị xóa.
- `ch32_full.bin`: updater (đệm tới 2 KB) + app + 0xFF tới 16 KB.

Muốn ghép tay thì chạy `python tools/ch32_combine.py [updater.bin] [app.bin] [out.bin]`.

Lệnh nạp (SWIO, minichlink):
- **Chip mới / chip đang chạy firmware cũ (app ở 0x0000):** `/mnt/data/.system/platformio/packages/tool-minichlink/minichlink -w .pio/build/ch32v003_power_manager/ch32_full.bin flash -b`. Hoặc tải `ch32_full.bin` trên release về rồi chạy cùng lệnh.
- **Chỉ nạp lại app** (`pio run -e ch32v003_power_manager -t upload`): ghi `firmware_swio.bin` ở 0x08000800, không đụng updater, đồng thời xóa metadata.
- **Chỉ nạp lại updater** (`pio run -e ch32v003_updater -t upload`): ghi 2 KB đầu, không đụng app/metadata.

Lưu ý: nạp riêng app khi chip chưa có updater thì chip không chạy, vì ở 0x0000 không có gì nhảy sang 0x0800.

## Rủi ro còn lại (cần test phần cứng)

1. **Chưa chạy thật lần nào.** Cần kiểm theo thứ tự:
   - nạp `ch32_full.bin` → app chạy như cũ (phao đánh thức, gửi ESP, standby ~10 µA);
   - `pio run -t upload` của app → app chạy;
   - ghi tay metadata = UPDATING (hoặc xóa một trang app) → updater bật ESP, gửi READY reason=1, rồi ngủ 30 phút. Đo dòng lúc ngủ.
2. **Dòng standby của updater:** updater không tắt SWD lúc ngủ như `ch32v003_power`. Theo ghi chú của thư viện, chân SWIO thả nổi có thể làm chip thức liên tục (khoảng 11.5 µA thay vì 10 µA). Updater chỉ đếm các lần thức do AWU, nên thời gian ngủ vẫn đúng; chỉ tốn thêm chút dòng, và chỉ khi app đã hỏng.
3. **Bit-bang 19200 lúc flash đang ghi:** CPU đứng khoảng 6 ms mỗi trang. Không mất byte vì ESP chỉ gửi khung tiếp theo sau khi nhận ACK. ESP không được gửi dồn.
4. **PC2 thả nổi** từ lúc reset tới lệnh đầu của updater (vài µs ở 8 MHz). Trước đây app để nổi khoảng 1 s (`delayMs(1000)` trước `setup()`), nên giờ tốt hơn. Reset phần mềm sau khi nạp xong cũng chỉ thả nổi trong khoảng thời gian đó.
5. **App gọi updater khi PLL 48 MHz đang chạy:** updater chuyển về HSI 24 MHz và giữ nguyên độ trễ flash của app (1 wait state, vẫn đúng). Sau đó luôn reset, nên app luôn khởi động từ trạng thái sạch.
6. **Chế độ cứu với sender cũ** (trước bước 7b, chưa hiểu READY): ESP bật khoảng 20 s mỗi 30 phút. Trung bình khoảng 0.8 mA (ESP ~70 mA). Pin chịu được vài ngày tới vài tuần, đủ thời gian nạp lại bằng SWIO.
7. **Updater còn trống 100 B.** Thêm tính năng (ví dụ kiểm phiên bản tối thiểu) thì phải lên 3 KB. Khi đó app phải dời tới 0x0C00 (vẫn là bội 1 KB), đổi `ld/ch32v003_app.ld`, `CH32_UPDATER_SIZE`, `CH32_APP_ENTRY`, và tất cả chip phải nạp lại bằng SWIO.

## Cập nhật qua sender (bước 7b, đã làm)

### Báo phiên bản và ra lệnh
- App gửi thêm 1 byte phiên bản ở cuối log trong khung UART (`LINK_LOG_LEN` = 10, `link_protocol.h`), lấy từ `ch32AppHeader.version`, tức đúng giá trị updater đọc ở 0x08C0. Sender vẫn nhận khung kiểu cũ 12 byte của app trước 7b (phiên bản = 0, không rõ).
- `struct_message` thêm `ch32_ver` và `flags`, `ota_message` thêm `ch32_ver` (phiên bản đích). Cả hai nằm trong byte đệm cuối struct nên kích thước không đổi (24 B và 108 B, có `static_assert`): sender/receiver khác đời vẫn nhận gói của nhau.
- Receiver (`handleEspNowData`): sender cũ hơn `version.json` thì `ota = 1` (sender). Sender đã mới nhất, `ch32_ver` khác 0 và nhỏ hơn số `ch32` thì `ota = 2` (CH32). Cả hai cần VCC >= `OTA_MIN_VCC_MV` và chờ `OTA_RESEND_COOLDOWN_MS` (1 giờ) giữa 2 lệnh cùng loại, mốc tính riêng. V10 hiện `Receiver vN | Sender vN | CH32 vN`, kèm `(*vN)` khi release có bản mới chưa ra lệnh, `(⬆vN)` khi gói phao gần nhất đã được ra lệnh.

### Sender tải và nạp (`runCh32UpdateThenShutdown`)
1. Gửi 0xA3 giữ nguồn như OTA sender, nối Wi-Fi từ `ota_message` (tối đa 20 s), tải `UPDATE_BASE_URL "ch32.bin"` (HTTPS, BearSSL insecure, bộ đệm như OTA sender) thẳng vào flash ESP theo khối 256 B.
2. Kiểm: kích thước trong (0xD0, 14272], magic APPH ở 0xC0, phiên bản ở 0xC4 bằng `ota_message.ch32_ver` (0 = không kiểm), tính CRC32 trên flash. Ghi bản ghi `{magic "C32I", len, crc, version}`. Xong mới tắt Wi-Fi.
3. Gửi 0xA4 (`LINK_ESP_CH32_UPDATE`) hai lần cách 3 ms, chờ READY tối đa 1 s, thử 3 lần. App mới chỉ nhận khi 2 byte 0xA4 tới liền nhau trong `ESP_CMD_CONFIRM_MS` (1,5 s; lọc rác log ROM trên GPIO2 nếu ESP reset giữa phiên), app cũ nhận ngay byte đầu. App kiểm magic BOOT ở 0x08, tắt ngắt, nhảy 0x04. App cũ không có updater bỏ qua 0xA4, sender trả 0xA2 như lỗi gửi.
4. PING → START → PAGE 0..N-1 → END. Mỗi khung chờ trả lời 500 ms, gửi lại tối đa 5 lần khi hết giờ hoặc NAK FRAME/FLASH. NAK khác (RANGE, STATE, CRC, IMAGE) thì làm lại từ PING/START, tối đa 2 lượt. Vẫn lỗi thì gửi EXIT. NAK CRC/IMAGE/RANGE còn xóa magic bản ghi để lần sau tải lại.
5. END được ACK: updater tắt ESP và reset. Sender chỉ chờ bị cắt nguồn.

Khung dựng và giải mã bằng các hàm `ch32_boot_frame`, `ch32_boot_page_payload`, `ch32_boot_rx_feed` ở cuối `ch32_boot_protocol.h` (updater không dùng nên không tốn chỗ). `tools/ch32_boot_sim.py` biên dịch chính các hàm này, đối chiếu từng byte với mô hình Python của sender và updater, và chạy các ca lỗi:

```
python tools/ch32_boot_sim.py [ch32.bin] [--golden khung.txt]
```

### Vùng lưu ảnh trong flash ESP (sender, `eagle.flash.1m.ld`, không FS)

| Vùng | Địa chỉ flash |
|---|---|
| Sketch | 0x00000 – ~0x6C000 (sender ~432 KB) |
| Ảnh ch32.bin | 0xF7000 – 0xFAFEF (4 sector = 16 KB ngay dưới `_FS_start`; ảnh tối đa 14272 B) |
| Bản ghi ảnh | 0xFAFF0 (16 B cuối vùng) |
| EEPROM / RF cal / Wi-Fi SDK | 0xFB000 / 0xFC000 / 0xFD000 – 0xFFFFF |

Địa chỉ tính lúc chạy từ `_FS_start`, và sender kiểm vùng này nằm sau sketch đang chạy (`ESP.getSketchSize()`). OTA sender ghi bản tạm sát dưới `_FS_start` nên sẽ đè lên ảnh: bản ghi hỏng thì coi như không có ảnh, lần sau tải lại. Thứ tự "sender trước, CH32 sau" làm việc này không gây hại.

### Chế độ cứu (`runCh32Rescue`)
Sender khởi động mà nhận READY (SOF 0xA5) thay cho khung trạng thái:
1. PING ngay để updater ngừng phát READY và chuyển sang hạn 30 s im lặng. Từ đó, mọi bước chậm (ESP-NOW, Wi-Fi, TLS, tải) đều PING mỗi 5 s (`CH32_RESCUE_PING_MS`), không chờ trả lời.
2. Ảnh lưu trong flash ESP còn đúng (bản ghi + CRC) thì nạp luôn, không cần Wi-Fi.
3. Không có ảnh: gửi `struct_message` có `MSG_FLAG_CH32_RESCUE` (không đổi bơm). Receiver trả `ota = 2` nếu VCC đủ và đã biết số `ch32` trên release, không so phiên bản, không tính cooldown, rồi ghi V3. Sau đó tải như trên và nạp.
4. Không có ảnh, không được lệnh hoặc tải lỗi thì gửi EXIT: updater tắt ESP, ngủ ~30 phút rồi thử lại.

Thời gian chờ của updater (20 s chưa liên lạc / 30 s im lặng) đủ vì sender PING ngay khi thấy READY rồi giữ bằng PING mỗi 5 s. Không cần sửa updater (vẫn 1948 B).

READY lý do 0 lúc sender khởi động (ESP bị reset giữa phiên do app gọi) cũng đi đường này: có ảnh thì nạp, không có thì EXIT, không xin tải.

### Tin khởi động (0x05, FW v3)
App vừa nạp xong chỉ ngủ chờ phao nên receiver phải đợi lần phao đổi trạng thái mới biết phiên bản mới. Từ v3, mỗi lần app khởi động (sau nạp, thay pin, sụt nguồn) nó đọc phao rồi gửi một lần. Phao đang cạn/đầy thì gửi khung trạng thái như thường (lúc nạp có thể đã lỡ một lần phao đổi; receiver điều khiển bơm như thường, V10 tự cập nhật vì khung có phiên bản). Còn lại (phao giữa chừng, nối tắt, lỗi phao) gửi khung `[0x05][0x04][log...][xor]` (`LINK_CH_BOOT_REPORT`, lý do thức = 0x05), không vào chế độ logs, `lastSentState` giữ NONE. Lần gửi lúc khởi động không tăng bộ đếm thức. Pha 0xA3/0xA4/0xA5 chạy như tin phao (riêng 0xA5 không đọc lại phao cho tin này).

Sender gửi `struct_message` có `MSG_FLAG_REPORT_ONLY` (0x02), `status` = tắt. Receiver bỏ qua `status`: không đổi bơm, không đẩy trạng thái bơm; vẫn cập nhật V1/V2, V10, V9 (`last=boot`), ghi V3 "🔄 CH32 vN khởi động". Lệnh OTA tính như gói thường. Sender cũ (trước v3) không nhận khung 0x05 (trả 0xA2 sau thời gian chờ), nên phải lên sender v3 trước CH32 v3.

### Sender báo tiến trình OTA (`OTA_REPORT`, sender v4)
Trước đây receiver chỉ biết kết quả OTA khi phao gửi tin kế tiếp. Từ sender v4, sender gửi thêm gói `OTA_REPORT` (cuối `enum MessageType`, receiver cũ bỏ qua) qua ESP-NOW unicast tới receiver đã lưu, không chờ ACK, gửi tối đa 2 lần, mỗi lần chờ callback 200 ms. Dùng lại `struct_message` 24 B: `status` = mã `OTA_RPT_*`, `ch32_ver` = phiên bản ảnh, `log_wake` = chi tiết (kích thước ảnh hoặc mã lỗi). Gửi lỗi thì bỏ qua, không ảnh hưởng OTA. Receiver ghi V3:

| Mã | Lúc gửi | Log V3 |
|---|---|---|
| `SENDER_DL_OK` | Tải + ghi xong sender, trước 0xA5 | 📥 Sender đã tải bản vX, đang khởi động lại |
| `SENDER_DL_FAIL` | Wi-Fi/tải lỗi, trước 0xA2 | ❌ Sender tải bản mới lỗi (mã N) |
| `CH32_DL_OK` | Tải + kiểm xong `ch32.bin`, ngay trước khi tắt Wi-Fi | 📥 Sender đã tải ch32.bin vN (B byte), bắt đầu nạp CH32 |
| `CH32_DL_FAIL` | Wi-Fi/tải `ch32.bin` lỗi | ❌ Sender tải ch32.bin lỗi |
| `CH32_NO_UPDATER` | App không vào updater | ❌ CH32 không vào updater (cần nạp ch32_full.bin bằng SWIO) |
| `CH32_FLASH_FAIL` | `ch32Flash` lỗi, trước EXIT (chi tiết = NAK gần nhất) | ❌ Nạp CH32 vN lỗi (NAK n / updater không trả lời) |
| `RESCUE_FROM_STORE` | Chế độ cứu, trước khi nạp ảnh đã lưu | 🛟 Chế độ cứu: sender nạp lại CH32 vN từ ảnh đã lưu |

Không có báo "nạp xong": END được ACK là updater cắt nguồn ESP ngay. Kết quả thành công thấy qua tin khởi động của app ("🔄 CH32 vN khởi động", "✅ CH32 đã lên vN"). Mốc 📥 CH32 cho biết lúc bắt đầu nạp (nạp trang chỉ ~4–5 s), dùng để thử rút ESP/pin giữa lúc nạp.

Khi radio đang tắt (báo lỗi nạp, chế độ cứu từ ảnh lưu), sender bật STA trên kênh đã lưu trong EEPROM, gửi, rồi tắt hẳn radio trước khi nạp trang: radio bật làm sụt VCC ESP (~0,3 V qua transistor nguồn). Trong lúc gửi vẫn giữ nguồn (0xA3 khi app còn chạy, PING khi đã ở updater).

### Còn phải thử trên phần cứng
1. Toàn bộ luồng: app nhận 0xA4 → READY lý do 0 → nạp 130 trang → app mới chạy, V10 (phần `CH32`) lên phiên bản mới.
2. Rút pin lúc đang PAGE → cấp nguồn lại vào chế độ cứu → sender nạp lại từ ảnh đã lưu, không bật Wi-Fi.
3. Chế độ cứu khi chưa có ảnh (vd vừa OTA sender): xin lệnh, tải, nạp. Đo tổng thời gian ESP bật.
4. UART1 TX (GPIO2) lúc Wi-Fi đang chạy: phần cứng nên không còn lỗi nhịp như serial mềm cũ; vẫn PING 5 s một lần cho 6 lần thử trong 30 s. Kiểm GPIO2 lúc boot: ROM in log 74880 ra GPIO2, CH32 bỏ qua 200 ms đầu; app chỉ vào updater khi nhận 0xA4 hai lần liền.
5. Heap khi tải: BearSSL bộ đệm RX 16 KB (GitHub không hỗ trợ MFLN) cộng HTTPClient; log `Dbg: ch32.bin HTTP ...` in heap còn lại khi bật `DEBUG_MODE`.
6. Bộ đếm logs trong RAM của CH32 về 0 sau khi nạp (updater reset chip).
7. OTA sender rồi CH32 trong cùng lần thức: sender gửi 0xA5, reset mềm, eboot chép ảnh (đo thời gian thật, so với `ESP_REBOOT_QUIET_MS` 45 s), bản mới gửi khung sau quãng im, receiver ra OTA_CH32 ngay.

## OTA sender và 0xA5 (link v2)
Lệnh chép ảnh của eboot nằm trong RTC memory (`core_esp8266_eboot_command.cpp`, `RTC_MEM` 0x60001200), mất khi cắt nguồn. Bản trước báo 0xA1 rồi để CH32 cắt nguồn nên OTA sender không bao giờ được áp dụng. Nay:
- Sender OTA xong gửi 0xA5 (2 lần), flush, `ESP.restart()`. Bản mới thấy `REASON_SOFT_RESTART` nên chờ khung tới 60 s (`LINK_WAIT_FRAME_AFTER_OTA_MS`).
- App CH32 nhận 0xA5 hai lần liền: giữ nguồn, bỏ qua mọi byte `ESP_REBOOT_QUIET_MS` = 45 s, đọc lại phao, lặp khung. Pha này mọi lệnh phải tới 2 lần liền; tổng thời hạn `ESP_REBOOT_TIMEOUT_MS` = 90 s tính từ 0xA5 (0xA3 vẫn gia hạn); tối đa `ESP_REBOOT_MAX_PER_WAKE` = 1 lần mỗi lần thức (quá thì vẫn giữ quãng im rồi mới cắt); không tăng bộ đếm wake.
- Ước thời gian eboot (`bootloaders/eboot/eboot.c`, `copy_raw`): ~106 sector 4 KB, mỗi sector xóa (typ ~45 ms, max ~300 ms) + ghi 16 trang (typ ~0,7 ms, max ~3 ms) + giải nén gzip. Typ ~7 s, xấu nhất ~38 s.
- Sender mới gửi mọi lệnh ESP→CH32 2 lần cách 3 ms (`LINK_CMD_REPEAT_GAP_MS`). App cũ nhận ngay lần đầu, lần sau vô hại.

**Rủi ro với app CH32 cũ (chưa biết 0xA5):** app cũ bỏ qua 0xA5, nhận 0xA1/0xA2 chỉ một lần. Lúc ESP reset mềm, ROM và eboot in log 74880 ra GPIO2; app cũ đọc ở 19200 có thể ra 0xA1/0xA2 lẻ và cắt nguồn đúng lúc eboot bắt đầu chép, làm hỏng sender (phải nạp lại USB). Tránh: CH32 lên app mới trước khi có OTA sender, tức nạp sender bằng USB đúng bản release mới nhất để receiver ra OTA_CH32 trước.

