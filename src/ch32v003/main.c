#include "ch32fun.h"
#include "ch32v003_delay.h"
#include "ch32v003_gpio.h"
#include "ch32v003_power.h"
#include "ch32v003_debug.h"
#include "user_config.h"
#include "link_protocol.h"
#include "ch32_boot_protocol.h"

// Đầu ảnh app (src/ch32v003_app/app_header.c): phiên bản báo ESP lấy đúng giá trị updater thấy
extern const ch32_app_header_t ch32AppHeader;

// Bộ đếm logs (RAM giữ trong Standby, tràn thì quay vòng)
typedef struct
{
    uint16_t wake;     // Số lần thức
    uint16_t noAck;    // ESP không trả lời trong thời gian chờ
    uint16_t sendFail; // ESP báo lỗi gửi (0xA2)
    uint16_t floatErr; // Cả 2 phao cùng đóng >= FLOAT_ERR_HOLD_MS
    uint8_t lastWake;  // Lý do thức gần nhất: LINK_CH_FLOAT_EMPTY/FULL/LINK_CH_MODE_LOGS/LINK_CH_BOOT_REPORT, 0 = chưa có
} LogCounters_t;

static LogCounters_t logs;

// ------------------------------------------------------------------------
// [SỬA ĐỔI]: Tạo cấu hình đánh thức (Wakeup) theo chuẩn thư viện ch32v003_power
// ------------------------------------------------------------------------
static const POWER_WakeupPin_t wakeupPins[] = {
    {PIN_PUMP_EMPTY, POWER_WAKEUP_RISING}, // Thay thế WAKEUP_RISING bằng hằng số POWER_WAKEUP_RISING
    {PIN_PUMP_FULL, POWER_WAKEUP_RISING}
};

// Luôn thức bằng chân phao; timeoutMs do loop() đặt (xem sleepTimeoutMs), nguồn nào tới trước thì thức trước:
// - 0: chỉ thức khi phao kích hoạt, không dùng hẹn giờ
// - Đang lỗi phao (cả 2 cùng HIGH lúc ngủ): không chân nào có kéo xuống nên khi phao hở ra sẽ không có cạnh lên
//   đánh thức. Ngủ kèm hẹn giờ FLOAT_ERR_RECHECK_MS để thức kiểm lại định kỳ.
// - Đang chờ gửi lại (gửi trạng thái phao hỏng): hẹn giờ theo SEND_RETRY_MINUTES
static POWER_WakeupConfiguration_t wakeupConfig = {
    .pins = wakeupPins,
    .pinCount = 2,
    .timeoutMs = 0
};

// Lịch gửi lại khi gửi trạng thái phao hỏng (phút), mốc cuối lặp mãi
static const uint8_t sendRetryMinutes[] = SEND_RETRY_MINUTES;
#define SEND_RETRY_STEPS ((uint8_t)(sizeof(sendRetryMinutes) / sizeof(sendRetryMinutes[0])))

// 0 = không chờ gửi lại; k > 0 = trạng thái phao chưa gửi được, ngủ hẹn giờ sendRetryMinutes[k - 1] rồi gửi lại
static uint8_t sendRetryStep = 0;

// ------------------------------------------------------------------------
// UART với ESP. TX: USART1 phần cứng, remap-2 (AFIO_PCFR1: USART1_RM[1:0] = 10 -> TX = PD6, RX = PD5).
// Xác nhận: ch32v003_gpio_pins.h (MCU_UART_TX_REMAP2 = PD6, J4M6 pin 1) và ch32v003hw.h (bit 21 = USART1_REMAP_1).
// Không dùng RX phần cứng (PD5 chung chân SWIO).
// ------------------------------------------------------------------------
static void linkTxIdleLow()
{
    USART1->CTLR1 = 0;
    pinMode(PIN_LINK_TX, OUTPUT);
    digitalWrite(PIN_LINK_TX, LOW); // Giữ LOW khi ESP tắt nguồn để không rò ngược vào chân RX của ESP
}

