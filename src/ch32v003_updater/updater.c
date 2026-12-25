/**
 * @file updater.c
 * @brief Updater (bootloader) CH32V003J4M6 ở 0x0000-0x07FF. Bare-metal, không thư viện, không ngắt, không biến toàn cục.
 *        Bố cục flash, metadata, giao thức khung: include/ch32_boot_protocol.h và docs/ch32-updater.md.
 *
 * Hai lối vào (4 byte đầu flash, xem updater_vectors):
 *   0x00 reset: kiểm app (metadata + CRC32) -> nhảy 0x0800; app hỏng -> chế độ cứu (bật ESP, chờ ảnh,
 *        không được thì tắt ESP, ngủ standby ~30 phút rồi thử lại).
 *   0x04 update: app nhảy vào (không reset, ESP đang bật) -> phiên nạp -> tắt ESP -> reset phần mềm.
 *
 * Chân (khớp include/user_config.h, J4M6): pin6 PC2 nguồn ESP qua PNP (LOW = bật), pin1 PD6 USART1 TX remap-2,
 * pin3 PA2 nhận bit-bang từ GPIO2 ESP (UART1 TX, link v2).
 */
#include "ch32fun.h"
#include "ch32_boot_protocol.h"

#define HCLK_HZ        24000000UL // HSI, không chia, không PLL (flash 0 wait state đủ cho <= 24 MHz)
#define TICKS_PER_MS   (HCLK_HZ / 1000UL)
#define RX_BIT_TICKS   (HCLK_HZ / CH32_BOOT_BAUD_ESP_TO_CH32) // 1250

#define ESP_PWR_PIN    2 // PC2 (pin6)
#define LINK_RX_PIN    2 // PA2 (pin3)
#define LINK_TX_PIN    6 // PD6 (pin1)

#define CFG_IN_FLOAT   0x4U
#define CFG_IN_PULL    0x8U
#define CFG_OUT_PP     0x1U // Output push-pull 10 MHz
#define CFG_AF_PP      0x9U // Alternate push-pull 10 MHz

#define AWU_EXTI_LINE  (1UL << 9)
#define AWU_PERIOD_S   30U // AWUPSC 61440, AWUWR 63: 64 * 61440 / 128 kHz ~ 30.7 s

#define META   ((const volatile uint32_t*)(CH32_META_OFFSET))
#define APPW   ((const volatile uint32_t*)(CH32_APP_ENTRY))
#define APP_HEADER ((const volatile ch32_app_header_t*)(CH32_APP_ENTRY + CH32_APP_HEADER_OFFSET))

#define STR_(x) #x
#define STR(x)  STR_(x)

void updater_main(uint32_t requested) __attribute__((noreturn, used));

// ---------------------------------------------------------------- Lối vào cố định ở 0x00 / 0x04
void updater_vectors(void) __attribute__((naked, section(".init"), used));
void updater_vectors(void)
{
    asm volatile(
        ".option push\n"
        ".option norvc\n"
        "  j 1f\n"                                  // 0x00 reset
        "  j 2f\n"                                  // 0x04 app gọi cập nhật
        "  .word " STR(CH32_BOOT_UPDATER_MAGIC) "\n" // 0x08
        "  .word " STR(CH32_BOOT_PROTO_VERSION) "\n" // 0x0C
        "1: li a0, 0\n"
        "  j 3f\n"
        "2: csrci mstatus, 0x8\n"                   // Tắt ngắt của app (MIE); mtvec của app không còn được dùng
        "  li a0, 1\n"
        "3: la sp, _eusrstack\n"
        "  j updater_main\n"
        ".option pop\n");
}

// ---------------------------------------------------------------- Thời gian (SysTick đếm lên theo HCLK)
static inline uint32_t now(void) { return SysTick->CNT; }

static void waitTicks(const uint32_t t0, const uint32_t ticks)
{
    while ((uint32_t)(now() - t0) < ticks) {}
}

static void delayMs(const uint32_t ms) { waitTicks(now(), ms * TICKS_PER_MS); }

// ---------------------------------------------------------------- GPIO
static void pinCfg(GPIO_TypeDef* port, const uint32_t pin, const uint32_t cfg)
{
    port->CFGLR = (port->CFGLR & ~(0xFUL << (4 * pin))) | (cfg << (4 * pin));
}

static void espPower(const uint32_t on)
{
    GPIOC->BSHR = on ? (1UL << (16 + ESP_PWR_PIN)) : (1UL << ESP_PWR_PIN); // LOW = PNP dẫn
    pinCfg(GPIOC, ESP_PWR_PIN, CFG_OUT_PP);
}

