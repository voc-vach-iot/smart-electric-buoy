#include "config.h"
#ifdef OTA_ENABLE
#include <ArduinoOTA.h>
#else
#include <WiFiManager.h>
#endif
#include <ESP8266WiFi.h>
#include <espnow.h>
#define BLYNK_MAX_SENDBYTES 1024 // Đủ chứa chuỗi lịch sử V8 (30 lượt)
#include <BlynkSimpleEsp8266.h>
#include <WidgetRTC.h>
#include <TimeLib.h>

// OTA_ENABLE: chế độ nạp TẠM qua Wi-Fi (SSID cố định, ArduinoOTA, không WiFiManager).
// Không định nghĩa (env esp01s_receiver_uart): firmware gốc dùng WiFiManager như trước.

static WidgetRTC rtc;

// --- CÁC BIẾN LƯU TRẠNG THÁI VÀ BỘ ĐỆM ESP-NOW ---
static struct_message pendingMsg;
static uint8_t pendingMac[6];
static volatile bool hasPendingData = false;

static bool pumpOn = false;

// Chế độ bơm: TẮT / theo phao (cạn thì bơm) / hẹn giờ
enum PumpMode : uint8_t { MODE_OFF, MODE_FLOAT, MODE_TIMER };
static PumpMode pumpMode = MODE_OFF;
static int timerMinutes = 0;      // Số phút còn lại của hẹn giờ (0 = không hẹn giờ)
static uint32_t lastTickMs = 0;   // Mốc millis của lần trừ 1 phút gần nhất

// Cấu hình chỉnh từ Blynk (V5, V6, V7)
static int maxTimer = DEFAULT_TIMER_MAX;
static int batteryEmptyMv = BATTERY_EMPTY_MV;
static int batteryFullMv = BATTERY_MAX;

// Khôi phục trạng thái sau khi có điện lại
static bool restoreDone = false;
static bool restoring = false;
static int restoredTimer = 0;
static uint32_t restoreStartMs = 0;
#define RESTORE_TIMEOUT_MS 15000


// Lịch sử bơm (V8): "DDMM,HHMM,HHMM,R;..." mới nhất trước, R: P=phao, H=hẹn giờ, N=nút, D=khôi phục sau mất điện
static String history;
static bool sessionActive = false;
static String sessionStart; // "DDMM,HHMM"
static char sessionReason = 'H';

static String two(const int v)
{
    return String(v < 10 ? "0" : "") + v;
}

// Bắt đầu lượt bơm. Chưa đồng bộ giờ (year < 2024) thì bỏ qua, không ghi lượt này
static void beginSession(const char reason)
{
    if (sessionActive || year() < 2024) return;
    sessionActive = true;
    sessionReason = reason;
    sessionStart = two(day()) + two(month()) + "," + two(hour()) + two(minute());
}

// Kết thúc lượt bơm: thêm vào đầu lịch sử, cắt còn HISTORY_MAX lượt, đẩy lên V8
static void endSession()
{
    if (!sessionActive) return;
    sessionActive = false;
    history = sessionStart + "," + two(hour()) + two(minute()) + "," + sessionReason +
        (history.length() ? ";" : "") + history;
    int count = 1;
    for (unsigned i = 0; i < history.length(); i++)
    {
        if (history[i] == ';' && ++count > HISTORY_MAX)
        {
            history.remove(i);
            break;
        }
    }
    if (Blynk.connected()) Blynk.virtualWrite(V8, history);
}

// Bật/tắt bơm và ghi nhận trạng thái hiện tại; reason dùng khi bật (lượt đang chạy thì giữ nguyên)
static void setPump(const bool on, const char reason = 'H')
{
    if (on && !pumpOn) beginSession(reason);
    else if (!on && pumpOn) endSession();
    pumpOn = on;
    digitalWrite(RELAY_PIN, on ? RELAY_ON : RELAY_OFF);
}

// LED xanh (TX, sáng khi LOW). Báo số phút hẹn giờ bằng số lần nháy: mỗi lần nháy = 10 phút (làm tròn lên)
// - Vừa nhấn nút cộng giờ: nháy tổng số phút (chờ LED_BLINK_DELAY_MS để nhấn liên tiếp không bị lẫn)
// - Đang hẹn giờ: cứ LED_REPEAT_MS lại nháy số phút còn lại
// - Giữ nút tắt bơm: sáng liền LED_STOP_MS
static uint8_t ledBlinksLeft = 0;    // Số lần nháy còn phải làm
static bool ledLit = false;
static uint32_t ledNextMs = 0;       // Mốc millis của bước kế tiếp
static uint32_t ledIdleSince = 0;    // Lúc kết thúc chuỗi nháy gần nhất