static void linkTxBegin()
{
    RCC->APB2PCENR |= RCC_APB2Periph_GPIOD | RCC_APB2Periph_AFIO | RCC_APB2Periph_USART1;
    AFIO->PCFR1 = (AFIO->PCFR1 & ~(AFIO_PCFR1_USART1_REMAP | AFIO_PCFR1_USART1_REMAP_1)) | AFIO_PCFR1_USART1_REMAP_1;
    GPIOD->CFGLR = (GPIOD->CFGLR & ~(0xFu << (4 * LINK_TX_PD_BIT))) |
                   (((GPIO_Speed_10MHz) | GPIO_CNF_OUT_PP_AF) << (4 * LINK_TX_PD_BIT));
    USART1->CTLR1 = USART_WordLength_8b | USART_Parity_No | USART_Mode_Tx;
    USART1->CTLR2 = USART_StopBits_1;
    USART1->CTLR3 = USART_HardwareFlowControl_None;
    USART1->BRR = (FUNCONF_SYSTEM_CORE_CLOCK + LINK_BAUD_CH32_TO_ESP / 2) / LINK_BAUD_CH32_TO_ESP;
    USART1->CTLR1 |= CTLR1_UE_Set;
}

static void linkTxByte(const uint8_t b)
{
    while (!(USART1->STATR & USART_FLAG_TXE)) {}
    USART1->DATAR = b;
}

static void linkTxFlush()
{
    while (!(USART1->STATR & USART_FLAG_TC)) {}
}

static void linkSendFrame(const uint8_t state)
{
    uint8_t f[LINK_FRAME_LEN];
    f[0] = state;
    f[1] = LINK_CH_LOGS;
    f[2] = (uint8_t)logs.wake;      f[3] = (uint8_t)(logs.wake >> 8);
    f[4] = (uint8_t)logs.noAck;     f[5] = (uint8_t)(logs.noAck >> 8);
    f[6] = (uint8_t)logs.sendFail;  f[7] = (uint8_t)(logs.sendFail >> 8);
    f[8] = (uint8_t)logs.floatErr;  f[9] = (uint8_t)(logs.floatErr >> 8);
    f[10] = logs.lastWake;
    f[11] = (uint8_t)ch32AppHeader.version;
    f[LINK_FRAME_LEN - 1] = link_xor(f, LINK_FRAME_LEN - 1);
    for (uint8_t i = 0; i < LINK_FRAME_LEN; i++) linkTxByte(f[i]);
    linkTxFlush();
}

// RX bit-bang ở PA2 (19200 8N1), dùng SysTick (đếm theo HCLK) làm mốc thời gian.
// Chờ tối đa window_us để thấy bit start; thấy thì lấy mẫu giữa mỗi bit. Trả -1 nếu không có byte hợp lệ.
#define RX_BIT_TICKS ((DELAY_US_TIME * 1000000UL) / LINK_BAUD_ESP_TO_CH32)

static void waitUntil(const uint32_t target)
{
    while ((int32_t)(SysTick->CNT - target) < 0) {}
}

static int16_t linkRxByte(const uint32_t window_us)
{
    const uint32_t t0 = SysTick->CNT;
    const uint32_t window = window_us * DELAY_US_TIME;
    while ((uint32_t)(SysTick->CNT - t0) < window)
    {
        if (GPIOA->INDR & (1u << LINK_RX_PA_BIT)) continue;

        // Thấy cạnh xuống: kiểm lại giữa bit start, nếu đã lên HIGH là xung nhiễu
        const uint32_t ts = SysTick->CNT;
        waitUntil(ts + RX_BIT_TICKS / 2);
        if (GPIOA->INDR & (1u << LINK_RX_PA_BIT)) continue;

        uint8_t b = 0;
        for (uint8_t i = 0; i < 8; i++)
        {
            waitUntil(ts + RX_BIT_TICKS * (i + 1) + RX_BIT_TICKS / 2);
            if (GPIOA->INDR & (1u << LINK_RX_PA_BIT)) b |= (uint8_t)(1u << i);
        }
        waitUntil(ts + RX_BIT_TICKS * 9 + RX_BIT_TICKS / 2);
        if (!(GPIOA->INDR & (1u << LINK_RX_PA_BIT))) continue; // Thiếu bit stop: bỏ
        return b;
    }
    return -1;
}

