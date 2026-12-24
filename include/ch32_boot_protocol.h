/**
 * @file ch32_boot_protocol.h
 * @brief Updater (bootloader) CH32V003: bố cục flash, metadata, đầu ảnh app và giao thức nạp ESP -> CH32.
 *        Header dùng chung C (CH32 updater/app) và C++ (ESP-01 sender). Chỉ có #define + kiểu + inline.
 *        Tài liệu đầy đủ: docs/ch32-updater.md.
 *
 * BỐ CỤC FLASH (16 KB, trang 64 B). Flash người dùng ánh xạ ở cả 0x00000000 và 0x08000000;
 * code được link ở 0x0000xxxx, còn thanh ghi FLASH->ADDR khi xóa/ghi dùng 0x0800xxxx.
 *   0x0000 - 0x07FF  updater (2 KB). Chỉ nạp qua SWIO, updater không bao giờ tự ghi vùng này
 *   0x0800 - 0x3FBF  app (14272 B = 223 trang). ch32.bin trên GitHub release là ảnh vùng này
 *   0x3FC0 - 0x3FFF  metadata (1 trang 64 B, xem CH32_META_*)
 *
 * ĐẦU UPDATER (4 word cố định):
 *   0x00 j reset      (CPU chạy từ đây sau reset/cấp nguồn)
 *   0x04 j update     (app nhảy vào đây để cập nhật, CH32_BOOT_UPDATE_ENTRY)
 *   0x08 CH32_BOOT_UPDATER_MAGIC
 *   0x0C CH32_BOOT_PROTO_VERSION
 *
 * ĐẦU ẢNH APP (ch32_app_header_t, tại app + CH32_APP_HEADER_OFFSET, linker script giữ cố định):
 *   magic CH32_APP_MAGIC, version = FW_VERSION_CH32, proto = CH32_BOOT_PROTO_VERSION, reserved.
 *   Updater đọc version ở đây để báo trong khung READY; khung END bị từ chối nếu ảnh thiếu magic
 *   (chặn nạp nhầm ch32_full.bin hay file lạ vào vùng app).
 *
 * KHUNG (hai chiều cùng dạng):  [SOF][mã][payload, độ dài cố định theo mã][CRC32 LE 4 byte]
 *   CRC32 (ch32_crc32) tính trên [mã][payload], không gồm SOF.
 *   ESP -> CH32: SOF 0x5A, UART1 TX GPIO2 -> PA2, 19200 8N1 (updater nhận bit-bang).
 *   CH32 -> ESP: SOF 0xA5, USART1 TX PD6 -> RX ESP, 115200 8N1.
 *   SOF khác hẳn byte của giao thức app (link_protocol.h: 0x01-0x04 và 0xA0-0xA4) nên sender phân biệt được.
 *   Phía ESP dựng khung bằng ch32_boot_frame()/ch32_boot_page_payload() và nhận bằng ch32_boot_rx_feed() ở cuối file
 *   (tools/ch32_boot_sim.py biên dịch chính các hàm này để đối chiếu với mô phỏng updater).
 *
 * TRÌNH TỰ (ESP chủ động, CH32 chỉ trả lời; trừ READY tự phát khi chưa liên lạc):
 *   1. CH32 vào updater (app nhận LINK_ESP_CH32_UPDATE từ ESP rồi gọi, hoặc app hỏng sau reset = chế độ cứu: CH32 tự bật nguồn ESP).
 *      Tới khi nhận được khung hợp lệ đầu tiên, CH32 gửi READY mỗi CH32_BOOT_READY_PERIOD_MS.
 *   2. ESP gửi PING (CH32 trả READY: phiên bản giao thức, lý do, phiên bản app hiện tại).
 *      ESP chưa có ảnh (đang tải) thì cứ <= 10 s gửi PING một lần để CH32 không hết giờ.
 *   3. ESP gửi START(độ dài) -> CH32 ghi dấu "đang cập nhật" vào metadata, ACK.
 *   4. ESP gửi PAGE(số trang, 64 B) lần lượt 0..N-1 (trang cuối đệm 0xFF). CH32 xóa + ghi + đọc lại rồi mới ACK.
 *      NAK hoặc quá CH32_BOOT_ESP_REPLY_TIMEOUT_MS không có trả lời -> ESP gửi lại (tối đa ~5 lần).
 *   5. ESP gửi END(độ dài, CRC32 toàn ảnh) -> CH32 tính CRC trên flash, kiểm đầu ảnh, ghi metadata hợp lệ,
 *      ACK, tắt nguồn ESP rồi reset phần mềm -> updater kiểm CRC -> chạy app mới.
 *      ESP không có gì để nạp thì gửi EXIT: CH32 ACK, tắt ESP, reset (app hỏng thì ngủ ~30 phút rồi thử lại).
 */
