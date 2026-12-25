#ifndef CONFIG_H
#define CONFIG_H

#include <Arduino.h>

// #define DEBUG_MODE 

#define WIFI_CHANNEL 6
// Nơi đăng release (receiver.bin(.gz), sender.bin(.gz), ch32.bin, version.json). OTA ESP tải bản .gz (core tự giải nén khi khởi động)
#define UPDATE_BASE_URL "https://github.com/voc-vach-iot/smart-electric-buoy/releases/latest/download/"
#include "link_protocol.h"
#include "fw_version.h"
#ifdef RELEASE_BUILD
// Bản release công khai: KHÔNG include secrets.h. Mã chung SECRET_KEY là biến chạy, nạp từ EEPROM
// (receiver: nhập ở portal WiFiManager; sender: bản build local ghi sẵn vào EEPROM, OTA không xóa EEPROM)
#include <stdint.h>
// Template ID/tên của Blynk chỉ là định danh mẫu (vô dụng nếu thiếu token), giá trị mặc định (receiver cho đổi ở portal, lưu EEPROM)
#define BLYNK_TEMPLATE_ID "TMPL6QbOGoFWt"
#define BLYNK_TEMPLATE_NAME "Bơm điện thông minh"
extern uint32_t g_secretKey;
#define SECRET_KEY g_secretKey
#else
#include "secrets.h" // SECRET_KEY, WIFI_SSID, WIFI_PASS, OTA_*, BLYNK_* (chép từ secrets.example.h)
#endif
#define RTC_ADDR 64

enum MessageType
{
    DISCOVERY_REQ,
    DISCOVERY_ACK,
    DATA_SEND, // Sender gửi trạng thái phao
    DATA_ACK, // Receiver báo: "Đã nhận và thực thi"
    OTA_REPORT // Sender báo tiến trình OTA (OTA_RPT_*). Cuối enum để receiver cũ bỏ qua. Không ACK
};

enum BuoyStatus
{
    PUMP_OFF,
    PUMP_ON
};

typedef struct struct_message
{
    uint32_t key;
    uint8_t msg_type;
    uint8_t status;
    uint16_t battery_voltage; // Giá trị pin tính theo mV
    // Bộ đếm logs từ CH32 (sender điền, receiver đẩy lên Blynk V9). Sender và receiver phải build cùng định nghĩa này
    uint8_t log_valid;        // 1 nếu 4 bộ đếm dưới có giá trị
    uint8_t log_last;         // Lý do thức gần nhất: LINK_CH_FLOAT_EMPTY/FULL/MODE_LOGS
    uint16_t log_wake;        // Số lần thức
    uint16_t log_noack;       // Số lần ESP không trả lời CH32
    uint16_t log_fail;        // Số lần ESP báo lỗi gửi
    uint16_t log_float;       // Số lần cả 2 phao cùng đóng >= 10 s (lỗi phao)
    // OTA sender: sender báo phiên bản + VCC chưa bị giới hạn (battery_voltage đã kẹp tối đa BATTERY_MAX)
    uint16_t fw_version;      // FW_VERSION_SENDER
    uint16_t vcc_mv;          // VCC đo thô (mV)
    // Bước 7b. Nằm trong 2 byte đệm cuối struct cũ (vẫn 24 B), nên sender cũ (gửi 0 ở đây) vẫn nói chuyện được với receiver mới
    uint8_t ch32_ver;         // Phiên bản app CH32 (khung UART hoặc READY của updater), 0 = không rõ (CH32 cũ)
    uint8_t flags;            // MSG_FLAG_*
} struct_message;

// Chế độ cứu: updater CH32 báo app hỏng. Gói này không điều khiển bơm; receiver trả ota = OTA_CH32 nếu VCC đủ
#define MSG_FLAG_CH32_RESCUE 0x01
// Tin khởi động của app CH32 (LINK_CH_BOOT_REPORT): chỉ báo phiên bản/VCC/logs, receiver bỏ qua status, không đổi bơm
#define MSG_FLAG_REPORT_ONLY 0x02