static void setup()
{
    // 0. Pad không đưa ra chân của J4M6 (SOP8) để mặc định Input thả nổi -> dẫn xuyên khi Standby (~60µA).
    //    Chỉ đặt ANALOG các pad này; KHÔNG đụng PA1/PA2/PC1/PC2/PC4/PD1 và pad nối chung PD4/PD5/PD6
    //    (PC1/PC4 ANALOG thì phao không đánh thức được; PA2 nối GPIO2 của ESP, phải HIGH lúc ESP boot).
    static const uint8_t unbondedC[] = {0, 3, 5, 6, 7};
    static const uint8_t unbondedD[] = {0, 2, 3, 7};
    for (uint8_t i = 0; i < sizeof(unbondedC); i++) pinModePort(GPIOC, unbondedC[i], ANALOG);
    for (uint8_t i = 0; i < sizeof(unbondedD); i++) pinModePort(GPIOD, unbondedD[i], ANALOG);

    // 1. Chân Phao FULL và EMPTY cấu hình INPUT
    pinMode(PIN_PUMP_FULL, INPUT);
    pinMode(PIN_PUMP_EMPTY, INPUT);

    // 2. Pin 1: pad PA1 để Input thả nổi (tránh tranh chấp với PD6), PD6 là TX sang RX của ESP, mặc định LOW
    pinMode(PIN_LINK_TX_PA1, INPUT);
    linkTxIdleLow();

    // 3. Chân Điều khiển nguồn cho ESP (Pin 6) làm Output
    pinMode(PIN_ESP_POWER, OUTPUT);
    digitalWrite(PIN_ESP_POWER, ESP_POWER_OFF); // Mặc định ngắt nguồn ESP

    // 4. [SỬA ĐỔI]: Gọi hàm đăng ký Wakeup Pin của thư viện
    powerConfigureWakeup(&wakeupConfig);

    printf("\r\n--- CH32V003 POWER MANAGER INIT SUCCESS ---\r\n");
}

typedef enum
{
    FLOAT_STATE_NONE = 0, // Chưa ổn định hoặc cả 2 phao đều không đóng
    FLOAT_STATE_EMPTY,    // Phao cạn đóng -> BẬT BƠM
    FLOAT_STATE_FULL,     // Phao đầy đóng -> TẮT BƠM
    FLOAT_STATE_BOTH,     // Cả 2 phao cùng đóng (chỉ là trạng thái thô, xem measureBothHold)
    FLOAT_STATE_LOGS,     // Nối tắt 2 chân phao LOGS_HOLD_MIN_MS..FLOAT_ERR_HOLD_MS rồi thả: chế độ logs
    FLOAT_STATE_BOOT      // App vừa khởi động (nạp/thay pin/sụt nguồn): chỉ báo phiên bản/VCC/logs, không đổi bơm
} FloatState_t;

// Trạng thái đã gửi gần nhất (RAM được giữ trong Standby), NONE = chưa gửi lần nào
static FloatState_t lastSentState = FLOAT_STATE_NONE;

// 1 = đã báo lỗi phao và cả 2 phao vẫn đóng: thức theo hẹn giờ chỉ kiểm lại, không đếm lại
static uint8_t floatErrLatched = 0;

