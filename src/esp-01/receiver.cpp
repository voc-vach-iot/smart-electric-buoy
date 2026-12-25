#include "config.h"
#ifdef OTA_ENABLE
#include <ArduinoOTA.h>
#else
#include <WiFiManager.h>
#endif
#include <ESP8266WiFi.h>
#include <espnow.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#include <WiFiClientSecureBearSSL.h>
#define BLYNK_MAX_SENDBYTES 1024 // Đủ chứa chuỗi lịch sử V8 (30 lượt)
#ifndef OTA_ENABLE
// Template ID/Name nhập ở portal (lưu EEPROM). Blynk dùng BLYNK_TEMPLATE_ID như một biểu thức const char*
// (BlynkApiArduino.h sendInfo) nên trỏ được tới biến chạy. BLYNK_TEMPLATE_NAME chỉ được kiểm tra có định nghĩa.
// BLYNK_FIRMWARE_TYPE bị ghép chuỗi lúc biên dịch nên phải là hằng.
static const char kDefTmplId[] = BLYNK_TEMPLATE_ID;
static const char kDefTmplName[] = BLYNK_TEMPLATE_NAME;
#undef BLYNK_TEMPLATE_ID
#undef BLYNK_TEMPLATE_NAME
#undef BLYNK_FIRMWARE_TYPE
static char g_tmplId[24];
static char g_tmplName[40];
#define BLYNK_TEMPLATE_ID g_tmplId
#define BLYNK_TEMPLATE_NAME g_tmplName
#define BLYNK_FIRMWARE_TYPE "smart-electric-buoy"
#endif
#include <EEPROM.h>
#include <BlynkSimpleEsp8266.h>
#include <WidgetRTC.h>
#include <TimeLib.h>

// OTA_ENABLE: chế độ nạp TẠM qua Wi-Fi (SSID cố định, ArduinoOTA, không WiFiManager).
// Không định nghĩa (env esp01s_receiver_uart): firmware gốc dùng WiFiManager như trước.

static WidgetRTC rtc;

#ifdef RELEASE_BUILD
#ifdef OTA_ENABLE
#error "RELEASE_BUILD không dùng chung với OTA_ENABLE (OTA_ENABLE cần Wi-Fi/token cứng từ secrets.h)"
#endif
uint32_t g_secretKey = 0; // Nạp từ EEPROM (portal WiFiManager)
#endif

// --- Cấu hình lưu EEPROM (bản WiFiManager): token Blynk (+ mã chung SECRET_KEY với bản RELEASE_BUILD) ---
// Build local: nếu EEPROM chưa có thì lấy mặc định từ secrets.h rồi lưu lại. RELEASE_BUILD: không có mặc định nào, nhập ở portal
// Struct + saveCfg có cả ở bản OTA_ENABLE để seedReleaseCfg() ghi sẵn cấu hình cho bản release (OTA GitHub).
#define CFG_MAGIC 0xB7
struct CfgData
{
    uint8_t magic;
    char token[40]; // Token Blynk (32 ký tự)
    char key[12];   // SECRET_KEY dạng chuỗi số (chỉ dùng với RELEASE_BUILD)
    // Thêm từ bản sau (EEPROM cũ không có: tmplMagic sai thì dùng mặc định)
    uint8_t tmplMagic;
    char tmplId[24];
    char tmplName[40];
};
#define CFG_TMPL_MAGIC 0xC8
static CfgData cfg;

static void saveCfg()
{
    cfg.magic = CFG_MAGIC;
    EEPROM.begin(EEPROM_CFG_SIZE);
    EEPROM.put(0, cfg);
    EEPROM.commit();
    EEPROM.end();
}

