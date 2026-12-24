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
#define ESP_CH32_UPDATE_CONFIRM_MS 1500 // 0xA4 lần 2 phải tới trong chừng này (ESP gửi 2 lần liền; ESP cũ gửi lại sau 1 s)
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

#endif