static FloatState_t readFloatRaw()
{
    const uint8_t e = digitalRead(PIN_PUMP_EMPTY) == FLOAT_ACTIVE;
    const uint8_t f = digitalRead(PIN_PUMP_FULL) == FLOAT_ACTIVE;
    if (e && f) return FLOAT_STATE_BOTH;
    if (e) return FLOAT_STATE_EMPTY;
    if (f) return FLOAT_STATE_FULL;
    return FLOAT_STATE_NONE;
}

// Cả 2 phao đã đóng liên tục held_ms. Đo tiếp tới khi thả (hở liên tục FLOAT_STABLE_MS, chớp hở ngắn hơn coi như dội):
// thả trước LOGS_HOLD_MIN_MS -> NONE (dội); thả trong [LOGS_HOLD_MIN_MS, FLOAT_ERR_HOLD_MS) -> LOGS;
// đóng tới FLOAT_ERR_HOLD_MS -> lỗi phao, trả NONE (không bật ESP). Mốc thời gian là lần cuối còn thấy đóng cả hai.
static FloatState_t measureBothHold(const uint16_t held_ms)
{
    uint16_t t = held_ms;        // Thời gian đã trôi tính từ lúc bắt đầu đóng cả hai
    uint16_t lastBoth = held_ms; // Lần cuối còn thấy đóng cả hai
    while (lastBoth < FLOAT_ERR_HOLD_MS)
    {
        delayMs(1);
        t++;
        if (readFloatRaw() == FLOAT_STATE_BOTH)
        {
            lastBoth = t;
        }
        else if ((uint16_t)(t - lastBoth) >= FLOAT_STABLE_MS)
        {
            printf("-> [LOG]: Noi tat 2 phao %d ms\r\n", (int)lastBoth);
            return lastBoth >= LOGS_HOLD_MIN_MS ? FLOAT_STATE_LOGS : FLOAT_STATE_NONE;
        }
    }
    logs.floatErr++;
    floatErrLatched = 1;
    printf("-> [LOG]: LOI PHAO: ca 2 phao dong >= %d ms\r\n", FLOAT_ERR_HOLD_MS);
    return FLOAT_STATE_NONE;
}

// Chỉ chốt khi trạng thái giữ nguyên FLOAT_STABLE_MS liên tục, tránh đọc lúc phao còn đang di chuyển/dội
static FloatState_t readFloatStable()
{
    FloatState_t state = readFloatRaw();
    uint16_t stable_ms = 0;

    for (uint16_t elapsed_ms = 0; elapsed_ms < FLOAT_SETTLE_TIMEOUT_MS; elapsed_ms++)
    {
        delayMs(1);
        const FloatState_t now = readFloatRaw();
        if (now != state)
        {
            state = now;
            stable_ms = 0;
        }
        else if (++stable_ms >= FLOAT_STABLE_MS)
        {
            if (state == FLOAT_STATE_BOTH) return measureBothHold(stable_ms);
            return state;
        }
    }
    return FLOAT_STATE_NONE;
}

// Số lần ESP tự khởi động lại (0xA5) trong lần thức hiện tại, loop() đặt lại khi thức
static uint8_t espRebootsThisWake = 0;

static uint8_t floatCode(const FloatState_t state)
{
    return state == FLOAT_STATE_EMPTY ? LINK_CH_FLOAT_EMPTY
         : state == FLOAT_STATE_FULL  ? LINK_CH_FLOAT_FULL
         : state == FLOAT_STATE_BOOT  ? LINK_CH_BOOT_REPORT
                                      : LINK_CH_MODE_LOGS;
}

// Giữ nguồn ESP, không nghe PA2 (ESP đang reset mềm: ROM + eboot in log 74880 ra GPIO2, eboot chép ảnh mới)
static void waitEspRebootQuiet()
{
    for (uint32_t t = 0; t < ESP_REBOOT_QUIET_MS; t += 100) delayMs(100);
}