// Tắt ESP và khóa 2 chân link ở LOW như app (không rò ngược vào ESP; GPIO2 không bị kéo lên khi ESP bật lại)
static void espOff(void)
{
    while (!(USART1->STATR & USART_FLAG_TC)) {}
    espPower(0);
    USART1->CTLR1 = 0;
    GPIOD->BCR = 1UL << LINK_TX_PIN;
    pinCfg(GPIOD, LINK_TX_PIN, CFG_OUT_PP);
    GPIOA->BCR = 1UL << LINK_RX_PIN;
    pinCfg(GPIOA, LINK_RX_PIN, CFG_OUT_PP);
}

static void systemReset(void) __attribute__((noreturn));
static void systemReset(void)
{
    PFIC->CFGR = NVIC_KEY3 | (1UL << 7);
    for (;;) {}
}

// Clock về HSI 24 MHz (app có thể đang chạy PLL 48 MHz), bật SysTick, cấu hình chân + USART
static void linkBegin(void)
{
    RCC->CFGR0 = 0; // SW = HSI, HPRE = /1
    while (RCC->CFGR0 & RCC_SWS) {}
    RCC->CTLR &= ~RCC_PLLON;
    SysTick->CTLR = 5; // Bật, nguồn HCLK, không ngắt, không tự nạp lại

    RCC->APB2PCENR |= RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC | RCC_APB2Periph_GPIOD |
                      RCC_APB2Periph_AFIO | RCC_APB2Periph_USART1;

    GPIOA->BSHR = 1UL << LINK_RX_PIN; // PA2 input kéo lên (ESP không kéo thì idle HIGH)
    pinCfg(GPIOA, LINK_RX_PIN, CFG_IN_PULL);
    pinCfg(GPIOA, 1, CFG_IN_FLOAT);   // PA1 chung pad pin1 với PD6: thả nổi

    AFIO->PCFR1 = (AFIO->PCFR1 & ~(AFIO_PCFR1_USART1_REMAP | AFIO_PCFR1_USART1_REMAP_1)) | AFIO_PCFR1_USART1_REMAP_1;
    pinCfg(GPIOD, LINK_TX_PIN, CFG_AF_PP);
    USART1->CTLR1 = 0;
    USART1->CTLR2 = 0;
    USART1->CTLR3 = 0;
    USART1->BRR = (HCLK_HZ + CH32_BOOT_BAUD_CH32_TO_ESP / 2) / CH32_BOOT_BAUD_CH32_TO_ESP;
    USART1->CTLR1 = USART_Mode_Tx | CTLR1_UE_Set;
}

// ---------------------------------------------------------------- UART
static void txByte(const uint8_t b)
{
    while (!(USART1->STATR & USART_FLAG_TXE)) {}
    USART1->DATAR = b;
}

// extra: tối đa 4 byte payload thêm sau a0, a1, gửi byte thấp trước
static void txFrame(const uint32_t code, const uint32_t a0, const uint32_t a1, uint32_t extra, const uint32_t extraLen)
{
    uint8_t f[1 + 2 + 4];
    f[0] = (uint8_t)code; f[1] = (uint8_t)a0; f[2] = (uint8_t)a1;
    uint32_t n = 3;
    for (; n < 3 + extraLen; n++, extra >>= 8) f[n] = (uint8_t)extra;
    uint32_t crc = ch32_crc32(f, n);
    txByte(CH32_BOOT_SOF_RSP);
    for (uint32_t i = 0; i < n; i++) txByte(f[i]);
    for (uint32_t i = 0; i < 4; i++, crc >>= 8) txByte((uint8_t)crc);
}

static inline void txAck(const uint32_t cmd, const uint32_t arg) { txFrame(CH32_BOOT_RSP_ACK, cmd, arg, 0, 0); }
static inline void txNak(const uint32_t cmd, const uint32_t err) { txFrame(CH32_BOOT_RSP_NAK, cmd, err, 0, 0); }

static void txReady(const uint32_t reason)
{
    const uint32_t v = APP_HEADER->magic == CH32_APP_MAGIC ? (APP_HEADER->version & 0xFFFFU) : CH32_BOOT_APP_VERSION_UNKNOWN;
    txFrame(CH32_BOOT_RSP_READY, CH32_BOOT_PROTO_VERSION, reason,
            v | ((uint32_t)CH32_PAGE_SIZE << 16) | ((uint32_t)CH32_APP_MAX_PAGES << 24), 4);
}