#ifndef RELEASE_BUILD
// Bản build local (cả OTA_ENABLE) ghi sẵn token + mã chung SECRET_KEY vào EEPROM đúng định dạng của bản release.
// Bản release (OTA từ GitHub) không có secrets.h, đọc EEPROM này nên chạy tiếp được mà không phải nhập lại ở portal.
// OTA_ENABLE: token luôn lấy theo secrets.h (bản này dùng token cứng). Bản WiFiManager local: giữ token đã nhập ở portal.
static void seedReleaseCfg()
{
    char key[sizeof(cfg.key)];
    snprintf(key, sizeof(key), "0x%08lX", static_cast<unsigned long>(SECRET_KEY));
    EEPROM.begin(EEPROM_CFG_SIZE);
    EEPROM.get(0, cfg);
    EEPROM.end();
    bool dirty = cfg.magic != CFG_MAGIC;
    if (dirty) memset(&cfg, 0, sizeof(cfg)); // tmplMagic = 0 -> loadCfg() của bản release tự điền Template mặc định
    cfg.token[sizeof(cfg.token) - 1] = 0;
    cfg.key[sizeof(cfg.key) - 1] = 0;
#ifdef OTA_ENABLE
    const bool setToken = strcmp(cfg.token, BLYNK_AUTH_TOKEN) != 0;
#else
    const bool setToken = !cfg.token[0];
#endif
    if (setToken)
    {
        memset(cfg.token, 0, sizeof(cfg.token));
        strncpy(cfg.token, BLYNK_AUTH_TOKEN, sizeof(cfg.token) - 1);
        dirty = true;
    }
    if (strcmp(cfg.key, key) != 0)
    {
        memset(cfg.key, 0, sizeof(cfg.key));
        strcpy(cfg.key, key);
        dirty = true;
    }
    if (dirty) saveCfg(); // Chỉ ghi flash khi đổi
}
#endif

#ifndef OTA_ENABLE
static bool blynkConfigured = false;

static void loadCfg()
{
    EEPROM.begin(EEPROM_CFG_SIZE);
    EEPROM.get(0, cfg);
    EEPROM.end();
    if (cfg.magic != CFG_MAGIC)
    {
        memset(&cfg, 0, sizeof(cfg));
#ifndef RELEASE_BUILD
        strncpy(cfg.token, BLYNK_AUTH_TOKEN, sizeof(cfg.token) - 1);
        saveCfg();
#endif
    }
    cfg.token[sizeof(cfg.token) - 1] = 0;
    cfg.key[sizeof(cfg.key) - 1] = 0;
    if (cfg.tmplMagic != CFG_TMPL_MAGIC || !cfg.tmplId[0])
    {
        cfg.tmplMagic = CFG_TMPL_MAGIC;
        memset(cfg.tmplId, 0, sizeof(cfg.tmplId));
        memset(cfg.tmplName, 0, sizeof(cfg.tmplName));
        strncpy(cfg.tmplId, kDefTmplId, sizeof(cfg.tmplId) - 1);
        strncpy(cfg.tmplName, kDefTmplName, sizeof(cfg.tmplName) - 1);
    }
    cfg.tmplId[sizeof(cfg.tmplId) - 1] = 0;
    cfg.tmplName[sizeof(cfg.tmplName) - 1] = 0;
    strcpy(g_tmplId, cfg.tmplId);
    strcpy(g_tmplName, cfg.tmplName);
#ifdef RELEASE_BUILD
    g_secretKey = strtoul(cfg.key, nullptr, 0);
#endif
}
#endif

// --- CÁC BIẾN LƯU TRẠNG THÁI VÀ BỘ ĐỆM ESP-NOW ---
static struct_message pendingMsg;
static uint8_t pendingMac[6];
static volatile bool hasPendingData = false;

static bool pumpOn = false;

// OTA sender/CH32: phiên bản mới nhất (từ version.json) và mốc lần ra lệnh gần nhất (0 = chưa từng ra lệnh)
static int latestReceiverVersion = 0;
static int latestSenderVersion = 0;
static int latestCh32Version = 0;
static uint32_t lastSenderOtaOrderMs = 0;
static uint32_t lastCh32OtaOrderMs = 0;
static void logUpdate(const String& msg);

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

