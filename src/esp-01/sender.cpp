#include "config.h"
#include <ESP8266WiFi.h>
#include <espnow.h>
#ifndef SENDER_TX_POWER_DBM
#define SENDER_TX_POWER_DBM 17
#endif
#include <SoftwareSerial.h>
#include <EEPROM.h>
#include <user_interface.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#include <WiFiClientSecureBearSSL.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

#ifdef RELEASE_BUILD
uint32_t g_secretKey = 0; // Nạp từ EEPROM (bản build local đã ghi sẵn), xem loadSecretKey()
#endif

ADC_MODE(ADC_VCC);

namespace
{
    struct ConfigData
    {
        uint8_t magic;
        uint8_t mac[6];
        uint8_t channel;
    };
}

static ConfigData sysConfig;
static struct_message myData;
static volatile bool deliverySuccess = false;
static volatile bool otaOrdered = false; // DATA_ACK có kèm lệnh OTA
static ota_message otaInfo;
static uint8_t broadcastMac[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Lưu config vào EEPROM (Tránh ghi lặp dữ liệu cũ)
static void saveConfigToEEPROM(const uint8_t* mac, const uint8_t channel)
{
    if (sysConfig.magic == EEPROM_MAGIC &&
        sysConfig.channel == channel &&
        memcmp(sysConfig.mac, mac, 6) == 0)
    {
        DBG_PRINTLN("Dbg: Config unchanged, skip writing to Flash.");
        return;
    }

    sysConfig.magic = EEPROM_MAGIC;
    memcpy(sysConfig.mac, mac, 6);
    sysConfig.channel = channel;

    EEPROM.begin(EEPROM_SIZE);
    EEPROM.put(EEPROM_ADDR, sysConfig);
    const bool ok = EEPROM.commit();
    EEPROM.end();

    DBG_PRINTF("Dbg: saveConfigToEEPROM() - MAC: %02X:%02X:%02X:%02X:%02X:%02X | CH: %d\n",
               sysConfig.mac[0], sysConfig.mac[1], sysConfig.mac[2],
               sysConfig.mac[3], sysConfig.mac[4], sysConfig.mac[5],
               sysConfig.channel);
    if (!ok)
    {
        DBG_PRINTLN("Dbg: EEPROM commit FAILED!");
    }
    else
    {
        DBG_PRINTLN("Dbg: EEPROM commit SUCCESS!");
    }
}

// Đọc cấu hình từ EEPROM
static bool loadConfigFromEEPROM()
{
    EEPROM.begin(EEPROM_SIZE);
    EEPROM.get(EEPROM_ADDR, sysConfig);
    EEPROM.end();

    if (sysConfig.magic == EEPROM_MAGIC && sysConfig.channel >= 1 && sysConfig.channel <= 13)
    {
        DBG_PRINTF("Dbg: Loaded EEPROM - MAC: %02X:%02X:%02X:%02X:%02X:%02X | CH: %d\n",
                   sysConfig.mac[0], sysConfig.mac[1], sysConfig.mac[2],
                   sysConfig.mac[3], sysConfig.mac[4], sysConfig.mac[5],
                   sysConfig.channel);
        return true;
    }

    DBG_PRINTLN("Dbg: EEPROM empty or invalid!");
    return false;
}

// Callback xử lý gói tin nhận về (ACK)
// ReSharper disable CppParameterMayBeConstPtrOrRef => Vì phải khớp với type callback của esp_now
// ReSharper disable once CppParameterNeverUsed => Dù có thể không dùng hết các tham số, nhưng phải giữ nguyên để đăng ký callback
static void OnDataRecv(uint8_t* mac, uint8_t* incomingData, const uint8_t len)
{
    // DATA_ACK kèm lệnh OTA dùng struct ota_message (dài hơn); còn lại là struct_message
    if (len == sizeof(ota_message))
    {
        ota_message o;
        memcpy(&o, incomingData, sizeof(o));
        if (o.key != SECRET_KEY || o.msg_type != DATA_ACK) return;
        if (o.ota)
        {
            o.ssid[sizeof(o.ssid) - 1] = 0;
            o.pass[sizeof(o.pass) - 1] = 0;
            memcpy(&otaInfo, &o, sizeof(o));
            otaOrdered = true;
        }
        memcpy(sysConfig.mac, mac, 6);
        deliverySuccess = true;
        return;
    }
    if (len != sizeof(struct_message)) return;

    struct_message inMsg;
    memcpy(&inMsg, incomingData, sizeof(inMsg));
    if (inMsg.key != SECRET_KEY) return;

    if (inMsg.msg_type == DISCOVERY_ACK || inMsg.msg_type == DATA_ACK)
    {
        memcpy(sysConfig.mac, mac, 6);
        deliverySuccess = true;
        DBG_PRINTF("Dbg: ACK received from %02X:%02X:%02X:%02X:%02X:%02X\n",
                   mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
}

// Đăng ký Peer ESP-NOW
static bool addPeerWithRetry(uint8_t* mac, const uint8_t channel)
{
    if (const int res = esp_now_add_peer(mac, ESP_NOW_ROLE_COMBO, channel, nullptr, 0); res != 0)
    {
        DBG_PRINTF("Dbg: Add peer failed, code %d\n", res);
        return false;
    }
    DBG_PRINTF("Dbg: Add peer OK (MAC: %02X:%02X... CH:%d)\n", mac[0], mac[1], channel);
    return true;
}

// Quét toàn bộ 13 channel Wi-Fi để tìm Receiver
static bool scanAndDiscover()
{
    DBG_PRINTLN("Dbg: --- STARTING SCAN (13->1) ---");
    myData.msg_type = DISCOVERY_REQ;

    for (int c = 13; c >= 1; c--)
    {
        DBG_PRINTF("Dbg: Scan CH %d...\n", c);
        wifi_set_channel(c);
        delay(CHANNEL_SETTLE_DELAY_MS);

        if (!addPeerWithRetry(broadcastMac, c))
            continue;

        deliverySuccess = false;
        esp_now_send(broadcastMac, reinterpret_cast<uint8_t*>(&myData), sizeof(myData));
        DBG_PRINTLN("Dbg: esp_now_send called");

        const unsigned long wait = millis();
        while (millis() - wait < SCAN_ACK_TIMEOUT_MS)
        {
            if (deliverySuccess)
            {
                DBG_PRINTF("Dbg: Found receiver on CH %d!\n", c);
                saveConfigToEEPROM(sysConfig.mac, c);
                esp_now_del_peer(broadcastMac);
                return true;
            }
            yield();
        }
        DBG_PRINTF("Dbg: No ACK on CH %d\n", c);
        esp_now_del_peer(broadcastMac);
    }
    DBG_PRINTLN("Dbg: Scan complete - no response.");
    return false;
}

// Serial mềm chỉ TX trên GPIO0 -> PA2 của CH32. Idle HIGH nên không làm ESP vào chế độ nạp lúc boot
static SoftwareSerial linkTx(-1, PIN_MCU_ACK);

// Nhận khung từ CH32 bằng cửa sổ trượt: CH32 lặp khung liên tục nên ESP có thể bắt đầu đọc giữa chừng.
// Khung hợp lệ khi byte đầu là 0x01/0x02/0x03, byte 2 là 0x04 và xor khớp. Trả byte trạng thái, 0 nếu hết giờ
static uint8_t waitFrameFromCh32()
{
    uint8_t win[LINK_FRAME_LEN] = {0};
    const unsigned long start = millis();
    while (millis() - start < LINK_WAIT_FRAME_MS)
    {
        while (Serial.available())
        {
            memmove(win, win + 1, LINK_FRAME_LEN - 1);
            win[LINK_FRAME_LEN - 1] = Serial.read();
            if ((win[0] != LINK_CH_FLOAT_EMPTY && win[0] != LINK_CH_FLOAT_FULL && win[0] != LINK_CH_MODE_LOGS) ||
                win[1] != LINK_CH_LOGS ||
                win[LINK_FRAME_LEN - 1] != link_xor(win, LINK_FRAME_LEN - 1))
                continue;

            myData.log_valid = 1;
            myData.log_wake = win[2] | (win[3] << 8);
            myData.log_noack = win[4] | (win[5] << 8);
            myData.log_fail = win[6] | (win[7] << 8);
            myData.log_float = win[8] | (win[9] << 8);
            myData.log_last = win[10];
            return win[0];
        }
        yield();
        EspClass::wdtFeed();
    }
    return 0;
}

// Gửi mã tới CH32 rồi lặp lại (CH32 có thể đang bận gửi khung nên lỡ byte) cho tới khi CH32 cắt nguồn
// Với 0xA0 thì dừng khi CH32 ngừng gửi khung (RX im lặng)
static void ackGotFrame()
{
    for (uint8_t i = 0; i < 10; i++)
    {
        linkTx.write(LINK_ESP_GOT);
        delay(8);
        if (!Serial.available()) break;
        while (Serial.available()) Serial.read();
    }
}

// Báo CH32 và đứng chờ bị cắt nguồn (tránh đơ Watchdog)
[[noreturn]] static void finishAndShutdown(const uint8_t code)
{
    EspClass::wdtFeed();

    DBG_PRINTF("Dbg: Finishing, send code 0x%02X to CH32...\n", code);
    linkTx.write(code);
    delay(SHUTDOWN_DELAY_MS);

    EspClass::wdtFeed();
    WiFi.disconnect(true);
    EspClass::wdtFeed();
    WiFi.mode(WIFI_OFF);
    EspClass::wdtFeed();

    DBG_FLUSH();
    EspClass::wdtFeed();

    while (true)
    {
        linkTx.write(code);
        delay(5);
        EspClass::wdtFeed();
    }
}

// Giữ nguồn: mỗi 0xA3 CH32 gia hạn lại ESP_OTA_TIMEOUT_MS (120 s) tính từ lúc nhận
static void holdPower()
{
    static unsigned long last = 0;
    if (last == 0 || millis() - last >= SENDER_OTA_HOLD_MS)
    {
        linkTx.write(LINK_ESP_OTA_HOLD);
        last = millis() | 1;
    }
    EspClass::wdtFeed();
}

// Tới đây gói trạng thái phao ĐÃ được receiver ACK. Kết nối Wi-Fi của receiver, tải sender.bin từ GitHub.
// Thành công: ghi flash xong, báo xong để CH32 cắt nguồn, bản mới chạy ở lần thức sau. Lỗi: 0xA2 (CH32 cắt nguồn)
[[noreturn]] static void runOtaThenShutdown()
{
    DBG_PRINTF("Dbg: OTA order, SSID=%s CH=%d\n", otaInfo.ssid, otaInfo.channel);
    holdPower();
    esp_now_deinit();
    WiFi.mode(WIFI_STA);
    WiFi.begin(otaInfo.ssid, otaInfo.pass, otaInfo.channel);

    const unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < SENDER_WIFI_TIMEOUT_MS)
    {
        holdPower();
        delay(50);
    }
    if (WiFi.status() != WL_CONNECTED)
    {
        DBG_PRINTLN("Dbg: OTA Wi-Fi timeout");
        finishAndShutdown(LINK_ESP_SEND_FAIL);
    }

    BearSSL::WiFiClientSecure client;
    client.setInsecure();
    // GitHub không hỗ trợ MFLN: probe thất bại thì dùng bộ đệm RX 16 KB (cần ~20 KB heap trống)
    if (!client.probeMaxFragmentLength("github.com", 443, 1024))
        client.setBufferSizes(16384, 512);
    holdPower();

    ESPhttpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    ESPhttpUpdate.rebootOnUpdate(false); // Tự báo CH32 trước khi tắt, không reboot (CH32 đã ngừng lặp khung nên reboot sẽ báo lỗi)
    ESPhttpUpdate.onProgress([](int, int) { holdPower(); });
    const t_httpUpdate_return ret = ESPhttpUpdate.update(client, UPDATE_BASE_URL "sender.bin");
    DBG_PRINTF("Dbg: OTA result %d\n", ret);
    finishAndShutdown(ret == HTTP_UPDATE_OK ? LINK_ESP_DONE : LINK_ESP_SEND_FAIL);
}

// ---------- Chế độ logs: softAP Phao-Logs-XXXX, trang chỉ đọc ----------
static ESP8266WebServer* logsServer = nullptr;
static unsigned long logsStart = 0;
static bool logsExit = false;

static unsigned long logsRemainS()
{
    const unsigned long used = millis() - logsStart;
    return used >= LOGS_AP_DURATION_MS ? 0 : (LOGS_AP_DURATION_MS - used) / 1000;
}

static const char* wakeReasonText(const uint8_t r)
{
    switch (r)
    {
    case LINK_CH_FLOAT_EMPTY: return "Phao cạn (bật bơm)";
    case LINK_CH_FLOAT_FULL: return "Phao đầy (tắt bơm)";
    case LINK_CH_MODE_LOGS: return "Chế độ logs";
    default: return "Chưa có";
    }
}

static void handleLogsJson()
{
    char buf[200];
    snprintf(buf, sizeof(buf),
             "{\"wake\":%u,\"noack\":%u,\"fail\":%u,\"float_err\":%u,\"last_wake\":%u,"
             "\"vcc_mv\":%u,\"fw\":%u,\"remain_s\":%lu}",
             myData.log_wake, myData.log_noack, myData.log_fail, myData.log_float, myData.log_last,
             myData.vcc_mv, FW_VERSION_SENDER, logsRemainS());
    logsServer->send(200, "application/json", buf);
}

static void handleLogsRoot()
{
    char buf[1200];
    snprintf(buf, sizeof(buf),
             "<!DOCTYPE html><html lang=\"vi\"><head><meta charset=\"utf-8\">"
             "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
             "<meta http-equiv=\"refresh\" content=\"15\"><title>Phao - Logs</title>"
             "<style>body{font-family:sans-serif;max-width:420px;margin:16px auto;padding:0 12px}"
             "td{padding:4px 8px;border-bottom:1px solid #ddd}td:last-child{text-align:right;font-weight:bold}"
             "button{margin-top:16px;padding:10px 24px;font-size:16px}</style></head><body>"
             "<h2>Phao điện - Logs</h2><table>"
             "<tr><td>Số lần thức</td><td>%u</td></tr>"
             "<tr><td>ESP không trả lời</td><td>%u</td></tr>"
             "<tr><td>Gửi ESP-NOW lỗi</td><td>%u</td></tr>"
             "<tr><td>Lỗi phao (cả 2 cùng đóng)</td><td>%u</td></tr>"
             "<tr><td>Lý do thức gần nhất</td><td>%s</td></tr>"
             "<tr><td>VCC</td><td>%u mV</td></tr>"
             "<tr><td>Phiên bản sender</td><td>%u</td></tr>"
             "<tr><td>Thời gian còn lại</td><td>%lu s</td></tr></table>"
             "<form action=\"/exit\"><button>Thoát</button></form>"
             "<p><a href=\"/json\">JSON</a></p></body></html>",
             myData.log_wake, myData.log_noack, myData.log_fail, myData.log_float, wakeReasonText(myData.log_last),
             myData.vcc_mv, FW_VERSION_SENDER, logsRemainS());
    logsServer->send(200, "text/html; charset=utf-8", buf);
}

static void handleLogsExit()
{
    logsServer->send(200, "text/html; charset=utf-8",
                     "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
                     "<h3>Đã thoát chế độ logs. Phao tắt Wi-Fi.</h3></body></html>");
    logsExit = true;
}

// CH32 gửi 0x03: không gửi ESP-NOW, không đổi bơm. Phát softAP mở LOGS_AP_DURATION_MS (giữ nguồn bằng 0xA3),
// hết giờ hoặc bấm Thoát thì báo 0xA1 để CH32 cắt nguồn
[[noreturn]] static void runLogsApThenShutdown()
{
    holdPower();
    esp_now_deinit();

    uint8_t mac[6];
    WiFi.macAddress(mac);
    char ssid[20];
    snprintf(ssid, sizeof(ssid), "Phao-Logs-%02X%02X", mac[4], mac[5]);

    WiFi.mode(WIFI_AP);
    WiFi.softAP(ssid);
    DBG_PRINTF("Dbg: Logs AP %s, IP %s\n", ssid, WiFi.softAPIP().toString().c_str());

    DNSServer dns; // Captive: mọi tên miền trỏ về 192.168.4.1 để điện thoại tự mở trang
    dns.start(53, "*", WiFi.softAPIP());

    ESP8266WebServer server(80);
    logsServer = &server;
    server.on("/", handleLogsRoot);
    server.on("/json", handleLogsJson);
    server.on("/exit", handleLogsExit);
    server.onNotFound(handleLogsRoot);
    server.begin();

    logsStart = millis();
    while (!logsExit && millis() - logsStart < LOGS_AP_DURATION_MS)
    {
        dns.processNextRequest();
        server.handleClient();
        holdPower();
        delay(2);
    }

    // Cho trang "Đã thoát" kịp gửi hết rồi mới tắt AP
    const unsigned long t = millis();
    while (millis() - t < 300)
    {
        server.handleClient();
        delay(2);
    }
    server.stop();
    dns.stop();
    WiFi.softAPdisconnect(true);
    DBG_PRINTLN("Dbg: Logs AP closed");
    finishAndShutdown(LINK_ESP_DONE);
}

// Gói trạng thái đã được ACK: có lệnh OTA thì cập nhật, không thì báo xong
[[noreturn]] static void onStatusAcked()
{
    if (otaOrdered) runOtaThenShutdown();
    finishAndShutdown(LINK_ESP_DONE);
}

// Nạp mã chung SECRET_KEY khi RELEASE_BUILD; build local thì ghi mã vào EEPROM để bản release (OTA) dùng lại
static void syncSecretKey()
{
    EEPROM.begin(EEPROM_SIZE);
    uint8_t magic = EEPROM.read(EEPROM_KEY_ADDR);
    uint32_t stored = 0;
    EEPROM.get(EEPROM_KEY_ADDR + 1, stored);
#ifdef RELEASE_BUILD
    g_secretKey = magic == EEPROM_MAGIC ? stored : 0;
#else
    if (magic != EEPROM_MAGIC || stored != SECRET_KEY)
    {
        EEPROM.write(EEPROM_KEY_ADDR, EEPROM_MAGIC);
        EEPROM.put(EEPROM_KEY_ADDR + 1, static_cast<uint32_t>(SECRET_KEY));
        EEPROM.commit();
    }
#endif
    EEPROM.end();
}

void setup()
{
    // Serial phần cứng nhận khung từ CH32 (RX = GPIO3). Debug in chung cổng này (TX = GPIO1)
    Serial.begin(LINK_BAUD_CH32_TO_ESP, SERIAL_8N1, SERIAL_FULL);
    linkTx.begin(LINK_BAUD_ESP_TO_CH32);
    syncSecretKey();

    // Giảm công suất RF để tiết kiệm pin
    WiFi.setOutputPower(SENDER_TX_POWER_DBM);

    DBG_PRINTLN("\n\n--- SENDER (NO RTC) ---");

    // Đo điện áp VCC trước khi bật WiFi/ESP-NOW để tránh dòng xung của RF làm sụt rail
    uint32_t vcc_acc = 0;
    for (int i = 0; i < 8; i++)
    {
        vcc_acc += EspClass::getVcc();
        delay(1);
    }
    uint32_t avg = vcc_acc / 8 + VCC_SS8550_OFFSET;
    if (avg > BATTERY_MAX) avg = BATTERY_MAX;
    if (avg < BATTERY_CRITICAL) avg = BATTERY_CRITICAL;
    myData.battery_voltage = avg;
    myData.vcc_mv = vcc_acc / 8; // VCC thô để receiver quyết định OTA
    myData.fw_version = FW_VERSION_SENDER;
    DBG_PRINTF("Dbg: VCC = %d mV\n", myData.battery_voltage);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();

    if (esp_now_init() != 0)
    {
        DBG_PRINTLN("Dbg: ESP-NOW Init Fail");
        finishAndShutdown(LINK_ESP_SEND_FAIL);
    }

    esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
    esp_now_register_recv_cb(OnDataRecv);

    myData.key = SECRET_KEY;
    myData.msg_type = DATA_SEND;

    // Chờ khung phao + bộ đếm từ CH32
    const uint8_t frameState = waitFrameFromCh32();
    if (frameState == 0)
    {
        DBG_PRINTLN("Dbg: No frame from CH32.");
        finishAndShutdown(LINK_ESP_SEND_FAIL);
    }
    ackGotFrame();
    if (frameState == LINK_CH_MODE_LOGS) runLogsApThenShutdown();
    myData.status = frameState == LINK_CH_FLOAT_EMPTY ? PUMP_ON : PUMP_OFF;
    DBG_PRINTF("Dbg: Status to send: %s\n", myData.status == PUMP_ON ? "ON" : "OFF");

    // ---------- 1. QUICK SEND ----------
    if (loadConfigFromEEPROM())
    {
        DBG_PRINTF("Dbg: Quick send on CH %d...\n", sysConfig.channel);
        wifi_set_channel(sysConfig.channel);
        delay(CHANNEL_SETTLE_DELAY_MS);

        if (addPeerWithRetry(sysConfig.mac, sysConfig.channel))
        {
            for (uint8_t retry = 0; retry < QUICK_SEND_RETRIES; retry++)
            {
                DBG_PRINTF("Dbg: Quick retry %d/%d\n", retry + 1, QUICK_SEND_RETRIES);
                deliverySuccess = false;
                esp_now_send(sysConfig.mac, reinterpret_cast<uint8_t*>(&myData), sizeof(myData));
                DBG_PRINTLN("Dbg: esp_now_send called");

                const unsigned long start = millis();
                while (millis() - start < ACK_TIMEOUT_MS)
                {
                    if (deliverySuccess)
                    {
                        DBG_PRINTLN("Dbg: Quick send SUCCESS! ACK received.");
                        onStatusAcked();
                    }
                    yield();
                    EspClass::wdtFeed();
                }
                DBG_PRINTF("Dbg: Quick retry %d - no ACK\n", retry + 1);
                delay(RETRY_DELAY_MS);
            }
        }
        DBG_PRINTLN("Dbg: Quick send FAILED (no ACK or peer error).");
    }

    // ---------- 2. SCAN & DATA SEND ----------
    if (!deliverySuccess)
    {
        if (scanAndDiscover())
        {
            DBG_PRINTLN("Dbg: Found receiver, sending DATA_SEND...");
            myData.msg_type = DATA_SEND;
            wifi_set_channel(sysConfig.channel);
            delay(CHANNEL_SETTLE_DELAY_MS);

            if (addPeerWithRetry(sysConfig.mac, sysConfig.channel))
            {
                for (uint8_t retry = 0; retry < DATA_SEND_RETRIES; retry++)
                {
                    DBG_PRINTF("Dbg: Data retry %d/%d\n", retry + 1, DATA_SEND_RETRIES);
                    deliverySuccess = false;
                    esp_now_send(sysConfig.mac, reinterpret_cast<uint8_t*>(&myData), sizeof(myData));
                    DBG_PRINTLN("Dbg: esp_now_send called");

                    const unsigned long start = millis();
                    while (millis() - start < ACK_TIMEOUT_MS)
                    {
                        if (deliverySuccess)
                        {
                            DBG_PRINTLN("Dbg: DATA_SEND after scan SUCCESS!");
                            onStatusAcked();
                        }
                        yield();
                    }
                    DBG_PRINTF("Dbg: Data retry %d - no ACK\n", retry + 1);
                    delay(RETRY_DELAY_MS);
                }
                DBG_PRINTLN("Dbg: DATA_SEND after scan FAILED (no ACK).");
            }
        }
        else
        {
            DBG_PRINTLN("Dbg: Scan failed, receiver likely OFF.");
        }
    }

    DBG_PRINTLN("Dbg: All attempts failed. Shutting down.");
    finishAndShutdown(LINK_ESP_SEND_FAIL);
}

void loop()
{
}