static void setLed(const bool on)
{
    ledLit = on;
    digitalWrite(LED_PIN, on ? LOW : HIGH);
}

static uint8_t tensOf(const int minutes)
{
    return minutes <= 0 ? 0 : static_cast<uint8_t>((minutes + 9) / 10);
}

// Bắt đầu chuỗi n lần nháy sau delayMs
static void blinkCount(const uint8_t n, const uint32_t delayMs)
{
    setLed(false);
    ledBlinksLeft = n;
    ledNextMs = millis() + delayMs;
}

// Sáng liền ms mili-giây (báo tắt bơm)
static void flashLong(const uint32_t ms)
{
    ledBlinksLeft = 0;
    setLed(true);
    ledNextMs = millis() + ms;
}

static void handleLed()
{
    const uint32_t now = millis();
    if (static_cast<int32_t>(now - ledNextMs) < 0) return;

    if (ledLit)
    {
        setLed(false);
        ledNextMs = now + LED_BLINK_OFF_MS;
        if (ledBlinksLeft == 0) ledIdleSince = now;
        return;
    }
    if (ledBlinksLeft > 0)
    {
        ledBlinksLeft--;
        setLed(true);
        ledNextMs = now + LED_BLINK_ON_MS;
        return;
    }
    // Rảnh: đang hẹn giờ thì định kỳ nháy số phút còn lại
    if (pumpOn && pumpMode == MODE_TIMER && now - ledIdleSince >= LED_REPEAT_MS)
    {
        blinkCount(tensOf(timerMinutes), 0);
    }
}

static String getTimeString()
{
    const String currentTime = String(hour() < 10 ? "0" : "") + hour() + ":" +
        (minute() < 10 ? "0" : "") + minute() + ":" +
        (second() < 10 ? "0" : "") + second();
    return "[" + currentTime + "] ";
}

// Ghi log bật/tắt bơm: V3 hiển thị tức thời, Event "pump_log" lưu lâu trên Timeline của Blynk (tự gắn giờ)
static void logPump(const String& msg)
{
    Blynk.virtualWrite(V3, getTimeString() + msg + "\n");
    Blynk.logEvent("pump_log", msg);
}

// Đồng bộ V0 (bơm) và V4 (phút còn lại) lên Blynk, bỏ qua khi mất Wi-Fi
static void pushPumpState()
{
    if (WiFi.status() != WL_CONNECTED) return;
    Blynk.virtualWrite(V0, pumpOn ? 1 : 0);
    Blynk.virtualWrite(V4, timerMinutes);
}

// Dừng bơm, xóa hẹn giờ
static void stopPump()
{
    setPump(false);
    pumpMode = MODE_OFF;
    timerMinutes = 0;
}

// Bắt đầu hẹn giờ n phút, bật bơm ngay
static void startTimer(const int minutes, const char reason = 'H')
{
    if (!(pumpOn && pumpMode == MODE_TIMER)) lastTickMs = millis();
    timerMinutes = minutes;
    pumpMode = MODE_TIMER;
    setPump(true, reason);
}

// Mỗi 60 s trừ 1 phút hẹn giờ; về 0 thì tắt bơm
static void handleTimer()
{
    if (pumpMode != MODE_TIMER || !pumpOn) return;
    if (millis() - lastTickMs < 60000UL) return;
    lastTickMs += 60000UL;

    timerMinutes--;
    if (timerMinutes <= 0)
    {
        stopPump();
        if (WiFi.status() == WL_CONNECTED)
        {
            pushPumpState();
            logPump("⏱ Hết giờ -> TẮT bơm");
        }
    }
    else if (WiFi.status() == WL_CONNECTED)
    {
        Blynk.virtualWrite(V4, timerMinutes);
    }
}

// Callback ngắt Wi-Fi: Đẩy nhanh dữ liệu vào bộ đệm Rx
// ReSharper disable CppParameterMayBeConstPtrOrRef => Vì phải khớp với type callback của esp_now
// ReSharper disable once CppParameterNeverUsed => Dù có thể không dùng hết các tham số, nhưng phải giữ nguyên để đăng ký callback
static void OnDataRecv(uint8_t* mac, uint8_t* incomingData, const uint8_t len)
{
    if (len != sizeof(struct_message)) return;

    memcpy(&pendingMsg, incomingData, sizeof(pendingMsg));
    memcpy(pendingMac, mac, 6);
    hasPendingData = true;
}