// Nhận 1 byte bit-bang ở PA2 (19200 8N1), chờ bit start tối đa window tick. -1 nếu không có byte hợp lệ
static int32_t rxByte(const uint32_t window)
{
    const uint32_t t0 = now();
    while ((uint32_t)(now() - t0) < window)
    {
        if (GPIOA->INDR & (1UL << LINK_RX_PIN)) continue;
        const uint32_t ts = now();
        waitTicks(ts, RX_BIT_TICKS / 2);
        if (GPIOA->INDR & (1UL << LINK_RX_PIN)) continue; // Xung nhiễu
        uint32_t b = 0;
        for (uint32_t i = 0; i < 8; i++)
        {
            waitTicks(ts, RX_BIT_TICKS * (i + 1) + RX_BIT_TICKS / 2);
            if (GPIOA->INDR & (1UL << LINK_RX_PIN)) b |= 1U << i;
        }
        waitTicks(ts, RX_BIT_TICKS * 9 + RX_BIT_TICKS / 2);
        if (!(GPIOA->INDR & (1UL << LINK_RX_PIN))) continue; // Thiếu bit stop
        return b;
    }
    return -1;
}

static uint32_t payloadLen(const uint32_t cmd)
{
    if (cmd == CH32_BOOT_CMD_PAGE) return CH32_BOOT_LEN_PAGE;
    if (cmd == CH32_BOOT_CMD_END) return CH32_BOOT_LEN_END;
    if (cmd == CH32_BOOT_CMD_START) return CH32_BOOT_LEN_START;
    return 0; // PING, EXIT; mã lạ cũng đọc như 0 B: CRC khớp thì handle() trả NAK UNKNOWN, không thì NAK FRAME
}

static uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Khung nhận lưu từ byte 2: [2] mã, [3..] payload, rồi CRC. Với PAGE: [3] số trang, [4..67] dữ liệu căn 4 byte (= w[1..16])
#define FRAME_WORDS ((2 + 1 + CH32_BOOT_LEN_PAGE + CH32_BOOT_CRC_LEN + 3) / 4)
typedef union
{
    uint32_t w[FRAME_WORDS];
    uint8_t b[4 * FRAME_WORDS];
} Frame_t;

// Chờ SOF tối đa window tick. Trả 1 nếu có khung đúng CRC; khung hỏng thì tự NAK và trả 0
static uint32_t rxFrame(Frame_t* f, const uint32_t window)
{
    if (rxByte(window) != CH32_BOOT_SOF_REQ) return 0;
    int32_t c = rxByte(CH32_BOOT_BYTE_TIMEOUT_MS * TICKS_PER_MS);
    if (c < 0) return 0;
    uint8_t* const buf = f->b + 2;
    buf[0] = (uint8_t)c;
    const uint32_t len = payloadLen((uint32_t)c);
    for (uint32_t i = 1; i < 1 + len + CH32_BOOT_CRC_LEN; i++)
    {
        c = rxByte(CH32_BOOT_BYTE_TIMEOUT_MS * TICKS_PER_MS);
        if (c < 0) break;
        buf[i] = (uint8_t)c;
    }
    if (c >= 0 && le32(buf + 1 + len) == ch32_crc32(buf, 1 + len)) return 1;
    txNak(buf[0], CH32_BOOT_ERR_FRAME);
    return 0;
}

// ---------------------------------------------------------------- Flash (offset tính từ đầu flash)
static void flashUnlock(void)
{
    FLASH->KEYR = FLASH_KEY1;
    FLASH->KEYR = FLASH_KEY2;
    FLASH->MODEKEYR = FLASH_KEY1;
    FLASH->MODEKEYR = FLASH_KEY2;
}

static void flashWait(void)
{
    while (FLASH->STATR & FLASH_STATR_BSY) {}
}