// DATA_ACK có kèm lệnh OTA (dùng thay struct_message khi có bản sender mới). Hai trường đầu giống struct_message.
// RỦI RO: SSID/mật khẩu Wi-Fi gửi PLAINTEXT qua ESP-NOW unicast, ai nghe được gói này (rất gần, đúng lúc có update)
// đọc được mật khẩu. Chấp nhận vì chỉ gửi khi có update và OTA_RESEND_COOLDOWN_MS giới hạn tần suất.
typedef struct ota_message
{
    uint32_t key;
    uint8_t msg_type;   // DATA_ACK
    uint8_t ota;        // OTA_SENDER / OTA_CH32
    uint8_t channel;    // Kênh router
    char ssid[33];
    char pass[65];
    uint8_t ch32_ver;   // OTA_CH32: phiên bản ch32.bin trên release (sender kiểm đầu ảnh), 0 = không kiểm. Nằm trong byte đệm cũ
} ota_message;

// Gói OTA_REPORT dùng lại struct_message (24 B), sender gửi unicast tới receiver, không chờ ACK:
//   status     = mã giai đoạn OTA_RPT_*
//   fw_version = FW_VERSION_SENDER, vcc_mv = VCC (mV), battery_voltage như gói thường
//   ch32_ver   = phiên bản ảnh ch32.bin liên quan (0 = không có)
//   log_wake   = chi tiết u16 (xem từng mã); các trường log khác = 0
#define OTA_RPT_SENDER_DL_OK      1 // Đã tải + ghi xong bản sender, sắp khởi động lại
#define OTA_RPT_SENDER_DL_FAIL    2 // Tải/ghi bản sender lỗi. Chi tiết: mã lỗi ESPhttpUpdate (getLastError, số âm ép u16) hoặc 0 = không nối được Wi-Fi
#define OTA_RPT_CH32_DL_OK        3 // Đã tải + kiểm xong ch32.bin, BẮT ĐẦU nạp CH32. Chi tiết: kích thước ảnh (byte)
#define OTA_RPT_CH32_DL_FAIL      4 // Nối Wi-Fi hoặc tải ch32.bin lỗi
#define OTA_RPT_CH32_NO_UPDATER   5 // CH32 không vào updater
#define OTA_RPT_CH32_FLASH_FAIL   6 // Nạp lỗi. Chi tiết: mã NAK gần nhất của updater (CH32_BOOT_ERR_*), 0 = hết giờ/không trả lời
#define OTA_RPT_RESCUE_FROM_STORE 7 // Chế độ cứu: bắt đầu nạp lại từ ảnh đã lưu trong flash ESP. Chi tiết: kích thước ảnh (byte)
// Không có CH32_FLASH_OK: END được ACK là updater cắt nguồn ESP ngay, không kịp gửi. Thành công thấy qua tin khởi động của app CH32

#define OTA_SENDER 1 // Tải sender.bin.gz rồi tự cập nhật
#define OTA_CH32   2 // Tải ch32.bin vào flash ESP rồi nạp CH32 qua updater (docs/ch32-updater.md)

// Thêm trường mới vào đệm cuối để không đổi kích thước: sender/receiver khác đời vẫn nhận gói của nhau
static_assert(sizeof(struct_message) == 24, "struct_message đổi kích thước: sender/receiver cũ sẽ bỏ gói");
static_assert(sizeof(ota_message) == 108, "ota_message đổi kích thước: sender cũ sẽ bỏ lệnh OTA");

#define OTA_MIN_VCC_MV         3200 // Chỉ OTA khi VCC sender >= mức này (theo yêu cầu; lưu ý VCC sau HT7333 thường chỉ ~3300)
#define OTA_RESEND_COOLDOWN_MS (60UL * 60 * 1000) // Receiver không ra lệnh OTA lại trong khoảng này (tránh vòng lặp khi OTA lỗi). Sender và CH32 tính riêng

#define BATTERY_MAX      3300 // Điện áp sau ổn áp (hoặc pin đã vơi)
#define BATTERY_WARNING  2800 // Mức nên báo về điện thoại để đi sạc
#define BATTERY_CRITICAL 2600 // Mức cực kỳ nguy hiểm, nên ngắt hệ thống
#define BATTERY_EMPTY_MV 3000 // Mức 0% trên Blynk = báo đi sạc sớm (điểm chết thật chưa đo lại)