// V10: 3 phiên bản gộp một chuỗi "Receiver v3 | Sender v3 | CH32 v2 (*v3)", số chưa biết ghi "?" (không gắn dấu).
// Dấu chỉ gắn khi bản đang chạy đã biết và release (version.json) mới hơn: "(*vN)" = có vN, chưa ra lệnh;
// "(⬆vN)" = đã ra lệnh OTA (gói phao gần nhất) hoặc receiver đang tự cập nhật.
// Sender/CH32 lấy từ gói ESP-NOW; sau khi có điện thì khôi phục từ chuỗi cũ trên server (BLYNK_WRITE(VPIN_FW_VERSION)).
static uint16_t senderVer = 0;           // 0 = chưa biết
static uint8_t ch32Ver = 0;              // 0 = chưa biết (CH32 cũ không báo)
static bool senderOtaOrdered = false;    // Gói DATA_SEND gần nhất đã được ra lệnh OTA_SENDER
static bool ch32OtaOrdered = false;      // Gói DATA_SEND gần nhất đã được ra lệnh OTA_CH32
static bool receiverUpdating = false;    // Receiver đang tự OTA
static bool versionsPushed = false;      // Đã ghi V10 từ lần kết nối Blynk này chưa
static unsigned long blynkConnectedMs = 0;
static char lastVersions[96] = "";

// Một phần của V10: "Sender v3", "Sender v2 (*v3)", "Sender v2 (⬆v3)" hoặc "Sender ?"
static void formatVersionPart(char* out, size_t n, const char* name, unsigned cur, int latest, bool ordered)
{
    if (!cur)
        snprintf(out, n, "%s ?", name);
    else if (latest > static_cast<int>(cur))
        snprintf(out, n, "%s v%u (%sv%d)", name, cur, ordered ? "⬆" : "*", latest);
    else
        snprintf(out, n, "%s v%u", name, cur);
}

static void pushVersions()
{
    char rx[30], tx[30], c32[30], buf[sizeof(lastVersions)]; // 3 x 29 + 2 x " | " vừa 96
    formatVersionPart(rx, sizeof(rx), "Receiver", FW_VERSION, latestReceiverVersion, receiverUpdating);
    formatVersionPart(tx, sizeof(tx), "Sender", senderVer, latestSenderVersion, senderOtaOrdered);
    formatVersionPart(c32, sizeof(c32), "CH32", ch32Ver, latestCh32Version, ch32OtaOrdered);
    snprintf(buf, sizeof(buf), "%s | %s | %s", rx, tx, c32);
    if (versionsPushed && strcmp(buf, lastVersions) == 0) return; // Không đổi -> không ghi lại
    Blynk.virtualWrite(VPIN_FW_VERSION, buf);
    strcpy(lastVersions, buf);
    versionsPushed = true;
}

// Log V11 khi phao báo phiên bản mới hơn bản đã biết trước đó (0 = chưa biết -> không log)
static void logVersionUps(uint16_t oldSender, uint8_t oldCh32)
{
    if (oldSender && senderVer > oldSender)
        logUpdate("✅ Sender đã lên v" + String(senderVer) + " (từ v" + String(oldSender) + ")");
    if (oldCh32 && ch32Ver > oldCh32)
        logUpdate("✅ CH32 đã lên v" + String(ch32Ver) + " (từ v" + String(oldCh32) + ")");
}

