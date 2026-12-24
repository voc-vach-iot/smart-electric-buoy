#include "ch32fun.h"
#include "ch32v003_delay.h"
#include "ch32v003_gpio.h"
#include "ch32v003_power.h"
#include "ch32v003_debug.h"
#include "user_config.h"
#include "link_protocol.h"

// Bộ đếm logs (RAM giữ trong Standby, tràn thì quay vòng)
typedef struct
{
    uint16_t wake;     // Số lần thức
    uint16_t noAck;    // ESP không trả lời trong thời gian chờ
    uint16_t sendFail; // ESP báo lỗi gửi (0xA2)
    uint16_t floatErr; // Cả 2 phao cùng đóng
    uint8_t lastWake;  // Lý do thức gần nhất: LINK_CH_FLOAT_EMPTY/FULL, 0 = chưa có
} LogCounters_t;

static LogCounters_t logs;

// ------------------------------------------------------------------------
// [SỬA ĐỔI]: Tạo cấu hình đánh thức (Wakeup) theo chuẩn thư viện ch32v003_power
// ------------------------------------------------------------------------
static const POWER_WakeupPin_t wakeupPins[] = {
    {PIN_PUMP_EMPTY, POWER_WAKEUP_RISING}, // Thay thế WAKEUP_RISING bằng hằng số POWER_WAKEUP_RISING
    {PIN_PUMP_FULL, POWER_WAKEUP_RISING}
};

static const POWER_WakeupConfiguration_t wakeupConfig = {
    .pins = wakeupPins,
    .pinCount = 2,
    .timeoutMs = 0 // Bằng 0: Chỉ thức khi phao kích hoạt, không dùng hẹn giờ
};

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

        // Thấy cạnh xuống: kiểm lại giữa bit start, nếu đã lên HIGH là xung nhiễu (vd GPIO0 nhấp nháy lúc boot)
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
    //    (PC1/PC4 ANALOG thì phao không đánh thức được; PA2 thả nổi thì ESP vào chế độ nạp do GPIO0 LOW).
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
    FLOAT_STATE_BOTH      // Cả 2 phao cùng đóng: lỗi phao (không phải cạn), coi như NONE
} FloatState_t;

// Trạng thái đã gửi gần nhất (RAM được giữ trong Standby), NONE = chưa gửi lần nào
static FloatState_t lastSentState = FLOAT_STATE_NONE;

static FloatState_t readFloatRaw()
{
    const uint8_t e = digitalRead(PIN_PUMP_EMPTY) == FLOAT_ACTIVE;
    const uint8_t f = digitalRead(PIN_PUMP_FULL) == FLOAT_ACTIVE;
    if (e && f) return FLOAT_STATE_BOTH;
    if (e) return FLOAT_STATE_EMPTY;
    if (f) return FLOAT_STATE_FULL;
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
            if (state == FLOAT_STATE_BOTH)
            {
                logs.floatErr++; // TODO: chế độ logs (softAP) báo lỗi phao
                return FLOAT_STATE_NONE;
            }
            return state;
        }
    }
    return FLOAT_STATE_NONE;
}