// Cấp nguồn ESP, lặp khung UART tới khi ESP trả lời, chờ 0xA1/0xA2 rồi ngắt nguồn ESP.
// Chế độ logs: ESP phát softAP và gửi 0xA3 định kỳ để giữ nguồn, xong thì trả 0xA1.
// 0xA5 (sender vừa OTA xong, tự reset mềm để eboot chép ảnh): giữ nguồn, im ESP_REBOOT_QUIET_MS, đọc lại phao rồi lặp khung lại.
// Trả trạng thái phao đã gửi thật (có thể khác state nếu phao đổi trong lúc ESP khởi động lại),
// FLOAT_STATE_NONE nếu gửi hỏng (ESP báo 0xA2 hoặc không trả lời)
static FloatState_t sendStateToEsp(FloatState_t state)
{
    uint8_t code = floatCode(state);
    // Chế độ logs gửi lý do thức của lần trước (để trang logs còn ý nghĩa), ghi 0x03 sau khi xong.
    // Tin khởi động ghi 0x05 ngay (trang logs hiện "Khởi động")
    if (code != LINK_CH_MODE_LOGS) logs.lastWake = code;
    printf("-> [LOG]: Gui trang thai %d qua UART\r\n", code);

    // [BƯỚC 1]: ĐÁNH THỨC ESP-01S (cấp nguồn). PD6 đang LOW, PA2 làm input kéo lên (ESP không kéo thì idle HIGH)
    pinMode(PIN_ESP_ACK_WAIT, INPUT_PULLUP);
    digitalWrite(PIN_ESP_POWER, ESP_POWER_ON);
    // ROM ESP8266 in log boot ra cả GPIO2 (U1TXD, 74880 baud) trong vài chục ms đầu, ESP cũng chưa mở Serial: chưa gửi/nghe gì
    delayMs(ESP_BOOT_IGNORE_MS);

    // [BƯỚC 2]: Lặp khung mỗi ~5 ms tới khi ESP trả 0xA0 (CH32 không biết lúc nào ESP mở Serial xong nên lặp là cách chắc nhất).
    // Sau đó chờ 0xA1/0xA2. Timeout tính từ lúc cấp nguồn; 0xA3 gia hạn.
    linkTxBegin();
    uint32_t limit_ms = ESP_REPLY_TIMEOUT_MS;
    uint32_t elapsed_ms = ESP_BOOT_IGNORE_MS;
    uint8_t gotAck = 0;
    uint8_t replied = 0;     // Đã nghe được byte hợp lệ nào từ ESP chưa
    int8_t result = 0;       // 1 xong, -1 lỗi gửi
    uint8_t afterReboot = 0; // Đang ở pha sau 0xA5: mọi lệnh phải tới 2 lần liền
    // Lệnh cần xác nhận (0xA4, 0xA5, và mọi lệnh ở pha sau 0xA5) phải tới 2 lần liền, không xen byte khác, cách nhau
    // <= ESP_CMD_CONFIRM_MS. ESP reset (crash/WDT/0xA5) thì ROM in log 74880 ra GPIO2, đọc ở 19200 ra byte bất kỳ
    int16_t pendCode = -1;
    uint32_t pendAt = 0;

    while (elapsed_ms < limit_ms && result == 0)
    {
        int16_t r;
        if (!gotAck)
        {
            linkSendFrame(code);
            r = linkRxByte(LINK_FRAME_PERIOD_US - 1100); // ~1.1 ms đã dành cho khung; còn lại nghe
            elapsed_ms += LINK_FRAME_PERIOD_US / 1000;
        }
        else
        {
            r = linkRxByte(1000);
            elapsed_ms += 1;
        }
        if (r < 0) continue;

        if (afterReboot || r == LINK_ESP_CH32_UPDATE || r == LINK_ESP_REBOOT)
        {
            if (pendCode != r || elapsed_ms - pendAt > ESP_CMD_CONFIRM_MS)
            {
                pendCode = r;
                pendAt = elapsed_ms;
                continue;
            }
        }
        pendCode = -1;

        switch (r)
        {
        case LINK_ESP_GOT: gotAck = 1; replied = 1; break;
        case LINK_ESP_DONE: result = 1; replied = 1; break;
        case LINK_ESP_SEND_FAIL: result = -1; replied = 1; break;
        case LINK_ESP_OTA_HOLD:
            gotAck = 1; replied = 1;
            limit_ms = elapsed_ms + ESP_OTA_TIMEOUT_MS;
            break;
        case LINK_ESP_CH32_UPDATE:
            // ESP đã tải xong ch32.bin: chuyển sang updater, giữ nguồn ESP. Chip chưa nạp updater (không có magic) thì bỏ qua,
            // ESP không thấy READY sẽ trả 0xA2. Updater luôn reset khi xong nên không quay lại đây
            if (*(volatile const uint32_t*)CH32_BOOT_MAGIC_ADDR == CH32_BOOT_UPDATER_MAGIC)
            {
                printf("-> [LOG]: Chuyen sang updater\r\n");
                linkTxFlush();
                __disable_irq();
                ((void (*)(void))CH32_BOOT_UPDATE_ENTRY)();
            }
            break;
        case LINK_ESP_REBOOT:
            // ESP đã reset mềm, eboot có thể đang chép ảnh: TUYỆT ĐỐI không cắt nguồn trước khi hết quãng im
            replied = 1;
            printf("-> [LOG]: ESP tu khoi dong lai (OTA sender)\r\n");
            waitEspRebootQuiet();
            if (espRebootsThisWake >= ESP_REBOOT_MAX_PER_WAKE)
            {
                result = 1; // Đã khởi động lại đủ số lần: eboot xong rồi mới cắt, bản mới báo ở lần thức sau
                break;
            }
            espRebootsThisWake++;
            afterReboot = 1;
            gotAck = 0;
            elapsed_ms = 0;
            limit_ms = ESP_REBOOT_TIMEOUT_MS - ESP_REBOOT_QUIET_MS; // Tổng ESP_REBOOT_TIMEOUT_MS tính từ 0xA5
            // Chỉ tin trạng thái phao mới đọc lại phao; tin logs/khởi động giữ nguyên mã
            if (code == LINK_CH_FLOAT_EMPTY || code == LINK_CH_FLOAT_FULL)
            {
                const FloatState_t now = readFloatStable();
                if (now == FLOAT_STATE_EMPTY || now == FLOAT_STATE_FULL)
                {
                    state = now;
                    code = floatCode(now);
                    logs.lastWake = code;
                }
            }
            break;
        default: break;
        }
    }

    if (result > 0)
    {
        printf("-> [SUCCESS]: ESP xong sau %d ms\r\n", (int)elapsed_ms);
    }
    else if (result < 0)
    {
        logs.sendFail++;
        printf("-> [FAIL]: ESP bao loi gui sau %d ms\r\n", (int)elapsed_ms);
    }
    else
    {
        logs.noAck++;
        printf("-> [TIMEOUT ERROR]: ESP khong tra loi (replied=%d). Cuong che ngat nguon.\r\n", replied);
    }

    // [BƯỚC 3]: TẮT NGUỒN ESP
    digitalWrite(PIN_ESP_POWER, ESP_POWER_OFF);
    linkTxIdleLow(); // PD6 về LOW
    pinMode(PIN_ESP_ACK_WAIT, OUTPUT); // ESP tắt: khóa PA2 ở LOW (không thả nổi, không cấp ngược qua GPIO2). Bật lại thì về INPUT_PULLUP trước
    digitalWrite(PIN_ESP_ACK_WAIT, LOW);
    if (code == LINK_CH_MODE_LOGS) logs.lastWake = code;
    printf("-> [LOG]: Da ngat nguon ESP.\r\n");
    return result > 0 ? state : FLOAT_STATE_NONE;
}

