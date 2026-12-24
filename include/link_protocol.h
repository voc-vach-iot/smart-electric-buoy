/**
 * @file link_protocol.h
 * @brief Giao thức UART 1 byte giữa CH32V003 (C) và ESP-01 sender (C++). Header dùng chung, chỉ có #define + inline.
 *
 * Dây (link v2: ESP->CH32 chuyển từ GPIO0 sang GPIO2):
 *   CH32 pin1 (PD6, USART1 TX remap-2) -> ESP RX (GPIO3), 115200 8N1, phần cứng.
 *   ESP GPIO2 (UART1 TX phần cứng, Serial1) -> CH32 pin3 (PA2), 19200 8N1, CH32 nhận bit-bang (app và updater).
 *   ESP TX (GPIO1) chỉ để debug; GPIO0 không dùng.
 * GPIO2 là chân strapping, phải HIGH lúc ESP boot: CH32 để PA2 INPUT_PULLUP trước khi cấp nguồn ESP, LOW khi ESP tắt.
 * ROM ESP8266 in log boot (74880 baud) ra cả GPIO2 trong vài chục ms đầu; sau đó core để GPIO2 INPUT tới khi
 * sender gọi Serial1.begin. CH32 bỏ qua PA2 trong ESP_BOOT_IGNORE_MS. Log crash (postmortem) cũng ra UART1 nhưng là
 * ASCII (< 0x80). ESP reset giữa phiên thì log ROM có thể đọc thành byte bất kỳ: 0xA4 phải nhận 2 lần liền mới vào updater.
 *
 * Trình tự (CH32 lặp khung vì ESP cần ~100-300 ms boot rồi mới mở Serial; lặp thì không cần đồng bộ giờ):
 *   CH32 cấp nguồn ESP, đợi ESP_BOOT_IGNORE_MS rồi cứ ~5 ms gửi 1 khung [phao][0x04][log...][xor]
 *   ESP nhận được 1 khung hợp lệ -> trả 0xA0 (đã nhận) -> CH32 ngừng lặp
 *   ESP gửi ESP-NOW xong -> trả 0xA1 (hoặc 0xA2 nếu lỗi) -> CH32 cắt nguồn
 *
 * Chế độ logs (người dùng nối tắt 2 chân phao LOGS_HOLD_MIN_MS..FLOAT_ERR_HOLD_MS rồi thả):
 *   CH32 gửi khung [0x03][0x04][log...][xor] (lý do thức trong khung là của lần trước)
 *   ESP trả 0xA0, không gửi ESP-NOW, phát softAP Phao-Logs-XXXX (trang 192.168.4.1), gửi 0xA3 định kỳ để giữ nguồn
 *   Hết LOGS_AP_DURATION_MS hoặc bấm Thoát -> ESP tắt AP, trả 0xA1 -> CH32 cắt nguồn, ghi lý do thức = 0x03
 *
 * Khởi động: mỗi lần app CH32 khởi động (sau nạp, thay pin, sụt nguồn) gửi 1 lần. Phao đang cạn/đầy thì gửi khung
 *   trạng thái như thường (có thể đã lỡ lần phao đổi lúc nạp); còn lại gửi tin chỉ báo [0x05][0x04][log...][xor]
 *   như tin trạng thái phao (vẫn nhận 0xA3/0xA4/0xA5). Sender gửi ESP-NOW kèm MSG_FLAG_REPORT_ONLY: receiver cập nhật
 *   phiên bản/pin/logs, không đổi bơm. Lý do thức trong khung là 0x05.
 *
 * Cập nhật CH32 (bước 7b, docs/ch32-updater.md). Byte cuối của log là phiên bản app CH32 (FW_VERSION_CH32, đọc từ
 * đầu ảnh app), receiver so với "ch32" trong version.json:
 *   Receiver ra lệnh (ota_message.ota = 2) -> ESP giữ nguồn bằng 0xA3, tải ch32.bin vào flash ESP, kiểm xong mới tắt Wi-Fi
 *   ESP gửi 0xA4 hai lần liền -> app kiểm magic "BOOT" của updater, tắt ngắt, nhảy CH32_BOOT_UPDATE_ENTRY (ESP vẫn được cấp nguồn)
 *   Từ đây là giao thức khung của updater (ch32_boot_protocol.h: PING/START/PAGE/END). Xong updater tự tắt ESP, reset
 *   App cũ (chưa có updater) không biết 0xA4: bỏ qua, ESP không thấy READY thì trả 0xA2 như lỗi gửi
 *
 * OTA sender (link v2): eboot của core chép ảnh mới theo lệnh lưu trong RTC memory, MẤT khi cắt nguồn. Vì vậy:
 *   ESP OTA xong -> gửi 0xA5 (2 lần) -> ESP.restart() (reset mềm, RTC còn) -> eboot chép + giải nén ảnh -> bản mới chạy
 *   CH32 nhận 0xA5 hai lần liền -> GIỮ NGUỒN, bỏ qua mọi byte trong ESP_REBOOT_QUIET_MS, đọc lại phao, lặp khung như thường.
 *   Pha này mọi lệnh phải tới 2 lần liền; tổng thời hạn ESP_REBOOT_TIMEOUT_MS. Tối đa ESP_REBOOT_MAX_PER_WAKE lần mỗi lần thức.
 *   Bản mới thấy lý do reset là REASON_SOFT_RESTART nên chờ khung lâu hơn (LINK_WAIT_FRAME_AFTER_OTA_MS) cho qua quãng im.
 *   App CH32 cũ không biết 0xA5: bỏ qua, ESP vẫn tự reset và áp dụng bản mới, chờ khung không có thì trả 0xA2.
 * Lệnh ESP->CH32 nào sender mới cũng gửi 2 lần (cách LINK_CMD_REPEAT_GAP_MS); app cũ nhận lần đầu, lần sau vô hại.
 * Chế độ cứu: ESP khởi động mà nhận READY (SOF 0xA5) thay cho khung trên -> nạp ảnh đã lưu hoặc xin receiver lệnh tải.
 */