// Xử lý gói tin ESP-NOW
static void handleEspNowData()
{
    if (!hasPendingData) return;
    hasPendingData = false;

    if (pendingMsg.key != SECRET_KEY) return;

    // ----- 1. DISCOVERY_REQ -----
    if (pendingMsg.msg_type == DISCOVERY_REQ)
    {
        if (!esp_now_is_peer_exist(pendingMac))
        {
            uint8_t ch = WiFi.channel();
            if (ch == 0) ch = WIFI_CHANNEL;
            esp_now_add_peer(pendingMac, ESP_NOW_ROLE_COMBO, ch, nullptr, 0);
        }

        struct_message res;
        res.key = SECRET_KEY;
        res.msg_type = DISCOVERY_ACK;
        esp_now_send(pendingMac, reinterpret_cast<uint8_t*>(&res), sizeof(res));
        return;
    }

    // ----- 2. DATA_SEND -----
    if (pendingMsg.msg_type == DATA_SEND)
    {
        if (!esp_now_is_peer_exist(pendingMac))
        {
            uint8_t ch = WiFi.channel();
            if (ch == 0) ch = WIFI_CHANNEL;
            esp_now_add_peer(pendingMac, ESP_NOW_ROLE_COMBO, ch, nullptr, 0);
        }

        // PHẢN HỒI ACK TỨC THÌ
        struct_message res;
        res.key = SECRET_KEY;
        res.msg_type = DATA_ACK;
        esp_now_send(pendingMac, reinterpret_cast<uint8_t*>(&res), sizeof(res));

        // Điều khiển Relay: phao báo cạn -> bơm theo phao (xóa hẹn giờ); đầy -> tắt
        if (pendingMsg.status == 1)
        {
            timerMinutes = 0;
            pumpMode = MODE_FLOAT;
            setPump(true, 'P');
        }
        else
        {
            stopPump();
        }

        // Cập nhật trạng thái lên Blynk
        if (WiFi.status() == WL_CONNECTED)
        {
            pushPumpState();
            Blynk.virtualWrite(V1, pendingMsg.battery_voltage * 1.0 / 1000.0);

            // Tính bằng long rồi mới giới hạn, kẻo giá trị âm (dưới BATTERY_EMPTY_MV) tràn khi ép sang uint8_t
            const long percentage = map(pendingMsg.battery_voltage, batteryEmptyMv, batteryFullMv, 0, 100);
            const uint8_t battery_percentage = constrain(percentage, 0, 100);
            Blynk.virtualWrite(V2, battery_percentage);

            const String statusStr = pendingMsg.status == 1 ? "💧 Bồn cạn -> ĐANG BƠM" : "✅ Bồn đầy -> DỪNG BƠM";
            logPump(statusStr + " (Pin: " + String(battery_percentage) + "%)");
        }
    }
}

// Đọc nút IO2 (nhấn = LOW). Nhấn ngắn (nhả trước BUTTON_HOLD_STOP_MS) -> cộng BUTTON_ADD_MINUTES phút
// hẹn giờ (tối đa maxTimer, bơm tắt hoặc đang theo phao thì chuyển sang TIMER). Giữ đủ BUTTON_HOLD_STOP_MS -> tắt bơm
static void handleButton()
{
    static bool lastStable = HIGH;
    static bool lastRead = HIGH;
    static uint32_t lastChange = 0;
    static uint32_t pressStart = 0;
    static bool holdHandled = false; // Đã xử lý giữ nút -> lần nhả sau đó không cộng giờ

    const bool reading = digitalRead(BUTTON_PIN);
    if (reading != lastRead)
    {
        lastRead = reading;
        lastChange = millis();
    }

    if (millis() - lastChange >= BUTTON_DEBOUNCE_MS && reading != lastStable)
    {
        lastStable = reading;
        if (lastStable == LOW) // Cạnh nhấn xuống
        {
            pressStart = millis();
            holdHandled = false;
        }
        else if (!holdHandled) // Nhả nút sau lần nhấn ngắn
        {
            const int base = (pumpOn && pumpMode == MODE_TIMER) ? timerMinutes : 0;
            const int total = min(base + BUTTON_ADD_MINUTES, maxTimer);
            startTimer(total, 'N');
            blinkCount(tensOf(total), LED_BLINK_DELAY_MS);
            if (WiFi.status() == WL_CONNECTED)
            {
                pushPumpState();
                logPump("🔘 Nút: hẹn " + String(total) + " phút");
            }
        }
    }

    // Đang giữ đủ lâu -> tắt bơm một lần
    if (lastStable == LOW && !holdHandled && millis() - pressStart >= BUTTON_HOLD_STOP_MS)
    {
        holdHandled = true;
        stopPump();
        flashLong(LED_STOP_MS);
        if (WiFi.status() == WL_CONNECTED)
        {
            pushPumpState();
            logPump("🔘 Bạn vừa TẮT bơm bằng nút (giữ 2s)");
        }
    }
}