// Gửi trạng thái phao EMPTY/FULL. Được thì ghi lastSentState, xóa lịch gửi lại; hỏng thì giữ lastSentState,
// tiến tới mốc gửi lại kế tiếp (kẹt ở mốc cuối). Trả 1 nếu gửi được
static uint8_t sendFloatState(const FloatState_t state)
{
    const FloatState_t sent = sendStateToEsp(state);
    if (sent != FLOAT_STATE_NONE)
    {
        lastSentState = sent;
        sendRetryStep = 0;
        return 1;
    }
    if (sendRetryStep < SEND_RETRY_STEPS) sendRetryStep++;
    printf("-> [LOG]: Hen gui lai sau %d phut\r\n", sendRetryMinutes[sendRetryStep - 1]);
    return 0;
}

// Gửi tới khi trạng thái phao thật khớp với lần gửi gần nhất: phao đổi trạng thái trong lúc đang gửi
// sẽ không còn cạnh lên nào đánh thức nữa (powerStandby xóa cờ EXTI), nên phải đọc lại trước khi ngủ
static void sendFloatUntilSettled(const uint8_t maxSends)
{
    for (uint8_t sends = 0; sends < maxSends; sends++)
    {
        const FloatState_t state = readFloatStable();
        printf("-> [LOG]: Trang thai phao on dinh: %d (da gui: %d)\r\n", state, lastSentState);

        if (state == FLOAT_STATE_NONE)
        {
            printf("-> [LOG]: CANH BAO -> Nhieu hoac phao chua on dinh, bo qua.\r\n");
            break;
        }
        if (state == FLOAT_STATE_LOGS)
        {
            // Chế độ logs: không đổi bơm, không tính là trạng thái phao đã gửi; đọc lại phao sau khi xong
            sendStateToEsp(state);
            continue;
        }
        if (state == lastSentState)
        {
            sendRetryStep = 0; // Phao đã về đúng trạng thái receiver đang biết: không còn gì phải gửi lại
            break;
        }

        // Hỏng thì thôi, chờ hẹn giờ gửi lại (gửi lại ngay thường cũng hỏng vì receiver đang bận/mất điện)
        if (!sendFloatState(state)) break;
    }
}