#ifndef CH32_BOOT_PROTOCOL_H
#define CH32_BOOT_PROTOCOL_H

#include <stdint.h>

#define CH32_BOOT_PROTO_VERSION 1 // Tăng khi đổi định dạng khung/bố cục

// ---------------------------------------------------------------- Bố cục flash
#define CH32_FLASH_BASE      0x08000000UL // Địa chỉ cho FLASH->ADDR khi xóa/ghi
#define CH32_FLASH_SIZE      16384UL
#define CH32_PAGE_SIZE       64U
#define CH32_UPDATER_SIZE    2048UL
#define CH32_APP_OFFSET      CH32_UPDATER_SIZE                          // 0x0800 tính từ đầu flash
#define CH32_META_OFFSET     (CH32_FLASH_SIZE - CH32_PAGE_SIZE)         // 0x3FC0
#define CH32_APP_MAX_SIZE    (CH32_META_OFFSET - CH32_APP_OFFSET)       // 14272 B
#define CH32_APP_MAX_PAGES   (CH32_APP_MAX_SIZE / CH32_PAGE_SIZE)       // 223

// Địa chỉ thực thi (vùng ánh xạ 0x0, khớp địa chỉ link). App phải bắt đầu ở bội 1 KB vì mtvec của QingKe V2A yêu cầu vậy
#define CH32_APP_ENTRY          0x00000800UL
#define CH32_BOOT_UPDATE_ENTRY  0x00000004UL // App: tắt ngắt rồi nhảy vào đây (ESP đang được cấp nguồn)
#define CH32_BOOT_MAGIC_ADDR    0x00000008UL // App kiểm word này == CH32_BOOT_UPDATER_MAGIC trước khi nhảy
#define CH32_BOOT_UPDATER_MAGIC 0x544F4F42UL // "BOOT"

// ---------------------------------------------------------------- Đầu ảnh app
#define CH32_APP_HEADER_OFFSET 0xC0U         // Sau bảng vector app (39 word = 0x9C); ld/ch32v003_app.ld giữ cố định
#define CH32_APP_MAGIC         0x48505041UL  // "APPH"

typedef struct
{
    uint32_t magic;    // CH32_APP_MAGIC
    uint32_t version;  // FW_VERSION_CH32 (fw_version.h)
    uint32_t proto;    // CH32_BOOT_PROTO_VERSION mà app biết gọi
    uint32_t reserved; // 0xFFFFFFFF
} ch32_app_header_t;

// ---------------------------------------------------------------- Metadata (trang cuối flash, 0x08003FC0)
// word 0 trạng thái, word 1 độ dài app (byte), word 2 CRC32 app, word 3 phiên bản app (copy từ đầu ảnh), còn lại 0xFF.
// Quy tắc khi khởi động:
//   word0 = 0xFFFFFFFF (trang trống, vd vừa nạp SWIO): tin app nếu word đầu app != 0xFFFFFFFF và có CH32_APP_MAGIC
//   word0 = CH32_META_VALID: tin app nếu 0 < độ dài <= CH32_APP_MAX_SIZE và CRC32 khớp
//   giá trị khác (CH32_META_UPDATING, rác): app hỏng -> chế độ cứu
// Khi cập nhật: START xóa + ghi UPDATING trước khi đụng trang app nào; END kiểm CRC xong mới xóa + ghi VALID
// (mất điện giữa xóa và ghi VALID -> trang trống + app đủ -> vẫn chạy được).
#define CH32_META_WORD_STATE   0
#define CH32_META_WORD_LENGTH  1
#define CH32_META_WORD_CRC     2
#define CH32_META_WORD_VERSION 3
#define CH32_META_ERASED       0xFFFFFFFFUL
#define CH32_META_UPDATING     0x54445055UL // "UPDT"
#define CH32_META_VALID        0x4B4F5041UL // "APOK"

// ---------------------------------------------------------------- Khung
#define CH32_BOOT_BAUD_ESP_TO_CH32 19200UL  // Trùng LINK_BAUD_ESP_TO_CH32
#define CH32_BOOT_BAUD_CH32_TO_ESP 115200UL // Trùng LINK_BAUD_CH32_TO_ESP
#define CH32_BOOT_SOF_REQ 0x5A // ESP -> CH32
#define CH32_BOOT_SOF_RSP 0xA5 // CH32 -> ESP
#define CH32_BOOT_CRC_LEN 4
#define CH32_BOOT_FRAME_OVERHEAD (1 + 1 + CH32_BOOT_CRC_LEN) // SOF + mã + CRC