#ifdef OTA_ENABLE
static uint32_t lastWiFiAttempt = 0;
static bool servicesStarted = false;

// Kết nối Wi-Fi cố định, chờ tối đa WIFI_CONNECT_TIMEOUT_MS (vẫn đọc nút trong lúc chờ)
static bool connectWiFi()
{
    lastWiFiAttempt = millis();
    WiFi.begin(WIFI_SSID, WIFI_PASS);

    while (WiFi.status() != WL_CONNECTED && millis() - lastWiFiAttempt < WIFI_CONNECT_TIMEOUT_MS)
    {
        handleButton();
        delay(10);
    }
    return WiFi.status() == WL_CONNECTED;
}

// Chạy một lần khi lần đầu có Wi-Fi: tối ưu RF, Blynk, OTA
static void startNetworkServices()
{
    if (servicesStarted) return;
    servicesStarted = true;

    WiFi.setSleepMode(WIFI_NONE_SLEEP);
    WiFi.setOutputPower(20.5);

    Blynk.config(BLYNK_AUTH_TOKEN);
    setSyncInterval(10 * 60);

    ArduinoOTA.setHostname(OTA_HOSTNAME);
    ArduinoOTA.setPassword(OTA_PASSWORD);
    ArduinoOTA.onStart([]() { esp_now_unregister_recv_cb(); }); // Ngừng nhận ESP-NOW khi đang ghi flash
    ArduinoOTA.onError([](ota_error_t) { esp_now_register_recv_cb(OnDataRecv); });
    ArduinoOTA.begin();
}
#endif