// Xóa rồi ghi 1 trang 64 B, đọc lại để kiểm. Trả 1 nếu khớp. Không bao giờ được gọi với offset < CH32_APP_OFFSET
static uint32_t flashWritePage(const uint32_t offset, const uint32_t* w)
{
    volatile uint32_t* dst = (volatile uint32_t*)(CH32_FLASH_BASE + offset);
    FLASH->CTLR = CR_PAGE_ER;
    FLASH->ADDR = (uint32_t)dst;
    FLASH->CTLR = CR_STRT_Set | CR_PAGE_ER;
    flashWait();

    FLASH->CTLR = CR_PAGE_PG;
    FLASH->CTLR = CR_BUF_RST | CR_PAGE_PG;
    FLASH->ADDR = (uint32_t)dst;
    flashWait();
    for (uint32_t i = 0; i < CH32_PAGE_SIZE / 4; i++)
    {
        dst[i] = w[i];
        FLASH->CTLR = CR_PAGE_PG | FLASH_CTLR_BUF_LOAD;
        flashWait();
    }
    FLASH->CTLR = CR_PAGE_PG | CR_STRT_Set;
    flashWait();
    FLASH->CTLR = 0;

    for (uint32_t i = 0; i < CH32_PAGE_SIZE / 4; i++)
    {
        if (dst[i] != w[i]) return 0;
    }
    return 1;
}

static uint32_t writeMeta(const uint32_t state, const uint32_t len, const uint32_t crc, const uint32_t ver)
{
    uint32_t w[CH32_PAGE_SIZE / 4];
    for (uint32_t i = 0; i < CH32_PAGE_SIZE / 4; i++) w[i] = 0xFFFFFFFFUL;
    w[CH32_META_WORD_STATE] = state;
    w[CH32_META_WORD_LENGTH] = len;
    w[CH32_META_WORD_CRC] = crc;
    w[CH32_META_WORD_VERSION] = ver;
    return flashWritePage(CH32_META_OFFSET, w);
}

static uint32_t appCrc(const uint32_t len)
{
    return ch32_crc32((const uint8_t*)CH32_APP_ENTRY, len);
}

static uint32_t appValid(void)
{
    const uint32_t state = META[CH32_META_WORD_STATE];
    if (state == CH32_META_ERASED) return APPW[0] != 0xFFFFFFFFUL && APP_HEADER->magic == CH32_APP_MAGIC;
    if (state != CH32_META_VALID) return 0;
    const uint32_t len = META[CH32_META_WORD_LENGTH];
    if (len == 0 || len > CH32_APP_MAX_SIZE) return 0;
    return appCrc(len) == META[CH32_META_WORD_CRC];
}

// ---------------------------------------------------------------- Phiên nạp
#define SESSION_FAIL     0    // Hết giờ hoặc EXIT
#define SESSION_DONE     1    // Ảnh mới đã ghi và kiểm CRC
#define SESSION_CONTINUE 0xFF

static uint32_t lenOk(const uint32_t len)
{
    return len > CH32_APP_HEADER_OFFSET + sizeof(ch32_app_header_t) && len <= CH32_APP_MAX_SIZE;
}

// Xử lý 1 khung hợp lệ. *started: đã ghi dấu UPDATING trong phiên này (điều kiện để PAGE/END được ghi flash)
static uint32_t handle(Frame_t* f, const uint32_t reason, uint32_t* started)
{
    const uint32_t cmd = f->b[2];
    const uint8_t* pl = f->b + 3;
    uint32_t err = CH32_BOOT_ERR_STATE;
    uint32_t arg = 0;

    if (cmd == CH32_BOOT_CMD_PING)
    {
        txReady(reason);
        return SESSION_CONTINUE;
    }
    if (cmd == CH32_BOOT_CMD_EXIT)
    {
        txAck(cmd, 0);
        return SESSION_FAIL;
    }
    if (cmd == CH32_BOOT_CMD_START)
    {
        err = CH32_BOOT_ERR_RANGE;
        const uint32_t len = le32(pl);
        if (lenOk(len))
        {
            // Dấu "đang cập nhật" phải nằm trên flash trước khi xóa trang app đầu tiên
            *started = writeMeta(CH32_META_UPDATING, len, 0xFFFFFFFFUL, 0xFFFFFFFFUL);
            err = *started ? 0 : CH32_BOOT_ERR_FLASH;
        }
    }
    else if (cmd == CH32_BOOT_CMD_PAGE)
    {
        arg = pl[0];
        if (*started)
        {
            err = CH32_BOOT_ERR_RANGE;
            if (arg < CH32_APP_MAX_PAGES)
            {
                err = flashWritePage(CH32_APP_OFFSET + arg * CH32_PAGE_SIZE, f->w + 1) ? 0 : CH32_BOOT_ERR_FLASH;
            }
        }
    }
    else if (cmd == CH32_BOOT_CMD_END)
    {
        const uint32_t len = le32(pl);
        const uint32_t crc = le32(pl + 4);
        if (*started)
        {
            if (!lenOk(len)) err = CH32_BOOT_ERR_RANGE;
            else if (APP_HEADER->magic != CH32_APP_MAGIC) err = CH32_BOOT_ERR_IMAGE;
            else if (appCrc(len) != crc) err = CH32_BOOT_ERR_CRC;
            else if (!writeMeta(CH32_META_VALID, len, crc, APP_HEADER->version)) err = CH32_BOOT_ERR_FLASH;
            else
            {
                txAck(cmd, 0);
                return SESSION_DONE;
            }
        }
    }
    else err = CH32_BOOT_ERR_UNKNOWN;

    if (err) txNak(cmd, err);
    else txAck(cmd, arg);
    return SESSION_CONTINUE;
}