#ifndef LINK_PROTOCOL_H
#define LINK_PROTOCOL_H

#define LINK_BAUD_CH32_TO_ESP 115200UL // Chuẩn xác (sai số 0.08% với USART 48 MHz), ESP đọc bằng UART phần cứng
#define LINK_BAUD_ESP_TO_CH32 19200UL  // CH32 nhận bit-bang (updater cố định tốc độ này): đủ chậm để bit-bang ổn, đủ nhanh (~0.5 ms/byte)

// CH32 -> ESP
#define LINK_CH_FLOAT_EMPTY 0x01 // Phao cạn -> bật bơm
#define LINK_CH_FLOAT_FULL  0x02 // Phao đầy -> tắt bơm
#define LINK_CH_MODE_LOGS   0x03 // Chế độ logs: ESP phát softAP xem bộ đếm, không điều khiển bơm
#define LINK_CH_LOGS        0x04 // Theo sau byte trạng thái: bộ đếm logs
#define LINK_CH_BOOT_REPORT 0x05 // App CH32 vừa khởi động: chỉ báo phiên bản/VCC/logs, không điều khiển bơm

// ESP -> CH32
#define LINK_ESP_GOT        0xA0 // Đã nhận khung hợp lệ, CH32 ngừng lặp
#define LINK_ESP_DONE       0xA1 // Xong, cắt nguồn
#define LINK_ESP_SEND_FAIL  0xA2 // Gửi ESP-NOW lỗi, cắt nguồn, CH32 tăng bộ đếm lỗi
#define LINK_ESP_OTA_HOLD   0xA3 // Đang OTA/chế độ logs, giữ nguồn thêm (CH32 gia hạn timeout)
#define LINK_ESP_CH32_UPDATE 0xA4 // Chuyển sang updater để nạp app mới (giữ nguồn ESP). Khác SOF 0x5A (ESP->CH32) của updater
#define LINK_ESP_REBOOT     0xA5 // Sender OTA xong, tự reset mềm: CH32 giữ nguồn, im ESP_REBOOT_QUIET_MS rồi lặp khung lại.
                                 // Trùng giá trị SOF CH32->ESP của updater nhưng khác chiều nên không lẫn
#define LINK_CMD_REPEAT_GAP_MS 3 // Sender gửi mọi lệnh ESP->CH32 2 lần cách chừng này (CH32 cần 2 lần liền cho 0xA4/0xA5/sau 0xA5)

// Khung: [trạng thái][LINK_CH_LOGS][wake lo,hi][noack lo,hi][fail lo,hi][float lo,hi][lý do thức][phiên bản CH32][xor các byte trước]
#define LINK_LOG_LEN        10
#define LINK_FRAME_LEN      (2 + LINK_LOG_LEN + 1)
// App CH32 cũ (trước bước 7b) gửi khung thiếu byte phiên bản; sender vẫn nhận để còn điều khiển bơm (phiên bản = 0, không rõ)
#define LINK_FRAME_LEN_V1   (LINK_FRAME_LEN - 1)

static inline unsigned char link_xor(const unsigned char* p, unsigned char n)
{
    unsigned char x = 0;
    while (n--) x ^= *p++;
    return x;
}

#endif // LINK_PROTOCOL_H