// Khởi tạo ESP-NOW (dùng chung cho cả hai chế độ)
static void initEspNow()
{
    if (esp_now_init() == 0)
    {
        esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
        esp_now_register_recv_cb(OnDataRecv);

        uint8_t broadcastMac[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        esp_now_add_peer(broadcastMac, ESP_NOW_ROLE_COMBO, WIFI_CHANNEL, nullptr, 0);
    }
}

// V4: số phút hẹn giờ (người dùng đặt) hoặc giá trị khôi phục khi có điện lại
BLYNK_WRITE(V4)
{
    const int n = param.asInt();
    if (restoring)
    {
        restoredTimer = n; // Chờ V0 tới rồi mới quyết định
        return;
    }

    if (n > 0)
    {
        const int minutes = min(n, maxTimer);
        startTimer(minutes);
        pushPumpState();
        logPump("⏱ Hẹn giờ bơm " + String(minutes) + " phút");
    }
    else
    {
        stopPump();
        pushPumpState();
        logPump("⏹ Dừng bơm");
    }
}

// V0: công tắc bơm. Lần sync đầu sau khi có điện thì dùng để khôi phục trạng thái
BLYNK_WRITE(V0)
{
    const int state = param.asInt();
    if (restoring)
    {
        restoring = false;
        restoreDone = true;
        if (pumpOn) return; // Đã có lệnh (nút/phao) trước khi nối mạng -> không ghi đè

        if (restoredTimer > 0)
        {
            const int minutes = min(restoredTimer, maxTimer);
            startTimer(minutes, 'D');
            pushPumpState();
            logPump("⚡ Có điện lại, bơm tiếp " + String(minutes) + " phút");
        }
        else if (state == 1)
        {
            timerMinutes = 0;
            pumpMode = MODE_FLOAT;
            setPump(true, 'D');
            pushPumpState();
            logPump("⚡ Có điện lại, bơm tiếp (phao báo cạn)");
        }
        else
        {
            logPump("⚡ Có điện lại, bơm tắt");
        }
        return;
    }

    if (state == 1)
    {
        startTimer(maxTimer);
        pushPumpState();
        logPump("⏱ Hẹn giờ bơm " + String(maxTimer) + " phút");
    }
    else
    {
        stopPump();
        pushPumpState();
        logPump("⏹ Dừng bơm");
    }
}

// V8: lịch sử bơm. Chỉ nạp ở lần khôi phục đầu sau khi có điện (widget không ghi V8)
BLYNK_WRITE(V8)
{
    if (restoring) history = param.asString();
}

// V5: danh sách phút hẹn giờ cài sẵn, vd "10,30,60". maxTimer = số lớn nhất
BLYNK_WRITE(V5)
{
    const String s = param.asString();
    int best = 0;
    int cur = 0;
    bool inNum = false;
    for (unsigned i = 0; i <= s.length(); i++)
    {
        const char c = i < s.length() ? s[i] : ',';
        if (c >= '0' && c <= '9')
        {
            cur = min(cur * 10 + (c - '0'), 9999);
            inNum = true;
        }
        else
        {
            if (inNum && cur > best) best = cur;
            cur = 0;
            inNum = false;
        }
    }
    maxTimer = best > 0 ? best : DEFAULT_TIMER_MAX;
}

// V6: mV ứng với 0% pin (2600-3300, phải nhỏ hơn mức 100%)
BLYNK_WRITE(V6)
{
    const int v = param.asInt();
    if (v >= BATTERY_CRITICAL && v <= BATTERY_MAX && v < batteryFullMv) batteryEmptyMv = v;
}

// V7: mV ứng với 100% pin (2600-3300, phải lớn hơn mức 0%)
BLYNK_WRITE(V7)
{
    const int v = param.asInt();
    if (v >= BATTERY_CRITICAL && v <= BATTERY_MAX && v > batteryEmptyMv) batteryFullMv = v;
}

BLYNK_CONNECTED()
{
    rtc.begin();
    // Cấu hình luôn sync lại; trạng thái bơm (V4, V0) chỉ khôi phục một lần sau khi có điện
    if (!restoreDone)
    {
        restoring = true;
        restoreStartMs = millis();
        Blynk.syncVirtual(V8, V5, V6, V7, V4, V0);
    }
    else
    {
        Blynk.syncVirtual(V5, V6, V7);
    }
}

void setup()
{
    // Không dùng Serial: chân TX (GPIO1) làm LED báo nút
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH);
    setPump(false);
    pinMode(RELAY_PIN, OUTPUT);
    pinMode(BUTTON_PIN, INPUT_PULLUP);

#ifdef OTA_ENABLE
    // [NẠP TẠM QUA OTA] Wi-Fi cố định, không WiFiManager
    WiFi.mode(WIFI_STA);
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
    initEspNow();
    if (connectWiFi()) startNetworkServices();
    // Khi STA đã nối router thì kênh do router quyết định, ép kênh sẽ làm rớt Wi-Fi
    if (WiFi.status() != WL_CONNECTED) wifi_set_channel(WIFI_CHANNEL);
#else
    WiFi.mode(WIFI_AP_STA);

    const String apName = "Voc-Vach-IoT-Phao-" + String(EspClass::getChipId(), HEX);
    WiFi.softAP(apName.c_str());

    initEspNow();

    WiFiManager wm;
    wm.setConfigPortalTimeout(180);

    if (wm.autoConnect(apName.c_str()))
    {
        // 1. GIẢM NHIỆT: Tắt Access Point, chuyển hẳn sang Client
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);

        // 2. TỐI ƯU SÓNG: Giữ phần cứng RF mở 24/7 (Không miss gói tin nào từ Sender)
        WiFi.setSleepMode(WIFI_NONE_SLEEP);

        // 3. GIẢM NHIỆT: Hạ công suất phát Wi-Fi xuống 17.5 dBm vừa đủ mát
        WiFi.setOutputPower(20.5);

        Blynk.config(BLYNK_AUTH_TOKEN);
        setSyncInterval(10 * 60);
    }

    // Cố định lại channel Wi-Fi
    wifi_set_channel(WIFI_CHANNEL);
#endif
}

void loop()
{
    // Ưu tiên xử lý các gói tin ESP-NOW trong bộ đệm
    handleEspNowData();
    handleButton();
    handleTimer();
    handleLed();

    // Không nhận được V0 từ server (chưa từng lưu) -> bỏ chờ khôi phục
    if (restoring && millis() - restoreStartMs > RESTORE_TIMEOUT_MS)
    {
        restoring = false;
        restoreDone = true;
    }

#ifdef OTA_ENABLE
    if (WiFi.status() == WL_CONNECTED)
    {
        if (!servicesStarted) startNetworkServices();
        ArduinoOTA.handle();
        Blynk.run();
    }
    else if (millis() - lastWiFiAttempt > WIFI_RETRY_INTERVAL_MS)
    {
        lastWiFiAttempt = millis();
        WiFi.begin(WIFI_SSID, WIFI_PASS); // Không chờ, setAutoReconnect lo phần còn lại
    }
#else
    // Run Blynk
    if (WiFi.status() == WL_CONNECTED)
    {
        Blynk.run();
    }
#endif

    // GIẢM NHIỆT CPU: Cho CPU nghỉ 1ms mỗi lượt lặp (RF vẫn nhận sóng bình thường)
    delay(1);
}