// Định nghĩa chân cắm cho Sender
#ifdef SENDER_MODE
#define PIN_MCU_ACK 2 // GPIO2: UART1 TX (Serial1, chỉ TX) -> PA2 của CH32 (LINK_BAUD_ESP_TO_CH32). Core cố định UART1 TX ở GPIO2
// RX (GPIO3) nhận khung UART từ CH32 qua Serial (UART0, LINK_BAUD_CH32_TO_ESP); TX (GPIO1) chỉ để debug, cùng baud.
// GPIO0 không dùng (core để INPUT, trở kéo lên trên module giữ HIGH lúc boot)
#define LINK_WAIT_FRAME_MS 1500 // Chờ khung đầu từ CH32 tối đa chừng này (CH32 lặp mỗi ~5 ms từ ~200 ms sau cấp nguồn)
#define LINK_WAIT_FRAME_AFTER_OTA_MS 60000 // Sau reset mềm do OTA (0xA5): CH32 im ESP_REBOOT_QUIET_MS (45 s) tính từ 0xA5 rồi mới lặp khung
#define VCC_SS8550_OFFSET 70 // Bù sụt qua SS8550 + sai số ADC_VCC để hiển thị theo rail 3.3 V: đo trước WiFi đọc 3220-3262, rail 3310 (24/12). Ước lượng, chờ đo lại bằng vcc_now trang logs

// ============================================================================
// CẤU HÌNH THỜI GIAN VÀ RETRY (DỄ DÀNG ĐIỀU CHỈNH)
// ============================================================================
#define EEPROM_SIZE             32
#define EEPROM_ADDR             0
#define EEPROM_MAGIC            0xAB

#define QUICK_SEND_RETRIES      5     // Số lần thử gửi nhanh (Quick Send)
#define DATA_SEND_RETRIES       2     // Số lần thử gửi dữ liệu sau khi Scan
#define ACK_TIMEOUT_MS          15    // Thời gian chờ ACK cho mỗi lượt gửi (ms)
#define SCAN_ACK_TIMEOUT_MS     20    // Thời gian chờ ACK khi đang Quét Kênh (ms)
#define RETRY_DELAY_MS          5     // Khoảng nghỉ giữa các lần thử lại (ms)
#define CHANNEL_SETTLE_DELAY_MS 1     // Thời gian chờ sau khi đổi Channel Wi-Fi (ms)
#define SHUTDOWN_DELAY_MS       50    // Thời gian giữ chân ACK trước khi tắt hoàn toàn (ms)

// --- OTA sender (kéo sender.bin từ GitHub qua Wi-Fi do receiver gửi) ---
#define EEPROM_KEY_ADDR         16    // Lưu SECRET_KEY (magic 1 byte + 4 byte) cho bản RELEASE_BUILD
#define SENDER_WIFI_TIMEOUT_MS  20000
#define SENDER_OTA_HOLD_MS      20000 // Gửi lại 0xA3 mỗi chừng này để CH32 giữ nguồn (mỗi 0xA3 gia hạn lại 120 s)
#define LOGS_AP_DURATION_MS     180000 // Chế độ logs: giữ softAP Phao-Logs-XXXX chừng này rồi tắt
#define LOGS_AP_TX_POWER_DBM    8.0f  // Chế độ logs: chỉ đọc khi đứng gần phao, phát yếu cho đỡ sụt áp và tốn pin (ESP-NOW/OTA vẫn 20.5)

