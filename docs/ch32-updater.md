# Updater (bootloader) CH32V003

Updater nằm ở đầu flash CH32V003J4M6. Khi khởi động nó kiểm app rồi chạy app. Khi app gọi (hoặc app hỏng), nó nhận firmware mới từ ESP-01 sender qua đúng 2 dây link đang dùng.
Không dùng vùng BOOT hệ thống của chip, vì phải reset mới vào được vùng đó, mà reset làm chân nguồn ESP (pin6) thả nổi giữa lúc cập nhật.

Định nghĩa dùng chung (C/C++): [`include/ch32_boot_protocol.h`](../include/ch32_boot_protocol.h). Mã nguồn: [`src/ch32v003_updater/updater.c`](../src/ch32v003_updater/updater.c).

## Bố cục flash (16 KB, trang 64 B)

| Vùng | Địa chỉ | Kích thước | Ghi chú |
|---|---|---|---|
| Updater | 0x0000–0x07FF | 2048 B (đang dùng 1948 B) | Chỉ nạp qua SWIO; updater không bao giờ ghi vùng này |
| App | 0x0800–0x3FBF | 14272 B = 223 trang (app hiện tại 5036 B) | `ch32.bin` trên release là ảnh vùng này |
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
      clock HSI 24 MHz, bật ESP, chờ 200 ms (GPIO0 nhấp nháy lúc ESP boot)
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
- ESP GPIO0 → CH32 PA2 (pin3), 19200 8N1. Updater nhận bằng bit-bang.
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
- **Chip mới / chip đang chạy firmware cũ (app ở 0x0000):** `minichlink -w .pio/build/ch32v003_power_manager/ch32_full.bin flash -b`. Hoặc tải `ch32_full.bin` trên release về rồi chạy cùng lệnh.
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
6. **Chế độ cứu với sender cũ** (chưa hiểu READY): ESP bật khoảng 20 s mỗi 30 phút. Trung bình khoảng 0.8 mA (ESP ~70 mA). Pin chịu được vài ngày tới vài tuần, đủ thời gian nạp lại bằng SWIO.
7. **Updater còn trống 100 B.** Thêm tính năng (ví dụ kiểm phiên bản tối thiểu) thì phải lên 3 KB. Khi đó app phải dời tới 0x0C00 (vẫn là bội 1 KB), đổi `ld/ch32v003_app.ld`, `CH32_UPDATER_SIZE`, `CH32_APP_ENTRY`, và tất cả chip phải nạp lại bằng SWIO.

## Việc của bước 7b

1. **App (`src/ch32v003/main.c`, `link_protocol.h`)**: thêm lệnh ESP→CH32 (ví dụ 0xA4 "cập nhật CH32"). App nhận lệnh này khi ESP đang bật thì:
   - kiểm `*(uint32_t*)CH32_BOOT_MAGIC_ADDR == CH32_BOOT_UPDATER_MAGIC`;
   - tắt ngắt (`__disable_irq()`), không tắt nguồn ESP;
   - nhảy `((void(*)(void))CH32_BOOT_UPDATE_ENTRY)()`.
   
   Nên để app kiểm magic trước, vì chip nạp firmware cũ không có updater.
2. **Sender (`src/esp-01/sender.cpp`)**:
   - Khi receiver báo có bản CH32 mới: tải `ch32.bin` từ GitHub release về flash (LittleFS hoặc vùng flash riêng; env hiện không có FS, cần chọn chỗ lưu).
   - Kiểm kích thước ≤ 14272 và magic APPH ở 0xC0. Tính CRC32 bằng `ch32_crc32_update`.
   - Xong mới tắt WiFi (đỡ nhiễu và đỡ sụt áp), gửi lệnh cho app, chờ READY reason=0, rồi PING → START → PAGE 0..N-1 (trang cuối đệm 0xFF) → END.
   - Nhận được READY reason=1 lúc khởi động (chế độ cứu) thì làm như trên; không có ảnh thì tải trước, trong lúc tải gửi PING ≤ 10 s một lần. Không tải được thì gửi EXIT.
   - Giữ nguồn: trong phiên updater, CH32 không cắt nguồn ESP cho tới khi xong hoặc hết giờ, nên không cần 0xA3.
3. **Receiver**: đọc `ch32` trong `version.json` (CI đã có từ `FW_VERSION_CH32`), so với phiên bản CH32 mà sender báo lên (app gửi `FW_VERSION_CH32` trong khung logs, hoặc sender lấy từ READY), rồi ra lệnh cho sender.
4. **Kiểm cuối 7b**: mất điện giữa chừng (rút pin lúc đang PAGE) → lần cấp nguồn sau phải vào chế độ cứu và nạp lại được.
