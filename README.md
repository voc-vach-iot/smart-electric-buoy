# Phao điện thông minh — firmware

Hệ thống báo mực nước cho bơm. **Mạch gửi** (ở phao) chạy pin: CH32V003J4M6 ngủ sâu, phao đổi trạng thái thì thức, cấp nguồn cho ESP-01S, ESP-01S gửi trạng thái qua ESP-NOW rồi cả mạch ngủ lại. **Mạch nhận** (ở tủ điện) dùng ESP-01 cắm trên module relay: nhận gói ESP-NOW, đóng cắt relay để điều khiển contactor của bơm, đồng thời báo lên **Blynk**.

## Tính năng

- Mạch gửi chạy pin LiPo, CH32V003 ngủ Standby, chỉ thức khi phao FULL hoặc EMPTY đóng (cạnh lên).
- Lọc dội tiếp điểm phao: trạng thái phải giữ ổn định 50ms mới chốt.
- CH32 chỉ cấp nguồn ESP-01S khi cần gửi (khóa PNP SS8550), ESP báo xong bằng chân ACK thì CH32 ngắt nguồn lại.
- Gửi ESP-NOW có thử lại, quét kênh Wi-Fi khi mất kết nối, nhớ MAC và kênh của mạch nhận trong EEPROM.
- Gói tin có mã khóa, kèm điện áp pin (đọc bằng ADC_VCC của ESP-01S, có bù offset).
- Mạch nhận: bơm bật khi bồn cạn, tắt khi bồn đầy.
- Bơm tay luôn theo hẹn giờ (không chạy vô hạn): nút trên tủ (GPIO2) nhấn ngắn cộng 10 phút, giữ 2 giây tắt; LED xanh (GPIO1/TX) nháy báo đã nhận nút.
- Mất điện rồi có điện lại: tự bơm tiếp phần hẹn giờ còn lại, hoặc bơm tiếp nếu trước đó phao đang báo cạn.
- Blynk + widget HTML (`blynk/pump-widget.html`): xem trạng thái, hẹn giờ 10/30/60 phút, chỉnh cấu hình, xem lịch sử 30 lượt bơm, phiên bản firmware, kiểm tra cập nhật và bộ đếm logs của phao.
- Cấu hình Wi-Fi bằng WiFiManager; có chế độ nạp OTA tạm khi không mang mạch nạp.

## Linh kiện

Danh sách đầy đủ, số lượng và link mua: [docs/BOM.md](docs/BOM.md)

## Nối dây

Mạch gửi (CH32V003J4M6 + ESP-01S + HT7333 + SS8550, trên breadboard mini):

![Mạch gửi](docs/fritzing/sender.png)

Mạch nhận (module relay ESP-01S + ESP-01 + contactor):

![Mạch nhận](docs/fritzing/receiver.png)

Dây link CH32 ↔ ESP-01S sender (link v2, `include/link_protocol.h`):
- CH32 pin1 (PD6) → ESP RX (GPIO3): UART 115200.
- ESP GPIO2 → CH32 pin3 (PA2): UART1 TX của ESP (`Serial1`), 19200. **Đổi dây so với bản cũ: trước nối GPIO0, nay nối GPIO2.**
- ESP TX (GPIO1): chỉ để xem log debug. GPIO0 để trống.

File Fritzing `docs/fritzing/sender.fzz` đã nối PA2 sang GPIO2. Trên ảnh, dây này nằm dưới module ESP nên không thấy.

Bảng nối chi tiết, bảng chân MCU, cách nối bơm vào contactor: **[docs/WIRING.md](docs/WIRING.md)**. File Fritzing nguồn: `docs/fritzing/sender.fzz`, `docs/fritzing/receiver.fzz`.

Phao điện mỗi hãng nối khác nhau. Đo thông mạch trước khi nối, xem ghi chú trong WIRING.md mục 3.

## Biên dịch & nạp

| Env | Dùng cho |
| :-- | :-- |
| `ch32v003_power_manager` (mặc định) | CH32V003J4M6 ở phao, nạp bằng WCH-LinkE (minichlink, chân SWIO) |
| `esp01s_sender_uart` / `esp01s_sender_passthrough` | ESP-01S mạch gửi, nạp qua mạch nạp USB / qua ESP32 cầu nạp |
| `esp01s_receiver_uart` | ESP-01 mạch nhận, nạp qua mạch nạp USB |
| `esp01s_receiver_passthrough` / `esp01s_receiver_ota` | Mạch nhận nạp tạm: lần đầu qua ESP32, các lần sau qua Wi-Fi (OTA) |
| `esp32_passthrough` | ESP32 làm cầu nạp cho ESP-01 |
| `esp32_power_probe` | ESP32 đo áp VCC và chân ACK của ESP-01 trên bo phao |