static void loop()
{
    // Đảm bảo ngắt nguồn ESP trước khi đi ngủ
    digitalWrite(PIN_ESP_POWER, ESP_POWER_OFF);

    printf("-> [LOG]: Chuan bi chim vao Sleep...\r\n");
    delayMs(5);

    // Hẹn giờ thức (xem wakeupConfig): lỗi phao ưu tiên (giữ như cũ), hết lỗi phao mà còn chờ gửi lại thì dùng lịch
    // gửi lại; chỉ cấu hình lại khi đổi. setup() đã cấu hình timeoutMs = 0
    const uint32_t timeoutMs = floatErrLatched ? FLOAT_ERR_RECHECK_MS
                             : sendRetryStep  ? (uint32_t)sendRetryMinutes[sendRetryStep - 1] * 60000UL
                                              : 0;
    if (wakeupConfig.timeoutMs != timeoutMs)
    {
        wakeupConfig.timeoutMs = timeoutMs;
        powerConfigureWakeup(&wakeupConfig);
    }

    // Trạng thái phao lúc đi ngủ, để đoán thức do hẹn giờ gửi lại (thư viện không báo nguồn đánh thức)
    const FloatState_t beforeSleep = readFloatRaw();

    // Trở kéo xuống nội (~45k) chỉ cần cho chân phao đang LOW (thả nổi khi phao hở, chờ cạnh lên).
    // Chân đang HIGH đã bị phao nối cứng lên 3.3V: để kéo xuống thì ~73µA chảy qua trở nội suốt lúc ngủ.
    pinMode(PIN_PUMP_FULL, digitalRead(PIN_PUMP_FULL) == HIGH ? INPUT : INPUT_PULLDOWN);
    pinMode(PIN_PUMP_EMPTY, digitalRead(PIN_PUMP_EMPTY) == HIGH ? INPUT : INPUT_PULLDOWN);

    // Standby (~8-10uA), thức dậy chạy tiếp dòng dưới (RAM được giữ nguyên)
    powerStandby();

    // Chân ngủ ở INPUT (đang HIGH) có thể đã hở và thả nổi: bật kéo xuống cả 2 để đọc đúng lúc thức
    pinMode(PIN_PUMP_FULL, INPUT_PULLDOWN);
    pinMode(PIN_PUMP_EMPTY, INPUT_PULLDOWN);
    delayMs(1);

    // Thức do hẹn giờ gửi lại (chân chỉ đánh thức khi có cạnh lên, tức phao đã đổi): không đếm lần thức,
    // vẫn đọc phao ổn định và gửi nếu khác lastSentState. Chân dội rồi về như cũ cũng tính như hẹn giờ, không sao
    const uint8_t retryWake = !floatErrLatched && sendRetryStep && readFloatRaw() == beforeSleep;
    if (floatErrLatched)
    {
        // Thức do hẹn giờ kiểm lại: vẫn đóng cả hai thì ngủ tiếp, không đếm lần thức
        if (readFloatRaw() == FLOAT_STATE_BOTH) return;
        floatErrLatched = 0;
    }

    printf("\r\n===============================================\r\n");
    if (retryWake)
        printf("-> [LOG]: Thuc de gui lai\r\n");
    else
        logs.wake++;
    espRebootsThisWake = 0;

    sendFloatUntilSettled(FLOAT_MAX_SENDS);

    printf("===============================================\r\n\r\n");
    delayMs(5);
}