// ESP -> CH32 (mã, độ dài payload)
#define CH32_BOOT_CMD_PING  0x50 // 'P', 0 B. Trả READY
#define CH32_BOOT_CMD_START 0x53 // 'S', 4 B: độ dài ảnh u32 LE. Ghi metadata UPDATING. ACK/NAK
#define CH32_BOOT_CMD_PAGE  0x44 // 'D', 65 B: [số trang 0..CH32_APP_MAX_PAGES-1][64 B dữ liệu]. ACK(arg = số trang)/NAK
#define CH32_BOOT_CMD_END   0x45 // 'E', 8 B: độ dài u32 LE, CRC32 toàn ảnh u32 LE. ACK rồi reset / NAK
#define CH32_BOOT_CMD_EXIT  0x58 // 'X', 0 B: ESP không có ảnh để nạp. ACK, tắt ESP, reset
#define CH32_BOOT_LEN_PING  0
#define CH32_BOOT_LEN_START 4
#define CH32_BOOT_LEN_PAGE  (1 + CH32_PAGE_SIZE)
#define CH32_BOOT_LEN_END   8
#define CH32_BOOT_LEN_EXIT  0

// CH32 -> ESP
#define CH32_BOOT_RSP_READY 0x52 // 'R', 6 B: [proto][lý do][phiên bản app lo][hi][kích thước trang][số trang tối đa]
#define CH32_BOOT_RSP_ACK   0x06 // 2 B: [mã lệnh được trả lời][arg: số trang với PAGE, còn lại 0]
#define CH32_BOOT_RSP_NAK   0x15 // 2 B: [mã lệnh (đọc được, có thể sai)][mã lỗi CH32_BOOT_ERR_*]
#define CH32_BOOT_LEN_READY 6
#define CH32_BOOT_LEN_ACK   2
#define CH32_BOOT_LEN_NAK   2

// Lý do trong READY
#define CH32_BOOT_REASON_REQUESTED 0 // App gọi updater (app đang hợp lệ)
#define CH32_BOOT_REASON_RESCUE    1 // App hỏng/chưa xong cập nhật: cần firmware
#define CH32_BOOT_APP_VERSION_UNKNOWN 0xFFFF

// Mã lỗi trong NAK
#define CH32_BOOT_ERR_FRAME   1 // Sai CRC khung -> gửi lại
#define CH32_BOOT_ERR_RANGE   2 // Độ dài/số trang ngoài vùng app
#define CH32_BOOT_ERR_STATE   3 // PAGE/END khi chưa START
#define CH32_BOOT_ERR_FLASH   4 // Đọc lại sau khi ghi không khớp -> gửi lại
#define CH32_BOOT_ERR_CRC     5 // CRC32 toàn ảnh không khớp -> nạp lại từ đầu (START)
#define CH32_BOOT_ERR_IMAGE   6 // Ảnh thiếu đầu app (CH32_APP_MAGIC ở CH32_APP_HEADER_OFFSET)
#define CH32_BOOT_ERR_UNKNOWN 7 // Mã lệnh lạ

// Thời gian
#define CH32_BOOT_ESP_BOOT_MS          200    // Chế độ cứu: bật ESP rồi chờ (ROM in log boot ra GPIO2 ở 74880) mới nghe
#define CH32_BOOT_READY_PERIOD_MS      100    // Chu kỳ READY tự phát khi chưa liên lạc
#define CH32_BOOT_CONTACT_TIMEOUT_MS   20000UL // Không có khung hợp lệ nào kể từ lúc vào -> bỏ phiên
#define CH32_BOOT_IDLE_TIMEOUT_MS      30000UL // Đã liên lạc, quá lâu không có khung hợp lệ -> bỏ phiên
#define CH32_BOOT_BYTE_TIMEOUT_MS      5       // Khoảng hở tối đa giữa 2 byte trong một khung
#define CH32_BOOT_ESP_REPLY_TIMEOUT_MS 500     // Gợi ý phía ESP: chờ ACK/NAK/READY (END cần ~100 ms tính CRC)
#define CH32_BOOT_RETRY_SLEEP_S        1800UL  // Chế độ cứu thất bại: ngủ standby rồi thử lại