```sh
pio run -e ch32v003_power_manager -t upload
pio run -e esp01s_sender_uart -t upload
pio run -e esp01s_receiver_uart -t upload
pio run -e esp01s_receiver_ota -t upload      # nạp qua Wi-Fi
```

## Cách hoạt động

Mạch gửi:
1. Phao đổi trạng thái, chân PC1 (FULL) hoặc PC4 (EMPTY) lên cao, CH32 thức.
2. CH32 chờ trạng thái ổn định rồi cấp nguồn cho ESP-01S, lặp gửi khung UART (trạng thái phao + bộ đếm logs) vào RX của ESP.
3. ESP nhận khung, trả 0xA0 qua GPIO2, đo pin, gửi ESP-NOW cho mạch nhận.
4. Nhận được ACK từ mạch nhận, ESP trả 0xA1 (lỗi thì 0xA2). CH32 ngắt nguồn ESP và ngủ lại (quá 10 giây không trả lời thì cưỡng bức ngắt). Gửi trạng thái phao lỗi (0xA2 hoặc không trả lời) thì CH32 không coi là đã gửi: ngủ kèm hẹn giờ rồi gửi lại sau 1, 2, 5, 10, 30 phút, sau đó mỗi 60 phút tới khi được (`SEND_RETRY_MINUTES` trong `user_config.h`); phao đổi trong lúc chờ vẫn đánh thức và gửi ngay.

Mỗi lần app CH32 khởi động (vừa nạp, thay pin, sụt nguồn), nó báo ngay: phao đang cạn/đầy thì gửi trạng thái như thường, còn lại gửi tin chỉ báo (mã 0x05, cờ `MSG_FLAG_REPORT_ONLY`) để receiver cập nhật phiên bản, pin, logs mà không đổi bơm (xem docs/ch32-updater.md).

Mạch nhận: nhận gói, kiểm mã khóa, trả ACK, đóng relay khi bồn cạn, mở khi bồn đầy, rồi cập nhật Blynk. Bơm tay (nút, widget, V0) luôn chạy theo hẹn giờ; phao báo cạn thì hủy hẹn giờ và chuyển sang bơm tự động.

Virtual pin trên Blynk:

| Pin | Kiểu | Nội dung |
| :-- | :-- | :-- |
| V0 | Integer 0–1 | Bơm tắt/bật. App gửi 1 = hẹn giờ mức lớn nhất, 0 = tắt |
| V1 | Double | Áp pin phao (V) |
| V2 | Integer | % pin (theo V6–V7) |
| V3 | String | Dòng nhật ký mới nhất (Event `pump_log` lưu đủ trên Timeline) |
| V4 | Integer 0–120 | Phút hẹn giờ còn lại. Gửi N để bơm N phút, 0 để tắt. Receiver cập nhật mỗi phút |
| V5 | String | Các mức hẹn giờ, vd `10,30,60` (mức lớn nhất là giới hạn) |
| V6 / V7 | Integer | Ngưỡng pin 0% / 100% (mV, 2600–3300) |
| V8 | String | Lịch sử 30 lượt bơm: `DDMM,HHMM bật,HHMM tắt,Nguồn` cách nhau `;` (P phao, H hẹn giờ, N nút, D có điện lại) |

Widget HTML gắn datastream theo đúng thứ tự V0 → V8. Không bật "Sync with latest server value" cho V0, V4: receiver tự đọc lại một lần khi có điện.

## Hạn chế

- **Phao là loại có trễ cơ khí (chốt ở hai mức):** phao chỉ báo khi nước chạm mức cạn và mức đầy. Ở mức nước giữa, phao vẫn giữ trạng thái "đầy" của lần trước, nên mạch không biết bồn đang ở đâu.
  - **Tự bơm, tự tắt chỉ đúng cho một chu kỳ trọn vẹn:** bồn tụt tới mức cạn thì bơm bật, lên tới mức đầy thì bơm tắt.
  - **Bơm tay khi bồn đang lưng chừng thì phao không tự tắt được** (không có cạnh "đầy" mới). Vì vậy bơm tay luôn phải hẹn giờ và tự hết giờ thì tắt. Chọn số phút theo lượng nước cần bơm: đo thực tế từ cạn đến đầy khoảng 66 phút, nên mức tối đa để 60 phút. Hẹn dư có thể tràn bồn.
  - Muốn tự tắt đúng mức ở mọi lúc cần thêm cảm biến mực nước liên tục hoặc thêm phao, chưa làm vì hệ đã lắp và không muốn đưa điện vào nước.
