#ifndef CONFIG_H
#define CONFIG_H

#include <Arduino.h>

// #define DEBUG_MODE 

#define WIFI_CHANNEL 6
#include "link_protocol.h"
#include "fw_version.h"
#include "secrets.h" // SECRET_KEY, WIFI_SSID, WIFI_PASS, OTA_*, BLYNK_* (chép từ secrets.example.h)
#define RTC_ADDR 64

enum MessageType
{
    DISCOVERY_REQ,
    DISCOVERY_ACK,
    DATA_SEND, // Sender gửi trạng thái phao
    DATA_ACK // Receiver báo: "Đã nhận và thực thi"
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
    uint8_t log_last;         // Lý do thức gần nhất: LINK_CH_FLOAT_EMPTY/FULL
    uint16_t log_wake;        // Số lần thức
    uint16_t log_noack;       // Số lần ESP không trả lời CH32
    uint16_t log_fail;        // Số lần ESP báo lỗi gửi
    uint16_t log_float;       // Số lần cả 2 phao cùng đóng
} struct_message;

#define BATTERY_MAX      3300 // Điện áp sau ổn áp (hoặc pin đã vơi)
#define BATTERY_WARNING  2800 // Mức nên báo về điện thoại để đi sạc
#define BATTERY_CRITICAL 2600 // Mức cực kỳ nguy hiểm, nên ngắt hệ thống
#define BATTERY_EMPTY_MV 3000 // Mức 0% trên Blynk = báo đi sạc sớm (điểm chết thật chưa đo lại)

// Định nghĩa chân cắm cho Sender
#ifdef SENDER_MODE
#define PIN_MCU_ACK 0 // GPIO0: serial mềm TX -> PA2 của CH32 (LINK_BAUD_ESP_TO_CH32)
// RX (GPIO3) nhận khung UART từ CH32 qua Serial phần cứng (LINK_BAUD_CH32_TO_ESP)
#define LINK_WAIT_FRAME_MS 1500 // Chờ khung đầu từ CH32 tối đa chừng này (CH32 lặp mỗi ~5 ms từ ~200 ms sau cấp nguồn)
#define VCC_SS8550_OFFSET 0 // Đo trước khi bật WiFi nên không cần bù (cũ: 175 khi đo lúc RF chạy)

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
#define LED_ADD_MS  300           // Nháy ngắn: nhấn cộng giờ thành công
#define LED_STOP_MS 1000          // Sáng dài: giữ nút tắt bơm
#define DEFAULT_TIMER_MAX    60   // Số phút hẹn giờ tối đa mặc định (khi V5 rỗng/sai)
#define HISTORY_MAX         30   // Số lượt bơm tối đa lưu ở lịch sử V8

// --- OTA kéo firmware từ GitHub Releases ---
#define FW_VERSION          FW_VERSION_RECEIVER
#define VPIN_FW_VERSION     V10   // Receiver đẩy FW_VERSION lên đây
#define VPIN_CHECK_UPDATE   V11   // Nút Blynk "Kiểm tra cập nhật" (nhấn = 1)
#define UPDATE_CHECK_INTERVAL_MS (6UL * 60 * 60 * 1000)
#define UPDATE_BASE_URL "https://github.com/voc-vach-iot/smart-electric-buoy/releases/latest/download/"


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