int main()
{
    SystemInit();
    delayMs(1000); // Chờ nạp code & ổn định
    setup();
    // Báo một lần mỗi khi app khởi động (sau nạp, thay pin, sụt nguồn) để receiver biết ngay phiên bản/VCC/logs,
    // không phải chờ phao đổi trạng thái. Lúc nạp có thể đã lỡ một lần phao cạn/đầy: phao đang cạn/đầy thì gửi như
    // tin thường (receiver điều khiển bơm theo phao). Còn lại (phao giữa chừng, nối tắt, lỗi phao) gửi tin chỉ báo 0x05,
    // không vào chế độ logs, lastSentState giữ NONE; lỗi phao (floatErrLatched) để loop() xử lý như cũ.
    // Không tăng logs.wake (chỉ đếm lần thức từ Standby). Sender vẫn có thể ra lệnh OTA (0xA4/0xA5) trong lần này
    pinMode(PIN_PUMP_FULL, INPUT_PULLDOWN); // Như lúc thức trong loop(): phao hở thì chân thả nổi
    pinMode(PIN_PUMP_EMPTY, INPUT_PULLDOWN);
    delayMs(1);
    const FloatState_t state = readFloatStable();
    printf("-> [LOG]: Khoi dong, trang thai phao: %d\r\n", state);
    // Gửi phao cạn/đầy hỏng: giữ lastSentState, hẹn gửi lại (sendFloatState); tin chỉ báo hỏng thì thôi, không gửi lại
    uint8_t sentOk = 1;
    if (state == FLOAT_STATE_EMPTY || state == FLOAT_STATE_FULL)
        sentOk = sendFloatState(state);
    else
        sendStateToEsp(FLOAT_STATE_BOOT);
    // Phao có thể đổi trong lúc đang gửi (nhất là khi có OTA): đọc lại như sau mỗi lần thức. Hỏng thì chờ hẹn giờ
    if (sentOk) sendFloatUntilSettled(FLOAT_MAX_SENDS - 1);
    while (1)
    {
        loop();
    }
}