// --- Cập nhật CH32 qua updater (ch32_boot_protocol.h) ---
#define LINK_V1_GRACE_MS        20    // Thấy khung kiểu cũ (thiếu byte phiên bản) thì chờ thêm chừng này xem có khung mới không
#define CH32_DL_STALL_MS        10000 // Tải ch32.bin: quá chừng này không nhận thêm byte nào thì bỏ
#define CH32_ENTER_TRIES        3     // Gửi 0xA4 tối đa chừng này lần
#define CH32_ENTER_WAIT_MS      1000  // Sau mỗi 0xA4 chờ READY (updater gửi mỗi 100 ms) chừng này
#define CH32_BOOT_RETRIES       5     // Mỗi khung PING/START/PAGE/END gửi lại tối đa chừng này lần (NAK FRAME/FLASH, hết giờ)
#define CH32_FLASH_ATTEMPTS     2     // Nạp lại từ START tối đa chừng này lần
#define CH32_RESCUE_PING_MS     5000  // Chế độ cứu: PING giữ updater (bỏ phiên sau 30 s im lặng) trong lúc ESP-NOW/Wi-Fi/tải
#endif

// Định nghĩa chân cắm cho Receiver
#ifdef RECEIVER_MODE
#define RELAY_PIN 0
#define RELAY_ACTIVE_LOW

#ifdef RELAY_ACTIVE_LOW
#define RELAY_ON  LOW
#define RELAY_OFF HIGH
#else
#define RELAY_ON  HIGH
#define RELAY_OFF LOW
#endif

#define BUTTON_PIN 2              // Nút nhấn nối GND, dùng pull-up nội. KHÔNG giữ nút khi cấp nguồn (GPIO2 là chân strapping)
#define BUTTON_DEBOUNCE_MS 50
#define BUTTON_ADD_MINUTES   10   // Mỗi lần nhấn nút cộng thêm bấy nhiêu phút hẹn giờ
#define BUTTON_HOLD_STOP_MS  2000 // Giữ nút đủ lâu thì tắt bơm (nhấn ngắn hơn = cộng giờ)
#define LED_PIN 1                 // LED xanh trên ESP-01 (chân TX, sáng khi LOW). Dùng làm LED nên tắt Serial
#define LED_BLINK_ON_MS    250   // Thời gian sáng mỗi lần nháy
#define LED_BLINK_OFF_MS   350   // Khoảng tắt giữa hai lần nháy
#define LED_BLINK_DELAY_MS 800   // Chờ sau lần nhấn cuối rồi mới nháy số phút
#define LED_REPEAT_MS      5000  // Đang hẹn giờ: cứ 5 s nháy lại số phút còn lại
#define LED_STOP_MS 1000          // Sáng dài: giữ nút tắt bơm
#define DEFAULT_TIMER_MAX    60   // Số phút hẹn giờ tối đa mặc định (khi V5 rỗng/sai)
#define HISTORY_MAX         30   // Số lượt bơm tối đa lưu ở lịch sử V8

// --- OTA kéo firmware từ GitHub Releases ---
#define FW_VERSION          FW_VERSION_RECEIVER
#define VPIN_FW_VERSION     V10   // Chuỗi gộp 3 phiên bản "rx N / tx N / ch32 N" ("?" = chưa biết). Datastream kiểu String
#define VPIN_CHECK_UPDATE   V11   // Nút Blynk "Kiểm tra cập nhật" (nhấn = 1)
#define UPDATE_CHECK_INTERVAL_MS (6UL * 60 * 60 * 1000)
#define EEPROM_CFG_SIZE     128   // Receiver (bản WiFiManager): token Blynk + mã chung lưu EEPROM


// --- CHẾ ĐỘ NẠP TẠM QUA OTA (chỉ bật khi build với -D OTA_ENABLE) ---
#ifdef OTA_ENABLE
#define WIFI_CONNECT_TIMEOUT_MS 15000
#define WIFI_RETRY_INTERVAL_MS  (5UL * 60 * 1000)
#endif

#endif

#ifdef DEBUG_MODE
#define DBG_PRINT(...) Serial.print(__VA_ARGS__)
#define DBG_PRINTLN(...) Serial.println(__VA_ARGS__)
#define DBG_PRINTF(...) Serial.printf(__VA_ARGS__)
#define DBG_BEGIN(...) Serial.begin(__VA_ARGS__)
#define DBG_FLUSH(...) Serial.flush(__VA_ARGS__)
#else
#define DBG_PRINT(...)
#define DBG_PRINTLN(...)
#define DBG_PRINTF(...)
#define DBG_BEGIN(...)
#define DBG_FLUSH(...)
#endif

#endif // CONFIG_H