- **Mất điện:** receiver nhớ trạng thái qua Blynk (V0, V4). Mất mạng lúc có điện lại thì bơm để tắt cho an toàn. Thời gian mất điện không được bù vào hẹn giờ ngoài phần phút còn lại đã ghi lên V4 (sai lệch tối đa 1 phút).
- **Có thể báo bơm 2 lần cách nhau khoảng 1 phút:** sender chỉ chờ ACK khoảng 100 ms trên kênh đã lưu, còn receiver chỉ trả ACK khi `loop()` rảnh. Receiver bận lâu hơn mức đó (đang ghi Blynk, mạng chậm, kiểm cập nhật) thì vẫn nhận gói và bật/tắt bơm, nhưng ACK tới khi sender đã thôi chờ. Sender báo lỗi, CH32 gửi lại theo lịch (mốc đầu 1 phút), receiver xử lý thêm lần nữa và báo thêm một thông báo Blynk. Bơm vẫn theo đúng phao, chỉ thừa thông báo (riêng khi vừa tắt bơm tay trong khoảng đó thì lần gửi lại bật lại bơm), ESP bật thêm một lần và `fail` trên V9 tăng 1. Đã cân nhắc trả ACK ngay trong callback nhận (chưa chắc an toàn trên ESP8266) và cho sender nghe thêm vài giây; chưa làm.
- **Gói Blynk free:** không lưu dữ liệu thô nên lịch sử tự ghi vào V8 (30 lượt). Lượt bơm bắt đầu khi receiver chưa có giờ (vài giây đầu sau khi bật nguồn) không được ghi.
- **Chân TX dùng làm LED** nên receiver không in log ra cổng Serial.

## Chạy thực tế

[![Bật/tắt bằng phao: kéo phao xuống thì bơm bật, thả phao lên thì bơm tắt (bấm để xem video)](docs/media/bat-tat-bang-phao.jpg)](docs/media/bat-tat-bang-phao.mp4)

[![Bật/tắt bằng nút trên Blynk (bấm để xem video)](docs/media/bat-tat-bang-blynk.jpg)](docs/media/bat-tat-bang-blynk.mp4)

## Tiêu thụ điện (mạch gửi)

