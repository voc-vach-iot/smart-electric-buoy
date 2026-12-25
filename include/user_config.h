/**
* @file user_config.h
 * @author Vọc Vạch IoT
 * @brief Tệp cấu hình người dùng, định nghĩa các chân chức năng cụ thể cho ứng dụng.
 * @version 1.0
 * @date 2026-05-26
 */

#ifndef USER_CONFIG_H
#define USER_CONFIG_H

#if defined(CH32V003J4M6)
#include <ch32v003_gpio.h>
#endif

// Pin1 là pad PA1 + PD6 nối chung. TX của USART1 (remap-2) ra PD6; PA1 phải để Input thả nổi
#define PIN_LINK_TX_PA1 MCU_PIN1_PA1
#define PIN_LINK_TX     MCU_PIN1_PD6
#define LINK_TX_PD_BIT  6 // PD6, dùng khi cấu hình AF thẳng qua thanh ghi

#define PIN_ESP_ACK_WAIT MCU_PIN3 // PA2: nhận UART1 TX (GPIO2) của ESP bằng bit-bang. INPUT_PULLUP trước khi bật ESP (GPIO2 phải HIGH lúc boot)
#define LINK_RX_PA_BIT   2
#define ESP_BOOT_IGNORE_MS 200 // Chưa gửi/nghe trong lúc ESP boot (ROM in log 74880 baud ra GPIO2 vài chục ms đầu)
#define ESP_CMD_CONFIRM_MS 1500 // Lệnh cần xác nhận (0xA4, 0xA5, mọi lệnh sau 0xA5): lần 2 phải tới trong chừng này
                                // (sender mới gửi mọi lệnh 2 lần cách 3 ms; sender cũ gửi lại 0xA4 sau 1 s)
// Sau 0xA5 (sender OTA xong, tự reset mềm để eboot chép ảnh mới). eboot chép + giải nén gzip ~430 KB = ~106 sector 4 KB,
// mỗi sector: xóa (typ ~45 ms, max ~300 ms theo datasheet flash SPI 1 MB thường gặp) + ghi 16 trang (typ ~0.7, max ~3 ms)
// + giải nén (CPU ~52 MHz lúc boot, vài ms). Ước: typ ~7 s, xấu nhất ~38 s. Không được cắt nguồn trong lúc này (hỏng sender)
#define ESP_REBOOT_QUIET_MS     45000UL // Giữ nguồn, bỏ qua mọi byte từ ESP (xấu nhất ~38 s + dư ~20%)
#define ESP_REBOOT_TIMEOUT_MS   90000UL // Tổng thời hạn pha sau 0xA5 (gồm quãng im) rồi mới cắt nguồn; 0xA3 vẫn gia hạn như thường
#define ESP_REBOOT_MAX_PER_WAKE 1       // Số lần khởi động lại tối đa mỗi lần thức; quá thì vẫn giữ quãng im rồi mới cắt
#define ESP_REPLY_TIMEOUT_MS 10000UL  // Quá thời gian này không nghe gì từ ESP thì cắt nguồn
#define ESP_OTA_TIMEOUT_MS   120000UL // Khi ESP báo đang OTA (0xA3)
#define LINK_FRAME_PERIOD_US 5000     // Chu kỳ lặp khung CH32 -> ESP

#define PIN_ESP_POWER MCU_PIN6
// Đối với PNP Transistor hoặc P-MOSFET ngắt VCC:
#define ESP_POWER_ON   LOW   // Kéo Base/Gate xuống LOW để dẫn VCC
#define ESP_POWER_OFF  HIGH  // Kéo Base/Gate lên HIGH để ngắt VCC

#define PIN_PUMP_FULL MCU_PIN5
#define PIN_PUMP_EMPTY MCU_PIN7
#define FLOAT_ACTIVE HIGH
#define FLOAT_STABLE_MS         50  // Trạng thái phao phải giữ nguyên liên tục chừng này ms mới chốt (lọc dội tiếp điểm)
#define FLOAT_SETTLE_TIMEOUT_MS 500 // Quá thời gian này mà phao chưa ổn định thì coi là nhiễu
#define FLOAT_MAX_SENDS         3   // Số lần gửi tối đa mỗi lần thức (phao đổi trạng thái trong lúc đang gửi)
#define LOGS_HOLD_MIN_MS        2000   // Đóng cả 2 phao (nối tắt) ít nhất chừng này rồi thả -> chế độ logs; ngắn hơn coi như dội
#define FLOAT_ERR_HOLD_MS       10000  // Đóng cả 2 phao tới chừng này -> lỗi phao (floatErr), không bật ESP
#define FLOAT_ERR_RECHECK_MS    60000  // Đang lỗi phao: ngủ có hẹn giờ, thức kiểm lại xem phao đã về trạng thái hợp lệ chưa
// Gửi trạng thái phao hỏng (ESP báo 0xA2 hoặc không trả lời): ngủ có hẹn giờ rồi gửi lại, mỗi lần hỏng tiếp thì sang mốc
// kế tiếp, mốc cuối lặp mãi tới khi gửi được (phút, <= 255). Phao đổi trong lúc chờ vẫn thức bằng chân và gửi ngay
#define SEND_RETRY_MINUTES      {1, 2, 5, 10, 30, 60}

#endif
