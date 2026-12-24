/**
 * @file app_header.c
 * @brief Đầu ảnh app cho updater: ld/ch32v003_app.ld đặt ở 0x08C0 (CH32_APP_ENTRY + CH32_APP_HEADER_OFFSET).
 *        Updater đọc phiên bản ở đây để báo ESP, và từ chối ảnh thiếu magic.
 */
#include "ch32_boot_protocol.h"
#include "fw_version.h"

__attribute__((used, section(".app_header"))) const ch32_app_header_t ch32AppHeader = {
    .magic = CH32_APP_MAGIC,
    .version = FW_VERSION_CH32,
    .proto = CH32_BOOT_PROTO_VERSION,
    .reserved = 0xFFFFFFFFUL,
};