// Cấp nguồn ESP, lặp khung UART tới khi ESP trả lời, chờ 0xA1/0xA2 rồi ngắt nguồn ESP
static void sendStateToEsp(const FloatState_t state)
{
    const uint8_t code = state == FLOAT_STATE_EMPTY ? LINK_CH_FLOAT_EMPTY : LINK_CH_FLOAT_FULL;
    logs.lastWake = code;
    printf("-> [LOG]: Gui trang thai %d qua UART\r\n", code);

    // [BƯỚC 1]: ĐÁNH THỨC ESP-01S (cấp nguồn). PD6 đang LOW, PA2 làm input kéo lên (ESP không kéo thì idle HIGH)
    pinMode(PIN_ESP_ACK_WAIT, INPUT_PULLUP);
    digitalWrite(PIN_ESP_POWER, ESP_POWER_ON);
    // GPIO0 của ESP8266 tự nhấp nháy LOW trong lúc boot (~36-95 ms), ESP cũng chưa mở Serial: chưa gửi/nghe gì
    delayMs(ESP_BOOT_IGNORE_MS);

    // [BƯỚC 2]: Lặp khung mỗi ~5 ms tới khi ESP trả 0xA0 (CH32 không biết lúc nào ESP mở Serial xong nên lặp là cách chắc nhất).
    // Sau đó chờ 0xA1/0xA2. Timeout tính từ lúc cấp nguồn; 0xA3 gia hạn.
    linkTxBegin();
    uint32_t limit_ms = ESP_REPLY_TIMEOUT_MS;
    uint32_t elapsed_ms = ESP_BOOT_IGNORE_MS;
    uint8_t gotAck = 0;
    uint8_t replied = 0; // Đã nghe được byte hợp lệ nào từ ESP chưa
    int8_t result = 0;   // 1 xong, -1 lỗi gửi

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

        switch (r)
        {
        case LINK_ESP_GOT: gotAck = 1; replied = 1; break;
        case LINK_ESP_DONE: result = 1; replied = 1; break;
        case LINK_ESP_SEND_FAIL: result = -1; replied = 1; break;
        case LINK_ESP_OTA_HOLD:
            gotAck = 1; replied = 1;
            limit_ms = elapsed_ms + ESP_OTA_TIMEOUT_MS;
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
    pinMode(PIN_ESP_ACK_WAIT, OUTPUT); // Khóa chân PA2 ở OUTPUT LOW để bảo vệ Bootrom (GPIO0 không bị kéo lên khi ESP bật lại)
    digitalWrite(PIN_ESP_ACK_WAIT, LOW);
    printf("-> [LOG]: Da ngat nguon ESP.\r\n");
}

static void loop()
{
    // Đảm bảo ngắt nguồn ESP trước khi đi ngủ
    digitalWrite(PIN_ESP_POWER, ESP_POWER_OFF);

    printf("-> [LOG]: Chuan bi chim vao Sleep...\r\n");
    delayMs(5);

    // Trở kéo xuống nội (~45k) chỉ cần cho chân phao đang LOW (thả nổi khi phao hở, chờ cạnh lên).
    // Chân đang HIGH đã bị phao nối cứng lên 3.3V: để kéo xuống thì ~73µA chảy qua trở nội suốt lúc ngủ.
    pinMode(PIN_PUMP_FULL, digitalRead(PIN_PUMP_FULL) == HIGH ? INPUT : INPUT_PULLDOWN);
    pinMode(PIN_PUMP_EMPTY, digitalRead(PIN_PUMP_EMPTY) == HIGH ? INPUT : INPUT_PULLDOWN);

    // Standby (~8-10uA), thức dậy chạy tiếp dòng dưới (RAM được giữ nguyên)
    powerStandby();

    printf("\r\n===============================================\r\n");
    logs.wake++;

    // Gửi tới khi trạng thái phao thật khớp với lần gửi gần nhất: phao đổi trạng thái trong lúc đang gửi
    // sẽ không còn cạnh lên nào đánh thức nữa (powerStandby xóa cờ EXTI), nên phải đọc lại trước khi ngủ
    for (uint8_t sends = 0; sends < FLOAT_MAX_SENDS; sends++)
    {
        const FloatState_t state = readFloatStable();
        printf("-> [LOG]: Trang thai phao on dinh: %d (da gui: %d)\r\n", state, lastSentState);

        if (state == FLOAT_STATE_NONE)
        {
            printf("-> [LOG]: CANH BAO -> Nhieu hoac phao chua on dinh, bo qua.\r\n");
            break;
        }
        if (state == lastSentState) break;

        sendStateToEsp(state);
        lastSentState = state;
    }

    printf("===============================================\r\n\r\n");
    delayMs(5);
}

int main()
{
    SystemInit();
    delayMs(1000); // Chờ nạp code & ổn định
    setup();
    while (1)
    {
        loop();
    }
}