// Log V3 theo gói OTA_REPORT của sender. Chi tiết u16 nằm ở log_wake; mã lạ bỏ qua
static void logOtaReport(const struct_message& m)
{
    if (!Blynk.connected()) return;
    const uint16_t detail = m.log_wake;
    const String ver = m.ch32_ver ? " v" + String(m.ch32_ver) : String();
    switch (m.status)
    {
    case OTA_RPT_SENDER_DL_OK:
        logUpdate("📥 Sender đã tải bản" + (latestSenderVersion > 0 ? " v" + String(latestSenderVersion) : String()) +
                  ", đang khởi động lại");
        break;
    case OTA_RPT_SENDER_DL_FAIL:
        logUpdate(detail ? "❌ Sender tải bản mới lỗi (mã " + String(static_cast<int16_t>(detail)) + ")"
                         : String("❌ Sender tải bản mới lỗi (không nối được Wi-Fi)"));
        break;
    case OTA_RPT_CH32_DL_OK:
        logUpdate("📥 Sender đã tải ch32.bin" + ver + " (" + String(detail) + " byte), bắt đầu nạp CH32");
        break;
    case OTA_RPT_CH32_DL_FAIL:
        logUpdate("❌ Sender tải ch32.bin lỗi");
        break;
    case OTA_RPT_CH32_NO_UPDATER:
        logUpdate("❌ CH32 không vào updater (cần nạp ch32_full.bin bằng SWIO)");
        break;
    case OTA_RPT_CH32_FLASH_FAIL:
        logUpdate(detail ? "❌ Nạp CH32" + ver + " lỗi (NAK " + String(detail) + ")"
                         : "❌ Nạp CH32" + ver + " lỗi (updater không trả lời)");
        break;
    case OTA_RPT_RESCUE_FROM_STORE:
        logUpdate("🛟 Chế độ cứu: sender nạp lại CH32" + ver + " từ ảnh đã lưu");
        break;
    default:
        break;
    }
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

    // ----- OTA_REPORT: sender báo tiến trình OTA (OTA_RPT_* trong config.h). Không ACK, không đụng bơm/V1/V2 -----
    if (pendingMsg.msg_type == OTA_REPORT)
    {
        logOtaReport(pendingMsg);
        return;
    }

    // ----- 2. DATA_SEND -----
    if (pendingMsg.msg_type == DATA_SEND)
    {
        const uint16_t oldSenderVer = senderVer;
        const uint8_t oldCh32Ver = ch32Ver;
        senderVer = pendingMsg.fw_version;
        ch32Ver = pendingMsg.ch32_ver;

        if (!esp_now_is_peer_exist(pendingMac))
        {
            uint8_t ch = WiFi.channel();
            if (ch == 0) ch = WIFI_CHANNEL;
            esp_now_add_peer(pendingMac, ESP_NOW_ROLE_COMBO, ch, nullptr, 0);
        }

        // PHẢN HỒI ACK TỨC THÌ. Đủ điều kiện thì ACK kèm lệnh OTA + Wi-Fi hiện tại (plaintext, xem config.h):
        //  - sender cũ hơn version.json -> OTA_SENDER;
        //  - sender đã mới nhất, CH32 báo phiên bản (khác 0) cũ hơn -> OTA_CH32 (cùng cần thì sender trước; sender tự reset mềm (0xA5) rồi báo phiên bản mới nên CH32 được ra lệnh ngay trong cùng lần thức);
        //  - chế độ cứu (MSG_FLAG_CH32_RESCUE): luôn OTA_CH32, không so phiên bản, không tính cooldown.
        // Lệnh nào cũng cần VCC >= OTA_MIN_VCC_MV và receiver đang có Wi-Fi. Cooldown tính riêng cho sender và CH32
        const bool rescue = pendingMsg.flags & MSG_FLAG_CH32_RESCUE;
        // Tin khởi động của app CH32 (MSG_FLAG_REPORT_ONLY): chỉ cập nhật phiên bản/pin/logs, không đổi bơm; OTA tính như gói thường
        const bool reportOnly = pendingMsg.flags & MSG_FLAG_REPORT_ONLY;
        const bool canOta = pendingMsg.vcc_mv >= OTA_MIN_VCC_MV && WiFi.status() == WL_CONNECTED;
        const bool senderOld = latestSenderVersion > pendingMsg.fw_version;
        const bool ch32Old = pendingMsg.ch32_ver != 0 && latestCh32Version > pendingMsg.ch32_ver;
        uint8_t otaOrder = 0;
        if (canOta && rescue && latestCh32Version > 0)
            otaOrder = OTA_CH32;
        else if (canOta && !rescue && senderOld &&
            (lastSenderOtaOrderMs == 0 || millis() - lastSenderOtaOrderMs >= OTA_RESEND_COOLDOWN_MS))
            otaOrder = OTA_SENDER;
        else if (canOta && !rescue && !senderOld && ch32Old &&
            (lastCh32OtaOrderMs == 0 || millis() - lastCh32OtaOrderMs >= OTA_RESEND_COOLDOWN_MS))
            otaOrder = OTA_CH32;
        // Dấu (⬆) trên V10 phản ánh lệnh của gói này; gói kế tiếp báo phiên bản thật
        senderOtaOrdered = otaOrder == OTA_SENDER;
        ch32OtaOrdered = otaOrder == OTA_CH32;

        if (otaOrder)
        {
            ota_message o;
            memset(&o, 0, sizeof(o));
            o.key = SECRET_KEY;
            o.msg_type = DATA_ACK;
            o.ota = otaOrder;
            o.channel = WiFi.channel();
            strncpy(o.ssid, WiFi.SSID().c_str(), sizeof(o.ssid) - 1);
            strncpy(o.pass, WiFi.psk().c_str(), sizeof(o.pass) - 1);
            o.ch32_ver = otaOrder == OTA_CH32 ? latestCh32Version : 0;
            esp_now_send(pendingMac, reinterpret_cast<uint8_t*>(&o), sizeof(o));
            (otaOrder == OTA_CH32 ? lastCh32OtaOrderMs : lastSenderOtaOrderMs) = millis() | 1;
        }
        else
        {
            struct_message res;
            res.key = SECRET_KEY;
            res.msg_type = DATA_ACK;
            esp_now_send(pendingMac, reinterpret_cast<uint8_t*>(&res), sizeof(res));
        }

        // Chế độ cứu: CH32 đang ở updater, gói không mang trạng thái phao -> không đụng bơm
        if (rescue)
        {
            if (WiFi.status() == WL_CONNECTED)
            {
                pushVersions();
                logVersionUps(oldSenderVer, oldCh32Ver);
                logUpdate(otaOrder ? "🛟 CH32 cần firmware (chế độ cứu) -> ra lệnh nạp ch32 v" + String(latestCh32Version) +
                                         " (VCC " + String(pendingMsg.vcc_mv) + " mV)"
                                   : "🛟 CH32 cần firmware nhưng chưa nạp được (VCC " + String(pendingMsg.vcc_mv) +
                                         " mV, ch32 trên release v" + String(latestCh32Version) + ")");
            }
            return;
        }

        // Điều khiển Relay: phao báo cạn -> bơm theo phao (xóa hẹn giờ); đầy -> tắt. Tin khởi động không mang trạng thái phao
        if (!reportOnly)
        {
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
        }

        // Cập nhật trạng thái lên Blynk
        if (WiFi.status() == WL_CONNECTED)
        {
            if (!reportOnly) pushPumpState();
            Blynk.virtualWrite(V1, pendingMsg.battery_voltage * 1.0 / 1000.0);

            // Tính bằng long rồi mới giới hạn, kẻo giá trị âm (dưới BATTERY_EMPTY_MV) tràn khi ép sang uint8_t
            const long percentage = map(pendingMsg.battery_voltage, batteryEmptyMv, batteryFullMv, 0, 100);
            const uint8_t battery_percentage = constrain(percentage, 0, 100);
            Blynk.virtualWrite(V2, battery_percentage);

            pushVersions();
            logVersionUps(oldSenderVer, oldCh32Ver);
            if (reportOnly)
                logUpdate("🔄 CH32 v" + String(pendingMsg.ch32_ver) + " khởi động (vừa nạp hoặc có điện lại), VCC " +
                          String(pendingMsg.vcc_mv) + " mV");
            if (otaOrder == OTA_SENDER)
                logUpdate("⬆ Ra lệnh cập nhật sender v" + String(pendingMsg.fw_version) + " -> v" + String(latestSenderVersion) +
                          " (VCC " + String(pendingMsg.vcc_mv) + " mV)");
            else if (otaOrder == OTA_CH32)
                logUpdate("⬆ Ra lệnh cập nhật CH32 v" + String(pendingMsg.ch32_ver) + " -> v" + String(latestCh32Version) +
                          " (VCC " + String(pendingMsg.vcc_mv) + " mV)");

            // V9: bộ đếm logs từ CH32 (thức / ESP không trả lời / lỗi gửi / phao lỗi / lý do thức gần nhất)
            if (pendingMsg.log_valid)
            {
                char logStr[64];
                snprintf(logStr, sizeof(logStr), "wake=%u,noack=%u,fail=%u,float=%u,last=%s",
                         pendingMsg.log_wake, pendingMsg.log_noack, pendingMsg.log_fail, pendingMsg.log_float,
                         pendingMsg.log_last == LINK_CH_FLOAT_EMPTY ? "can" : pendingMsg.log_last == LINK_CH_FLOAT_FULL ? "day" : pendingMsg.log_last == LINK_CH_MODE_LOGS ? "logs"
                         : pendingMsg.log_last == LINK_CH_BOOT_REPORT ? "boot" : "?");
                Blynk.virtualWrite(V9, logStr);
            }

            if (!reportOnly)
            {
                const String statusStr = pendingMsg.status == 1 ? "💧 Bồn cạn -> ĐANG BƠM" : "✅ Bồn đầy -> DỪNG BƠM";
                logPump(statusStr + " (Pin: " + String(battery_percentage) + "%)");
            }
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

// --- OTA từ GitHub Releases ---
static volatile bool updateRequested = false;
static uint32_t lastUpdateCheckMs = 0;

static void logUpdate(const String& msg)
{
    if (Blynk.connected()) Blynk.virtualWrite(V3, getTimeString() + msg + "\n");
}

// Lấy số nguyên của khóa trong JSON phẳng {"receiver":N,...}; -1 nếu không có
static int jsonInt(const String& json, const char* key)
{
    const int k = json.indexOf(String("\"") + key + "\"");
    if (k < 0) return -1;
    const int c = json.indexOf(':', k);
    if (c < 0) return -1;
    return json.substring(c + 1).toInt();
}

static void setupTlsClient(BearSSL::WiFiClientSecure& client)
{
    client.setInsecure();
    // GitHub không hỗ trợ MFLN: probe thất bại thì dùng bộ đệm RX 16 KB (cần ~20 KB heap trống)
    if (!client.probeMaxFragmentLength("github.com", 443, 1024))
        client.setBufferSizes(16384, 512);
}

static void checkForUpdate()
{
    if (WiFi.status() != WL_CONNECTED) return;
    lastUpdateCheckMs = millis();

    String json;
    {
        BearSSL::WiFiClientSecure client;
        setupTlsClient(client);
        HTTPClient http;
        http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
        http.setTimeout(10000);
        if (!http.begin(client, UPDATE_BASE_URL "version.json")) return;
        const int code = http.GET();
        if (code == HTTP_CODE_OK) json = http.getString();
        else logUpdate("⚠ Kiểm tra cập nhật lỗi HTTP " + String(code));
        http.end();
    }
    if (!json.length()) return;

    const int rv = jsonInt(json, "receiver");
    latestReceiverVersion = max(rv, 0);
    latestSenderVersion = max(jsonInt(json, "sender"), 0);
    latestCh32Version = max(jsonInt(json, "ch32"), 0);
    if (rv <= FW_VERSION)
    {
        // Kèm phiên bản trên release; phao đang chạy bản cũ (đã biết) thì sẽ được ra lệnh ở lần phao báo tin kế tiếp
        const bool phaoOld = (senderVer && latestSenderVersion > senderVer) || (ch32Ver && latestCh32Version > ch32Ver);
        logUpdate("✔ Receiver đã mới nhất (v" + String(FW_VERSION) + "); release: Sender v" + String(latestSenderVersion) +
                  ", CH32 v" + String(latestCh32Version) + (phaoOld ? " -> sẽ cập nhật khi phao báo tin" : ""));
        if (Blynk.connected()) pushVersions(); // Dấu (*) hiện ngay
        return;
    }

    logUpdate("⬇ Cập nhật receiver v" + String(FW_VERSION) + " -> v" + String(rv));
    receiverUpdating = true;
    if (Blynk.connected()) pushVersions(); // V10 hiện (⬆vN)
    Blynk.run(); // Đẩy log đi trước khi dừng mạng một lúc
    esp_now_unregister_recv_cb();

    BearSSL::WiFiClientSecure client;
    setupTlsClient(client);
    ESPhttpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    ESPhttpUpdate.rebootOnUpdate(true);
    const t_httpUpdate_return ret = ESPhttpUpdate.update(client, UPDATE_BASE_URL "receiver.bin.gz"); // Bản nén gzip -9, core tự giải nén

    // Thành công thì đã reboot; tới đây là lỗi hoặc không có bản mới
    esp_now_register_recv_cb(OnDataRecv);
    receiverUpdating = false;
    if (Blynk.connected()) pushVersions(); // Về (*vN)
    logUpdate(ret == HTTP_UPDATE_NO_UPDATES ? "⚠ Không có bản cập nhật"
                                            : "❌ Cập nhật lỗi: " + ESPhttpUpdate.getLastErrorString());
}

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

// Nút Blynk "Kiểm tra cập nhật": chỉ đặt cờ, việc nặng làm ở loop()
BLYNK_WRITE(VPIN_CHECK_UPDATE)
{
    if (param.asInt() == 1) updateRequested = true;
}

// V10: chuỗi phiên bản cũ trên server (sync khi kết nối) hoặc app ghi vào. Chỉ đọc phiên bản Sender/CH32 để khôi phục
// khi RAM chưa biết, rồi ghi lại chuỗi hiện tại (pushVersions bỏ qua nếu không đổi -> không lặp ghi).
// Đọc được định dạng mới "Receiver v3 | Sender v3 | CH32 v2 (*v3)" (số trong ngoặc bỏ qua) lẫn cũ "rx 2 / tx 2 / ch32 1".
// Chịu được chuỗi rỗng, số cũ kiểu "1" (chỉ rx) và "?".
static unsigned parseVersionAfter(const char* s, const char* tag)
{
    const char* p = s ? strstr(s, tag) : nullptr;
    if (!p) return 0;
    p += strlen(tag);
    if (*p == 'v') p++; // Định dạng mới "Sender v3"; số ngay sau tên nên không lấy nhầm số trong "(*v3)"
    unsigned v;
    return sscanf(p, "%u", &v) == 1 ? v : 0;
}

BLYNK_WRITE(VPIN_FW_VERSION)
{
    const char* s = param.asStr();
    unsigned v = parseVersionAfter(s, "Sender ");
    if (!v) v = parseVersionAfter(s, "tx ");
    if (!senderVer && v > 0 && v <= 0xFFFF) senderVer = v;
    v = parseVersionAfter(s, "CH32 ");
    if (!v) v = parseVersionAfter(s, "ch32 ");
    if (!ch32Ver && v > 0 && v <= 0xFF) ch32Ver = v;
    pushVersions();
}

BLYNK_CONNECTED()
{
    rtc.begin();
    // V10: lấy lại chuỗi cũ để khôi phục tx/ch32; server không trả thì loop() tự ghi sau 5 s
    versionsPushed = false;
    blynkConnectedMs = millis();
    Blynk.syncVirtual(VPIN_FW_VERSION);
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
    seedReleaseCfg();
    // persistent(true): SDK lưu SSID/mật khẩu (chỉ ghi khi đổi) để bản release (WiFiManager autoConnect) tự nối sau OTA
    WiFi.persistent(true);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    initEspNow();
    if (connectWiFi()) startNetworkServices();
    // Khi STA đã nối router thì kênh do router quyết định, ép kênh sẽ làm rớt Wi-Fi
    if (WiFi.status() != WL_CONNECTED) wifi_set_channel(WIFI_CHANNEL);
#else
#ifndef RELEASE_BUILD
    seedReleaseCfg();
#endif
    loadCfg();
    WiFi.mode(WIFI_AP_STA);

    const String apName = "Voc-Vach-IoT-Phao-" + String(EspClass::getChipId(), HEX);
    WiFi.softAP(apName.c_str());

    initEspNow();

    WiFiManager wm;
    wm.setConfigPortalTimeout(180);

    WiFiManagerParameter pToken("blynk", "Blynk token", cfg.token, 33);
    wm.addParameter(&pToken);
    WiFiManagerParameter pTmplId("tmplid", "Blynk Template ID", cfg.tmplId, sizeof(cfg.tmplId) - 1);
    WiFiManagerParameter pTmplName("tmplname", "Blynk Template Name", cfg.tmplName, sizeof(cfg.tmplName) - 1);
    wm.addParameter(&pTmplId);
    wm.addParameter(&pTmplName);
#ifdef RELEASE_BUILD
    WiFiManagerParameter pKey("key", "Ma chung SECRET_KEY (so, vd 0x1234ABCD; trung voi mach gui)", cfg.key, 11);
    wm.addParameter(&pKey);
    const bool needSetup = !cfg.token[0] || !cfg.key[0];
#else
    const bool needSetup = !cfg.token[0];
#endif

    // Thiếu token (hoặc mã chung) thì mở thẳng portal dù Wi-Fi đã lưu, để nhập cấu hình
    const bool connected = needSetup ? wm.startConfigPortal(apName.c_str()) : wm.autoConnect(apName.c_str());

    // Portal vừa lưu giá trị mới thì ghi EEPROM
    bool dirty = false;
    if (pToken.getValue()[0] && strcmp(pToken.getValue(), cfg.token) != 0)
    {
        strncpy(cfg.token, pToken.getValue(), sizeof(cfg.token) - 1);
        dirty = true;
    }
    if (pTmplId.getValue()[0] && strcmp(pTmplId.getValue(), cfg.tmplId) != 0)
    {
        strncpy(cfg.tmplId, pTmplId.getValue(), sizeof(cfg.tmplId) - 1);
        strcpy(g_tmplId, cfg.tmplId);
        dirty = true;
    }
    if (pTmplName.getValue()[0] && strcmp(pTmplName.getValue(), cfg.tmplName) != 0)
    {
        strncpy(cfg.tmplName, pTmplName.getValue(), sizeof(cfg.tmplName) - 1);
        strcpy(g_tmplName, cfg.tmplName);
        dirty = true;
    }
#ifdef RELEASE_BUILD
    if (pKey.getValue()[0] && strcmp(pKey.getValue(), cfg.key) != 0)
    {
        strncpy(cfg.key, pKey.getValue(), sizeof(cfg.key) - 1);
        g_secretKey = strtoul(cfg.key, nullptr, 0);
        dirty = true;
    }
#endif
    if (dirty) saveCfg();

    if (connected)
    {
        // 1. GIẢM NHIỆT: Tắt Access Point, chuyển hẳn sang Client
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);

        // 2. TỐI ƯU SÓNG: Giữ phần cứng RF mở 24/7 (Không miss gói tin nào từ Sender)
        WiFi.setSleepMode(WIFI_NONE_SLEEP);

        // 3. GIẢM NHIỆT: Hạ công suất phát Wi-Fi xuống 17.5 dBm vừa đủ mát
        WiFi.setOutputPower(20.5);

        if (cfg.token[0])
        {
            Blynk.config(cfg.token);
            blynkConfigured = true;
        }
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
    if (blynkConfigured && WiFi.status() == WL_CONNECTED)
    {
        Blynk.run();
    }
#endif

    // V10 chưa từng có giá trị trên server (sync không trả) -> tự ghi phiên bản sau 5 s
    if (!versionsPushed && Blynk.connected() && millis() - blynkConnectedMs > 5000) pushVersions();

    // Kiểm tra cập nhật: theo yêu cầu từ Blynk, lần đầu sau khởi động (10 s sau khi nối Blynk, để biết ngay bản
    // sender/CH32 trên release, kể cả ngay sau khi receiver tự cập nhật), rồi mỗi 6 giờ (không chạy khi vừa khôi phục trạng thái bơm)
    if (!restoring && Blynk.connected() &&
        (updateRequested || (lastUpdateCheckMs == 0 && millis() - blynkConnectedMs > 10000) ||
         millis() - lastUpdateCheckMs >= UPDATE_CHECK_INTERVAL_MS))
    {
        updateRequested = false;
        checkForUpdate();
        Blynk.virtualWrite(VPIN_CHECK_UPDATE, 0);
    }

    // GIẢM NHIỆT CPU: Cho CPU nghỉ 1ms mỗi lượt lặp (RF vẫn nhận sóng bình thường)
    delay(1);
}