static uint32_t session(const uint32_t reason)
{
    Frame_t f;
    uint32_t started = 0;
    uint32_t contacted = 0;
    uint32_t last = now();
    uint32_t lastReady = last - CH32_BOOT_READY_PERIOD_MS * TICKS_PER_MS;
    flashUnlock();

    for (;;)
    {
        const uint32_t limitMs = contacted ? CH32_BOOT_IDLE_TIMEOUT_MS : CH32_BOOT_CONTACT_TIMEOUT_MS;
        if (now() - last >= limitMs * TICKS_PER_MS) return SESSION_FAIL;
        if (!contacted && now() - lastReady >= CH32_BOOT_READY_PERIOD_MS * TICKS_PER_MS)
        {
            txReady(reason);
            lastReady = now();
        }
        if (!rxFrame(&f, 10 * TICKS_PER_MS)) continue;
        contacted = 1;
        last = now();
        const uint32_t r = handle(&f, reason, &started);
        if (r != SESSION_CONTINUE) return r;
    }
}

// Ngủ standby ~CH32_BOOT_RETRY_SLEEP_S bằng AWU (sự kiện WFE, không ngắt). RAM và GPIO giữ nguyên trong standby.
// Chỉ chạy ở nhánh reset (thanh ghi EXTI/PWR đang ở giá trị reset) nên ghi thẳng, không đọc-sửa-ghi
static void sleepRetry(void)
{
    RCC->APB1PCENR = RCC_APB1Periph_PWR;
    RCC->RSTSCKR |= RCC_LSION;
    while (!(RCC->RSTSCKR & RCC_LSIRDY)) {}
    EXTI->EVENR = AWU_EXTI_LINE;
    EXTI->FTENR = AWU_EXTI_LINE;
    EXTI->INTENR = AWU_EXTI_LINE; // Chỉ để có cờ INTFR: đếm đúng lần thức do AWU (không bật ngắt ở PFIC)
    PWR->AWUPSC = 0xF;            // /61440
    PWR->AWUWR = 63;
    PWR->CTLR = PWR_CTLR_PDDS;
    PFIC->SCTLR |= 1UL << 2;      // SLEEPDEEP -> standby
    SysTick->CTLR = 0;

    for (uint32_t n = 0; n < CH32_BOOT_RETRY_SLEEP_S / AWU_PERIOD_S;)
    {
        EXTI->INTFR = AWU_EXTI_LINE;
        PWR->AWUCSR = 0;
        PWR->AWUCSR = PWR_AWUCSR_AWUEN;
        __WFE();
        if (EXTI->INTFR & AWU_EXTI_LINE) n++;
    }
    PWR->AWUCSR = 0;
}

// requested = 1: app nhảy vào 0x04 (ESP đang bật). 0: reset/cấp nguồn
void updater_main(const uint32_t requested)
{
    if (!requested)
    {
        RCC->APB2PCENR |= RCC_APB2Periph_GPIOC;
        espPower(0); // PC2 thả nổi từ lúc reset tới đây: giữ ESP tắt ngay
        if (appValid()) ((void (*)(void))CH32_APP_ENTRY)();
    }

    // Phiên nạp. App gọi: xong (thành công hay không) đều tắt ESP rồi reset, app hỏng thì nhánh reset lo cứu.
    // Chế độ cứu: thất bại thì ngủ ~30 phút rồi thử lại
    for (;;)
    {
        linkBegin();
        espPower(1);
        if (!requested) delayMs(CH32_BOOT_ESP_BOOT_MS);
        const uint32_t r = session(requested ? CH32_BOOT_REASON_REQUESTED : CH32_BOOT_REASON_RESCUE);
        espOff(); // Chờ byte ACK cuối ra hết rồi mới tắt
        if (requested || r == SESSION_DONE) systemReset();
        sleepRetry();
    }
}