// CRC32 chuẩn (zlib, đa thức đảo 0xEDB88320, khởi tạo và xor cuối 0xFFFFFFFF), không bảng để updater nhỏ.
// Tính nối tiếp: crc = ch32_crc32_update(0xFFFFFFFF, ...) nhiều lần, kết quả = ~crc. Python: zlib.crc32(data).
static inline uint32_t ch32_crc32_update(uint32_t crc, const uint8_t* p, uint32_t n)
{
    while (n--)
    {
        crc ^= *p++;
        for (uint8_t k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320UL & (0UL - (crc & 1UL)));
    }
    return crc;
}

static inline uint32_t ch32_crc32(const uint8_t* p, uint32_t n)
{
    return ~ch32_crc32_update(0xFFFFFFFFUL, p, n);
}

// ---------------------------------------------------------------- Phía ESP (sender): dựng/nhận khung
// Updater không dùng các hàm dưới (static inline không dùng thì không sinh mã).
static inline uint32_t ch32_get_u32le(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void ch32_put_u32le(uint8_t* p, uint32_t v)
{
    for (uint8_t i = 0; i < 4; i++, v >>= 8) p[i] = (uint8_t)v;
}

// Dựng khung [sof][mã][payload][CRC32 LE] vào out (cần len + CH32_BOOT_FRAME_OVERHEAD byte). Trả độ dài khung
static inline uint32_t ch32_boot_frame(uint8_t* out, uint8_t sof, uint8_t code, const uint8_t* payload, uint32_t len)
{
    out[0] = sof;
    out[1] = code;
    for (uint32_t i = 0; i < len; i++) out[2 + i] = payload[i];
    ch32_put_u32le(out + 2 + len, ch32_crc32(out + 1, 1 + len));
    return len + CH32_BOOT_FRAME_OVERHEAD;
}

static inline uint32_t ch32_boot_page_count(uint32_t imageLen)
{
    return (imageLen + CH32_PAGE_SIZE - 1) / CH32_PAGE_SIZE;
}

// Payload PAGE (CH32_BOOT_LEN_PAGE byte): [idx][64 B của trang idx]. page = 64 B đọc từ ảnh tại idx * 64;
// phần nằm sau cuối ảnh (imageLen) đệm 0xFF, giống flash đã xóa
static inline void ch32_boot_page_payload(uint8_t* out, uint32_t idx, const uint8_t* page, uint32_t imageLen)
{
    out[0] = (uint8_t)idx;
    for (uint32_t i = 0; i < CH32_PAGE_SIZE; i++)
        out[1 + i] = idx * CH32_PAGE_SIZE + i < imageLen ? page[i] : 0xFF;
}

// Độ dài payload của khung CH32 -> ESP theo mã; -1 nếu mã lạ
static inline int32_t ch32_boot_rsp_len(uint8_t code)
{
    if (code == CH32_BOOT_RSP_READY) return CH32_BOOT_LEN_READY;
    if (code == CH32_BOOT_RSP_ACK) return CH32_BOOT_LEN_ACK;
    if (code == CH32_BOOT_RSP_NAK) return CH32_BOOT_LEN_NAK;
    return -1;
}

// Bộ nhận khung CH32 -> ESP từng byte (tự bắt lại SOF khi gặp rác). Khởi tạo bằng 0
typedef struct
{
    uint8_t buf[2 + CH32_BOOT_LEN_READY + CH32_BOOT_CRC_LEN]; // [SOF][mã][payload][CRC]
    uint8_t n;
    uint8_t need;
} ch32_boot_rx_t;

// Nạp 1 byte. Trả mã khung (READY/ACK/NAK) khi vừa đủ một khung đúng CRC, payload ở rx->buf + 2; còn lại trả 0
static inline uint8_t ch32_boot_rx_feed(ch32_boot_rx_t* rx, uint8_t b)
{
    if (rx->n == 1)
    {
        const int32_t l = ch32_boot_rsp_len(b);
        if (l < 0) rx->n = 0; // Mã lạ: bỏ, xét lại byte này như SOF
        else rx->need = (uint8_t)(l + CH32_BOOT_FRAME_OVERHEAD);
    }
    if (rx->n == 0)
    {
        if (b == CH32_BOOT_SOF_RSP) rx->buf[rx->n++] = b;
        return 0;
    }
    rx->buf[rx->n++] = b;
    if (rx->n < rx->need) return 0;
    rx->n = 0;
    const uint32_t plen = (uint32_t)rx->need - CH32_BOOT_FRAME_OVERHEAD;
    if (ch32_get_u32le(rx->buf + 2 + plen) != ch32_crc32(rx->buf + 1, 1 + plen)) return 0;
    return rx->buf[1];
}

#endif // CH32_BOOT_PROTOCOL_H