Đo bằng [current-bench](https://github.com/voc-vach-iot/current-bench), đã trừ dòng nền của máy đo. Dòng ngủ đo ở dải 33Ω cho chính xác; lúc gửi phải khóa dải 0.1Ω (dải 33Ω sụt áp lớn, tự đổi dải thì ngắt nguồn thoáng qua, ESP-01S không khởi động được), ở dải này dòng ngủ đọc lệch lên ~61 µA.

| | Dòng |
|---|---|
| Ngủ (trở phao 100k) | ~44 µA (dao động 42–48 µA khi có 2 tụ 1000µF ở đầu vào và đầu ra HT7333) |
| Mỗi lần gửi | đỉnh ~100 mA, kéo dài 0,4–0,7 s (~0,0075 mAh) |

![Dòng ngủ ~44µA, dải 33Ω](docs/media/dong-ngu-33r.jpg)

[![Kéo phao: mạch gửi thức, dòng vọt lên rồi về ngủ, dải 0.1Ω (bấm để xem video)](docs/media/keo-phao-gui.jpg)](docs/media/keo-phao-gui.mp4)

Ảnh trên là khung hình đỉnh 106 mA lúc ESP-01S gửi.

Pin 1000mAh, bơm bật/tắt 2 lần/ngày: ~1,07 mAh/ngày, dùng được khoảng 2,5 năm (chưa tính pin tự xả).

Trong 44 µA lúc ngủ, khoảng 33 µA đi qua trở kéo xuống 100k của phao đang đóng. Muốn giảm thêm có thể đổi trở lớn hơn (ví dụ 470k, dòng ngủ còn ~18 µA), nhưng trở lớn dễ bắt nhiễu theo dây phao làm CH32 thức nhầm: nên thêm tụ 100nF từ chân phao xuống GND sát CH32 và theo dõi vài ngày. Mạch hiện tại vẫn dùng 100k.

Hai điểm trong firmware CH32 để giữ dòng ngủ thấp:
- Các pad không đưa ra chân của J4M6 được đặt ANALOG (để thả nổi tốn thêm hàng trăm µA).
- Thư viện đặt chân wake thành INPUT_PULLDOWN; trước khi ngủ, chân phao đang HIGH được trả về INPUT, nếu không ~75 µA chảy qua trở kéo xuống nội.

## Cấu hình

- `include/secrets.h` (không có trên repo): chép `include/secrets.example.h` thành `secrets.h` rồi điền `SECRET_KEY` (mã chung giữa mạch gửi và mạch nhận), thông tin Blynk, SSID, mật khẩu Wi-Fi và OTA.
- `secrets.ini` (không có trên repo): chép `secrets.example.ini` thành `secrets.ini`, điền mật khẩu OTA trùng với `OTA_PASSWORD`.
- `include/config.h`: kênh Wi-Fi, ngưỡng pin, thời gian thử lại.
- `include/user_config.h`: chân và thời gian lọc phao của CH32.
- `base_config.ini`: tốc độ nạp, host OTA (`upload_port`, trùng `OTA_HOSTNAME`).
- Mạch nhận lần đầu: kết nối vào Wi-Fi do WiFiManager phát ra để nhập SSID, mật khẩu nhà, token Blynk, Template ID và Template Name (hai ô sau mặc định là mẫu của dự án, lưu EEPROM; EEPROM cũ không có thì dùng mặc định).

## Chân ảo Blynk (V0-V11)

| Chân | Kiểu | Hướng | Ý nghĩa |
|---|---|---|---|
| V0 | Integer 0/1 | hai chiều | Bật/tắt bơm tay; receiver đẩy lại trạng thái bơm |
| V1 | Double | thiết bị -> app | Điện áp pin phao (V) |
| V2 | Integer | thiết bị -> app | Phần trăm pin phao |
| V3 | String | thiết bị -> app | Nhật ký sự kiện (terminal) |
| V4 | Integer | hai chiều | Hẹn giờ bơm (phút); app ghi để bắt đầu, receiver đẩy số phút còn lại |
| V5 | String | app -> thiết bị | Danh sách phút hẹn giờ cài sẵn, vd `10,30,60` (số lớn nhất là mức tối đa) |
| V6 | Integer | app -> thiết bị | mV ứng với 0% pin (2600-3300, nhỏ hơn V7) |
| V7 | Integer | app -> thiết bị | mV ứng với 100% pin (2600-3300, lớn hơn V6) |
| V8 | String | thiết bị -> app | Lịch sử các lượt bơm (tối đa 30); chỉ đọc lại một lần sau khi có điện |
| V9 | String | thiết bị -> app | Bộ đếm log của phao: `wake=N,noack=N,fail=N,float=N,last=can\|day\|logs\|boot\|?` |
| V10 | String | thiết bị -> app | Phiên bản firmware 3 phần, dạng `Receiver v3 | Sender v3 | CH32 v2 (*v3)` (`?` khi chưa biết, vd CH32 chạy firmware cũ chưa báo phiên bản). `(*vN)`: release có vN, chưa ra lệnh (VCC thấp, đang cooldown, hoặc chưa có tin phao); `(⬆vN)`: đã ra lệnh OTA (hoặc receiver đang tự cập nhật), chờ tin phao kế tiếp. Lên bản xong thì dấu mất và V3 ghi "✅ ... đã lên vN". Receiver khôi phục số sender, CH32 từ giá trị cũ trên server sau khi mất điện |
| V11 | Integer 0/1 | app -> thiết bị | Nút "Kiểm tra cập nhật" (nhấn = 1, receiver tự đặt về 0) |

Tên datastream gợi ý cho các chân mới: V9 `buoy_logs` (String), V10 `fw_versions` (String), V11 `ota_check` (Integer, 0..1, mặc định 0).

Tự dựng template Blynk: tạo template, thêm datastream theo bảng trên (đúng số chân và kiểu dữ liệu), gắn widget tùy ý, tạo thiết bị rồi lấy Template ID, Template Name, Auth Token. Ở portal WiFiManager của receiver nhập 3 giá trị này cùng Wi-Fi nhà. Đổi template sau này: mở lại portal (xóa Wi-Fi đã lưu hoặc để mất token) và nhập lại.

## Xem logs tại chỗ (không cần Blynk)

1. Nối tắt cả 2 chân phao (FULL và EMPTY cùng đóng) khoảng 2–3 s rồi thả. Ngắn hơn 2 s bị bỏ qua; giữ từ 10 s trở lên bị tính là lỗi phao (không bật Wi-Fi).
2. Trên điện thoại, kết nối Wi-Fi `Phao-Logs-XXXX` (XXXX = 4 ký tự cuối MAC của sender, không mật khẩu).
3. Mở `http://192.168.4.1` (thường điện thoại tự mở). Trang hiện bộ đếm wake/noack/fail/lỗi phao, lý do thức gần nhất, VCC, phiên bản sender / CH32, thời gian còn lại; `/json` trả cùng dữ liệu dạng JSON.
4. Wi-Fi tự tắt sau 3 phút, hoặc bấm "Thoát". Chế độ này không bật/tắt bơm và không gửi gì cho receiver.

## Nâng cấp từ bản cũ

- Receiver và sender nạp trước hay sau đều được.
- Giữa hai lần nạp, phao không điều khiển được bơm (bơm tay từ Blynk vẫn chạy).
- Nên OTA receiver trước, rồi nạp sender bằng USB ngay sau.

## OTA qua GitHub Releases

Receiver tự kiểm tra `version.json` khoảng 10 s sau khi khởi động và nối Blynk, sau đó mỗi 6 giờ (hoặc nhấn nút Blynk V11) và tự nạp `receiver.bin.gz` nếu số `receiver` lớn hơn `FW_VERSION_RECEIVER`. Phiên bản hiện tại hiển thị ở V10 (phần `Receiver`).

Phát hành: tăng số trong `include/fw_version.h`, commit, gắn tag `v*` rồi đẩy tag lên GitHub. Workflow `.github/workflows/release.yml` build và đăng `receiver.bin`, `sender.bin` (nạp tay), `receiver.bin.gz`, `sender.bin.gz` (bản `gzip -9` cho OTA: tải nhanh hơn ~28%, core ESP8266 tự giải nén khi khởi động lại), `ch32.bin` (ảnh app CH32, không nén), `ch32_full.bin` (nạp SWIO lần đầu), `version.json`. Bản ESP cũ (v1) vẫn tải `.bin` thường nên giữ cả hai.

Bản release (build với `-D RELEASE_BUILD`) KHÔNG chứa bí mật nào, nên không cần tạo Actions secrets. Wi-Fi, token Blynk và mã chung `SECRET_KEY` do người dùng nhập ở portal WiFiManager rồi lưu trong flash (EEPROM), nên OTA không làm mất.

Nhập token Blynk (receiver):
1. Lần đầu (hoặc khi chưa có token), mạch tự phát Wi-Fi `Voc-Vach-IoT-Phao-xxxx`. Kết nối vào, mở trang cấu hình.
2. Chọn Wi-Fi nhà, nhập `Blynk token` và `Ma chung SECRET_KEY` (cùng số với mạch gửi, vd `0x1234ABCD`), bấm Save.
3. Build local (không `RELEASE_BUILD`) thì token lấy mặc định từ `secrets.h` và tự lưu ở lần nạp đầu, không phải nhập tay. Muốn đổi token trên mạch đã nối Wi-Fi được: nạp lại local hoặc xóa cấu hình Wi-Fi để portal mở lại.
4. Mạch gửi: nạp build local một lần (nó ghi `SECRET_KEY` vào EEPROM), các bản `sender.bin` release dùng lại giá trị này.

`secrets.ini` chỉ cần cho env nạp OTA cục bộ; CI chép `secrets.example.ini` (giá trị mẫu) và bước kiểm tra sau build đảm bảo `.bin` không chứa chuỗi mẫu.

### OTA sender

> **Lần đầu lên bản có sửa lỗi OTA (0xA5) phải nạp sender bằng USB.** Bản cũ trên mạch báo 0xA1 sau OTA, CH32 cắt nguồn làm mất lệnh chép ảnh của eboot, nên OTA không bao giờ được áp dụng (receiver ra lệnh lại mỗi giờ). Nạp bản release mới nhất để receiver không ra lệnh OTA sender khi CH32 còn app cũ (xem docs/ch32-updater.md, mục rủi ro).

Mỗi lần báo trạng thái, sender gửi kèm `FW_VERSION_SENDER` và VCC đo thô. Nếu `version.json` có bản sender mới hơn và VCC >= `OTA_MIN_VCC_MV` (config.h), receiver trả DATA_ACK kèm lệnh OTA, SSID, mật khẩu và kênh Wi-Fi hiện tại, rồi ghi V3. Sender nối Wi-Fi đó, tải `sender.bin.gz` từ release, trong lúc đó gửi 0xA3 mỗi 20 s để CH32 giữ nguồn; xong gửi 0xA5 rồi tự reset mềm (`ESP.restart()`), lỗi thì 0xA2. Lệnh chép ảnh của eboot (bootloader của core) nằm trong RTC memory, mất nếu cắt nguồn, nên CH32 giữ nguồn: nhận 0xA5 thì bỏ qua mọi byte 45 s (`ESP_REBOOT_QUIET_MS`, đủ cho eboot chép + giải nén cả trường hợp flash chậm), đọc lại phao rồi lặp khung như thường. Bản mới chạy ngay trong cùng lần thức, gửi trạng thái kèm phiên bản mới. Receiver chỉ ra lệnh lại sau tối thiểu 1 giờ. Phiên bản sender hiển thị ở V10 (phần `Sender`).

### OTA CH32 (qua sender)

CH32 cần có updater (nạp `ch32_full.bin` bằng SWIO một lần, xem [docs/ch32-updater.md](docs/ch32-updater.md)). App CH32 gửi kèm phiên bản (`FW_VERSION_CH32`) trong khung UART, sender chuyển lên receiver, V10 hiển thị (phần `CH32`).

- Sender đã mới nhất mà CH32 cũ hơn số `ch32` trong `version.json`, VCC >= `OTA_MIN_VCC_MV`: receiver ra lệnh nạp CH32 (ghi V3, cũng chờ tối thiểu 1 giờ giữa 2 lệnh, tính riêng với sender). Cần cập nhật cả hai thì sender trước, rồi CH32 ngay trong cùng lần thức (sau khi sender tự khởi động lại; cooldown hai loại tính riêng).
- Sender nối Wi-Fi, tải `ch32.bin` vào flash của ESP (0xF7000–0xFAFFF), kiểm kích thước, đầu ảnh `APPH`, phiên bản, CRC32, rồi tắt Wi-Fi. Sau đó báo CH32 chuyển sang updater và nạp từng trang 64 B (mỗi trang chờ ACK). Xong CH32 tự reset, tắt ESP; app mới chạy ngay. Nạp mất khoảng 6 s cho ảnh 8 KB (130 trang), cộng thời gian tải.
- **Chế độ cứu**: nếu mất điện giữa lúc nạp (hoặc app CH32 hỏng), lần cấp nguồn sau updater tự bật ESP và báo "cần firmware". Sender nạp lại ảnh đã lưu trong flash ESP (không cần Wi-Fi); không có ảnh thì xin receiver lệnh tải (gói có cờ cứu, không đổi trạng thái bơm, V3 ghi `🛟 CH32 cần firmware`), tải rồi nạp. Không được thì updater ngủ ~30 phút rồi thử lại.
- Sender v4 báo tiến trình qua gói ESP-NOW `OTA_REPORT`, receiver ghi V3: "📥 Sender đã tải ch32.bin vN (B byte), bắt đầu nạp CH32", "📥 Sender đã tải bản vX, đang khởi động lại", các lỗi ❌ (tải, không vào updater, nạp), "🛟 Chế độ cứu: sender nạp lại CH32 vN từ ảnh đã lưu". Nạp xong không báo được (updater cắt nguồn ESP ngay), thấy qua "✅ CH32 đã lên vN". Radio tắt hẳn khi nạp trang vì làm sụt VCC ESP. Chi tiết: [docs/ch32-updater.md](docs/ch32-updater.md).
- CH32 chạy firmware cũ (chưa có updater) vẫn điều khiển bơm bình thường với sender mới, V10 hiện `CH32 ?`, không được ra lệnh OTA.

Rủi ro đã chấp nhận: SSID và mật khẩu Wi-Fi gửi dạng plaintext qua ESP-NOW unicast, chỉ khi có update. Ai bắt được gói ở thời điểm đó đọc được mật khẩu.
