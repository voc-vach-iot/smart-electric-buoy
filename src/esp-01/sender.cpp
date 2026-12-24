#include "config.h"
#include <ESP8266WiFi.h>
#include <espnow.h>
#ifndef SENDER_TX_POWER_DBM
#define SENDER_TX_POWER_DBM 20.5
#endif
#include <EEPROM.h>
#include <user_interface.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#include <WiFiClientSecureBearSSL.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <flash_hal.h>
#include "ch32_boot_protocol.h"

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

// UART1 phần cứng, chỉ TX, trên GPIO2 -> PA2 của CH32 (PIN_MCU_ACK). Idle HIGH (GPIO2 phải HIGH lúc boot).
// Chỉ mở trong setup() nên chân chỉ thành U1TXD sau khi boot xong (trước đó core để INPUT, xem link_protocol.h)
#define linkTx Serial1

// Mọi lệnh ESP->CH32 gửi 2 lần liền: app CH32 mới cần 2 lần cho 0xA4/0xA5 và mọi lệnh sau 0xA5 (lọc rác log ROM trên GPIO2)
static void linkSend(const uint8_t code)
{
    linkTx.write(code);
    delay(LINK_CMD_REPEAT_GAP_MS);
    linkTx.write(code);
}

// waitFrameFromCh32() trả giá trị này khi CH32 đang ở updater (READY, payload ở bootReady) thay vì khung trạng thái
#define FRAME_UPDATER_READY 0xFF
static uint8_t bootReady[CH32_BOOT_LEN_READY]; // [proto][lý do][phiên bản app lo][hi][kích thước trang][số trang]

static bool isLinkFrame(const uint8_t* f, const uint8_t len)
{
    return (f[0] == LINK_CH_FLOAT_EMPTY || f[0] == LINK_CH_FLOAT_FULL || f[0] == LINK_CH_MODE_LOGS ||
            f[0] == LINK_CH_BOOT_REPORT) &&
        f[1] == LINK_CH_LOGS && f[len - 1] == link_xor(f, len - 1);
}

static void takeLinkFrame(const uint8_t* f, const uint8_t len)
{
    myData.log_valid = 1;
    myData.log_wake = f[2] | (f[3] << 8);
    myData.log_noack = f[4] | (f[5] << 8);
    myData.log_fail = f[6] | (f[7] << 8);
    myData.log_float = f[8] | (f[9] << 8);
    myData.log_last = f[10];
    myData.ch32_ver = len == LINK_FRAME_LEN ? f[11] : 0; // App cũ không gửi phiên bản
}

// Nhận khung từ CH32 bằng cửa sổ trượt: CH32 lặp khung liên tục nên ESP có thể bắt đầu đọc giữa chừng.
// Khung hợp lệ khi byte đầu là 0x01/0x02/0x03, byte 2 là 0x04 và xor khớp. Nhận cả khung kiểu cũ (app CH32 trước bước 7b,
// thiếu byte phiên bản): thấy khung cũ thì chờ thêm LINK_V1_GRACE_MS, có khung mới thì ưu tiên (12 byte đầu khung mới
// đôi khi trùng dạng khung cũ). Cùng lúc nghe READY của updater (chế độ cứu).
// Trả byte trạng thái, FRAME_UPDATER_READY, hoặc 0 nếu hết giờ
static uint8_t waitFrameFromCh32()
{
    uint8_t win[LINK_FRAME_LEN] = {0};
    uint8_t v1[LINK_FRAME_LEN_V1];
    bool haveV1 = false;
    unsigned long v1At = 0;
    ch32_boot_rx_t boot = {};
    // Vừa tự reset mềm sau OTA (0xA5): CH32 đang im ESP_REBOOT_QUIET_MS (tính từ 0xA5, gồm lúc eboot chép ảnh) nên chờ lâu hơn
    const unsigned long waitMs = ESP.getResetInfoPtr()->reason == REASON_SOFT_RESTART ? LINK_WAIT_FRAME_AFTER_OTA_MS
                                                                                      : LINK_WAIT_FRAME_MS;
    const unsigned long start = millis();
    while (haveV1 || millis() - start < waitMs)
    {
        if (haveV1 && millis() - v1At >= LINK_V1_GRACE_MS)
        {
            takeLinkFrame(v1, LINK_FRAME_LEN_V1);
            return v1[0];
        }
        while (Serial.available())
        {
            const uint8_t b = Serial.read();
            memmove(win, win + 1, LINK_FRAME_LEN - 1);
            win[LINK_FRAME_LEN - 1] = b;
            if (ch32_boot_rx_feed(&boot, b) == CH32_BOOT_RSP_READY)
            {
                memcpy(bootReady, boot.buf + 2, sizeof(bootReady));
                return FRAME_UPDATER_READY;
            }
            if (isLinkFrame(win, LINK_FRAME_LEN))
            {
                takeLinkFrame(win, LINK_FRAME_LEN);
                return win[0];
            }
            if (!haveV1 && isLinkFrame(win + 1, LINK_FRAME_LEN_V1))
            {
                memcpy(v1, win + 1, sizeof(v1));
                haveV1 = true;
                v1At = millis();
            }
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
        linkSend(LINK_ESP_GOT);
        delay(5);
        if (!Serial.available()) break;
        while (Serial.available()) Serial.read();
    }
}

// Báo CH32 và đứng chờ bị cắt nguồn (tránh đơ Watchdog)
[[noreturn]] static void finishAndShutdown(const uint8_t code)
{
    EspClass::wdtFeed();

    DBG_PRINTF("Dbg: Finishing, send code 0x%02X to CH32...\n", code);
    linkSend(code);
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
        linkSend(code);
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
        linkSend(LINK_ESP_OTA_HOLD);
        last = millis() | 1;
    }
    EspClass::wdtFeed();
}

// Kết nối Wi-Fi của receiver (SSID/mật khẩu/kênh trong otaInfo). keep() giữ nguồn trong lúc chờ
static bool connectOtaWifi(void (*keep)())
{
    DBG_PRINTF("Dbg: OTA order %d, SSID=%s CH=%d\n", otaInfo.ota, otaInfo.ssid, otaInfo.channel);
    keep();
    esp_now_deinit();
    WiFi.mode(WIFI_STA);
    WiFi.begin(otaInfo.ssid, otaInfo.pass, otaInfo.channel);

    const unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < SENDER_WIFI_TIMEOUT_MS)
    {
        keep();
        delay(50);
    }
    DBG_PRINTF("Dbg: OTA Wi-Fi %s\n", WiFi.status() == WL_CONNECTED ? "OK" : "timeout");
    return WiFi.status() == WL_CONNECTED;
}

static void setupTlsClient(BearSSL::WiFiClientSecure& client)
{
    client.setInsecure();
    // GitHub không hỗ trợ MFLN: probe thất bại thì dùng bộ đệm RX 16 KB (cần ~20 KB heap trống)
    if (!client.probeMaxFragmentLength("github.com", 443, 1024))
        client.setBufferSizes(16384, 512);
}

static void wifiOff()
{
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
}

// Tới đây gói trạng thái phao ĐÃ được receiver ACK. Kết nối Wi-Fi của receiver, tải sender.bin.gz từ GitHub
// (Updater của core nhận ảnh gzip, kiểm chỗ trống theo kích thước nén, eboot giải nén khi khởi động lại).
// Thành công: báo 0xA5 rồi reset mềm. Lệnh chép ảnh của eboot nằm trong RTC memory, MẤT nếu cắt nguồn (core_esp8266_eboot_command.cpp),
// nên không để CH32 cắt nguồn: CH32 giữ nguồn qua lúc eboot chép, rồi bản mới gửi khung (kèm phiên bản mới) ngay trong lần thức này.
// Lỗi: 0xA2 (CH32 cắt nguồn)
[[noreturn]] static void runOtaThenShutdown()
{
    if (!connectOtaWifi(holdPower)) finishAndShutdown(LINK_ESP_SEND_FAIL);

    BearSSL::WiFiClientSecure client;
    setupTlsClient(client);
    holdPower();

    ESPhttpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    ESPhttpUpdate.rebootOnUpdate(false); // Tự báo CH32 (0xA5) rồi mới reset
    ESPhttpUpdate.onProgress([](int, int) { holdPower(); });
    const t_httpUpdate_return ret = ESPhttpUpdate.update(client, UPDATE_BASE_URL "sender.bin.gz");
    DBG_PRINTF("Dbg: OTA result %d\n", ret);
    if (ret != HTTP_UPDATE_OK) finishAndShutdown(LINK_ESP_SEND_FAIL);
    linkSend(LINK_ESP_REBOOT);
    linkTx.flush();
    DBG_FLUSH();
    ESP.restart();
    while (true) {}
}

// ---------- Cập nhật CH32 (docs/ch32-updater.md, include/ch32_boot_protocol.h) ----------
// Vùng lưu ch32.bin trong flash ESP (sender không có FS). eagle.flash.1m.ld: sketch từ 0x00000, FS rỗng tại 0xFB000,
// EEPROM 0xFB000-0xFBFFF, RF cal 0xFC000, cấu hình Wi-Fi SDK 0xFD000-0xFFFFF. Lấy 4 sector ngay dưới FS_start:
//   0xF7000-0xFAFFF: ảnh (tối đa 14272 B) từ 0xF7000, bản ghi Ch32ImageRecord 16 B ở 0xFAFF0 (cuối vùng)
// Địa chỉ tính lúc chạy từ ký hiệu linker _FS_start, và kiểm không đè sketch đang chạy (ESP.getSketchSize()).
// OTA sender ghi bản tạm sát dưới FS_start nên sẽ đè vùng này: bản ghi hỏng = không có ảnh, lần sau tải lại.
struct Ch32ImageRecord
{
    uint32_t magic; // CH32_STORE_MAGIC
    uint32_t len;
    uint32_t crc;   // CRC32 (zlib) của len byte ảnh
    uint32_t version;
};
#define CH32_STORE_MAGIC   0x49323343UL // "C32I"
#define CH32_STORE_SECTORS 4
static_assert(CH32_APP_MAX_SIZE + sizeof(Ch32ImageRecord) <= CH32_STORE_SECTORS * SPI_FLASH_SEC_SIZE, "vùng lưu ch32.bin chật");

static uint32_t ch32StoreEnd() { return FS_start - 0x40200000UL; }
static uint32_t ch32StoreBase() { return ch32StoreEnd() - CH32_STORE_SECTORS * SPI_FLASH_SEC_SIZE; }
static uint32_t ch32RecordAddr() { return ch32StoreEnd() - sizeof(Ch32ImageRecord); }

static bool ch32StoreUsable()
{
    const uint32_t sketchEnd = (EspClass::getSketchSize() + SPI_FLASH_SEC_SIZE - 1) & ~(SPI_FLASH_SEC_SIZE - 1);
    return ch32StoreBase() >= sketchEnd && ch32StoreBase() % SPI_FLASH_SEC_SIZE == 0;
}

// Đọc lại ảnh trên flash: độ dài trong vùng app, magic APPH + phiên bản ở đầu ảnh (0 = không kiểm), tính CRC32
static bool ch32CheckStored(const uint32_t len, const uint32_t expectVer, uint32_t* crcOut, uint32_t* verOut)
{
    if (len <= CH32_APP_HEADER_OFFSET + sizeof(ch32_app_header_t) || len > CH32_APP_MAX_SIZE) return false;
    ch32_app_header_t h;
    if (!EspClass::flashRead(ch32StoreBase() + CH32_APP_HEADER_OFFSET, reinterpret_cast<uint32_t*>(&h), sizeof(h)))
        return false;
    if (h.magic != CH32_APP_MAGIC || (expectVer && h.version != expectVer)) return false;

    uint32_t crc = 0xFFFFFFFFUL;
    uint32_t buf[64];
    for (uint32_t off = 0; off < len; off += sizeof(buf))
    {
        const uint32_t n = min<uint32_t>(sizeof(buf), len - off);
        if (!EspClass::flashRead(ch32StoreBase() + off, buf, sizeof(buf))) return false;
        crc = ch32_crc32_update(crc, reinterpret_cast<const uint8_t*>(buf), n);
    }
    *crcOut = ~crc;
    *verOut = h.version;
    return true;
}

// Ảnh đã lưu còn dùng được (bản ghi đúng và CRC trên flash khớp)
static bool ch32LoadRecord(Ch32ImageRecord& r)
{
    if (!ch32StoreUsable() || !EspClass::flashRead(ch32RecordAddr(), reinterpret_cast<uint32_t*>(&r), sizeof(r)))
        return false;
    uint32_t crc, ver;
    return r.magic == CH32_STORE_MAGIC && ch32CheckStored(r.len, r.version, &crc, &ver) && crc == r.crc;
}

// Ảnh bị updater từ chối (sai CRC/thiếu đầu ảnh): xóa magic bản ghi (ghi 0, không cần xóa sector) để lần sau tải lại
static void ch32DropRecord()
{
    const uint32_t zero = 0;
    EspClass::flashWrite(ch32RecordAddr(), &zero, sizeof(zero));
}

// Wi-Fi đã kết nối. Tải UPDATE_BASE_URL "ch32.bin" thẳng vào vùng lưu, kiểm rồi ghi bản ghi. keep() giữ nguồn
static bool ch32Download(const uint8_t expectVer, void (*keep)(), Ch32ImageRecord& r)
{
    if (!ch32StoreUsable()) return false;
    for (uint32_t i = 0; i < CH32_STORE_SECTORS; i++)
    {
        if (!EspClass::flashEraseSector(ch32StoreBase() / SPI_FLASH_SEC_SIZE + i)) return false;
        keep();
    }

    BearSSL::WiFiClientSecure client;
    setupTlsClient(client);
    keep();
    HTTPClient http;
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setTimeout(CH32_DL_STALL_MS);
    if (!http.begin(client, UPDATE_BASE_URL "ch32.bin")) return false;
    const int code = http.GET();
    keep();
    const int len = http.getSize();
    DBG_PRINTF("Dbg: ch32.bin HTTP %d, %d B, heap %u\n", code, len, EspClass::getFreeHeap());
    if (code != HTTP_CODE_OK || len <= 0 || len > static_cast<int>(CH32_APP_MAX_SIZE))
    {
        http.end();
        return false;
    }

    // Ghi từng khối 256 B căn 4 byte; khối cuối đệm 0xFF (flash đã xóa cũng là 0xFF)
    WiFiClient* stream = http.getStreamPtr();
    uint8_t buf[256] __attribute__((aligned(4)));
    uint32_t got = 0, fill = 0;
    unsigned long lastRx = millis();
    while (got + fill < static_cast<uint32_t>(len) && millis() - lastRx < CH32_DL_STALL_MS)
    {
        keep();
        const size_t want = min<size_t>(sizeof(buf) - fill, len - got - fill);
        const size_t avail = min<size_t>(want, stream->available());
        if (avail == 0)
        {
            if (!http.connected()) break;
            delay(1);
            continue;
        }
        const int n = stream->read(buf + fill, avail);
        if (n <= 0) continue;
        fill += n;
        lastRx = millis();
        if (fill == sizeof(buf) || got + fill == static_cast<uint32_t>(len))
        {
            const uint32_t padded = (fill + 3) & ~3U;
            memset(buf + fill, 0xFF, padded - fill);
            if (!EspClass::flashWrite(ch32StoreBase() + got, reinterpret_cast<uint32_t*>(buf), padded)) break;
            got += fill;
            fill = 0;
        }
    }
    http.end();
    if (got != static_cast<uint32_t>(len)) return false;

    r.magic = CH32_STORE_MAGIC;
    r.len = len;
    if (!ch32CheckStored(r.len, expectVer, &r.crc, &r.version)) return false;
    DBG_PRINTF("Dbg: ch32.bin OK v%u, CRC %08X\n", r.version, r.crc);
    return EspClass::flashWrite(ch32RecordAddr(), reinterpret_cast<uint32_t*>(&r), sizeof(r));
}

static uint8_t bootLastNak = 0; // Mã lỗi NAK gần nhất của updater

static void bootSend(const uint8_t cmd, const uint8_t* payload, const uint8_t len)
{
    uint8_t f[CH32_BOOT_FRAME_OVERHEAD + CH32_BOOT_LEN_PAGE];
    const uint32_t n = ch32_boot_frame(f, CH32_BOOT_SOF_REQ, cmd, payload, len);
    linkTx.write(f, n); // Gửi liền một lượt: updater chỉ chịu hở <= 5 ms giữa 2 byte (FIFO UART1 giữ nhịp, không bị WiFi chen)
    linkTx.flush();     // Chờ ra hết rồi mới tính giờ chờ trả lời (như serial mềm cũ)
}

// Chờ một khung từ updater tối đa timeoutMs. Trả mã khung (0 nếu hết giờ), payload chép vào pl (6 B)
static uint8_t bootRecv(uint8_t* pl, const uint32_t timeoutMs)
{
    ch32_boot_rx_t rx = {};
    const unsigned long start = millis();
    while (millis() - start < timeoutMs)
    {
        while (Serial.available())
        {
            const uint8_t code = ch32_boot_rx_feed(&rx, Serial.read());
            if (code)
            {
                memcpy(pl, rx.buf + 2, CH32_BOOT_LEN_READY);
                return code;
            }
        }
        yield();
        EspClass::wdtFeed();
    }
    return 0;
}

// Gửi lệnh rồi chờ trả lời: PING -> READY, còn lại -> ACK(cmd, arg). Hết giờ hoặc NAK FRAME/FLASH thì gửi lại;
// NAK khác (RANGE, STATE, CRC, IMAGE...) gửi lại vô ích -> trả false ngay
static bool bootTransact(const uint8_t cmd, const uint8_t* payload, const uint8_t len, const uint8_t arg)
{
    for (uint8_t t = 0; t < CH32_BOOT_RETRIES; t++)
    {
        while (Serial.available()) Serial.read(); // Bỏ READY tự phát/trả lời cũ
        bootSend(cmd, payload, len);
        const unsigned long start = millis();
        for (unsigned long used = 0; used < CH32_BOOT_ESP_REPLY_TIMEOUT_MS; used = millis() - start)
        {
            uint8_t pl[CH32_BOOT_LEN_READY];
            const uint8_t code = bootRecv(pl, CH32_BOOT_ESP_REPLY_TIMEOUT_MS - used);
            if (code == 0) break;
            if (cmd == CH32_BOOT_CMD_PING && code == CH32_BOOT_RSP_READY) return true;
            if (code == CH32_BOOT_RSP_ACK && pl[0] == cmd && pl[1] == arg) return true;
            if (code == CH32_BOOT_RSP_NAK)
            {
                bootLastNak = pl[1];
                DBG_PRINTF("Dbg: NAK cmd %02X err %d\n", cmd, pl[1]);
                if (pl[1] != CH32_BOOT_ERR_FRAME && pl[1] != CH32_BOOT_ERR_FLASH) return false;
                break;
            }
            // READY tự phát (updater chưa thấy khung nào) hoặc trả lời lệch: đọc tiếp
        }
    }
    return false;
}

// Đã vào updater: PING -> START -> PAGE 0..N-1 (chờ ACK từng trang) -> END. Lỗi giữa chừng thì làm lại từ START
static bool ch32Flash(const Ch32ImageRecord& r)
{
    const uint32_t pages = ch32_boot_page_count(r.len);
    for (uint8_t attempt = 0; attempt < CH32_FLASH_ATTEMPTS; attempt++)
    {
        bootLastNak = 0;
        uint8_t pl[CH32_BOOT_LEN_PAGE];
        if (!bootTransact(CH32_BOOT_CMD_PING, nullptr, 0, 0)) continue;
        ch32_put_u32le(pl, r.len);
        if (!bootTransact(CH32_BOOT_CMD_START, pl, CH32_BOOT_LEN_START, 0)) continue;

        uint32_t i = 0;
        for (; i < pages; i++)
        {
            uint32_t page[CH32_PAGE_SIZE / 4];
            if (!EspClass::flashRead(ch32StoreBase() + i * CH32_PAGE_SIZE, page, sizeof(page))) break;
            ch32_boot_page_payload(pl, i, reinterpret_cast<const uint8_t*>(page), r.len);
            if (!bootTransact(CH32_BOOT_CMD_PAGE, pl, CH32_BOOT_LEN_PAGE, static_cast<uint8_t>(i))) break;
        }
        if (i < pages) continue;

        ch32_put_u32le(pl, r.len);
        ch32_put_u32le(pl + 4, r.crc);
        if (bootTransact(CH32_BOOT_CMD_END, pl, CH32_BOOT_LEN_END, 0)) return true;
    }
    if (bootLastNak == CH32_BOOT_ERR_CRC || bootLastNak == CH32_BOOT_ERR_IMAGE || bootLastNak == CH32_BOOT_ERR_RANGE)
        ch32DropRecord();
    return false;
}

// Đang ở updater: xong (END đã ACK) hoặc đã gửi EXIT thì updater tự tắt nguồn ESP. Chờ tới lúc đó
[[noreturn]] static void waitUpdaterPowerOff(const bool done)
{
    DBG_PRINTF("Dbg: CH32 update %s\n", done ? "DONE" : "FAILED -> EXIT");
    if (!done) bootTransact(CH32_BOOT_CMD_EXIT, nullptr, 0, 0);
    while (true)
    {
        delay(10);
        EspClass::wdtFeed();
    }
}

// Chế độ cứu: PING giữ updater (bỏ phiên sau 30 s không có khung) trong lúc làm việc khác. Không chờ trả lời
static void bootKeepAlive()
{
    static unsigned long last = 0;
    if (last == 0 || millis() - last >= CH32_RESCUE_PING_MS)
    {
        bootSend(CH32_BOOT_CMD_PING, nullptr, 0);
        last = millis() | 1;
    }
    EspClass::wdtFeed();
}

// Receiver ra lệnh OTA_CH32 (gói trạng thái đã ACK, app CH32 đang chờ). Tải ch32.bin, kiểm xong tắt Wi-Fi,
// gửi 0xA4 cho app chuyển sang updater rồi nạp. Không tải được hoặc app không vào updater: 0xA2 như OTA lỗi
[[noreturn]] static void runCh32UpdateThenShutdown()
{
    Ch32ImageRecord r;
    const bool ok = connectOtaWifi(holdPower) && ch32Download(otaInfo.ch32_ver, holdPower, r);
    wifiOff();
    if (!ok) finishAndShutdown(LINK_ESP_SEND_FAIL);

    bool entered = false;
    for (uint8_t i = 0; i < CH32_ENTER_TRIES && !entered; i++)
    {
        holdPower();
        while (Serial.available()) Serial.read();
        // App cũ vào updater ngay byte đầu, byte sau updater bỏ qua (không phải SOF 0x5A)
        linkSend(LINK_ESP_CH32_UPDATE);
        uint8_t pl[CH32_BOOT_LEN_READY];
        entered = bootRecv(pl, CH32_ENTER_WAIT_MS) == CH32_BOOT_RSP_READY;
    }
    if (!entered) finishAndShutdown(LINK_ESP_SEND_FAIL); // CH32 chưa có updater (nạp ch32_full.bin bằng SWIO)
    waitUpdaterPowerOff(ch32Flash(r));
}

static bool sendToReceiver();

// Khởi động mà CH32 đang ở updater (bootReady). Lý do "cứu" = app hỏng/cập nhật dở: nạp ảnh đã lưu nếu còn hợp lệ,
// không thì xin receiver lệnh OTA_CH32 (gói có MSG_FLAG_CH32_RESCUE, không đổi bơm) rồi tải qua Wi-Fi.
// Mọi bước chậm đều PING <= CH32_RESCUE_PING_MS một lần. Không có gì để nạp thì EXIT (updater ngủ ~30 phút rồi thử lại)
[[noreturn]] static void runCh32Rescue()
{
    const uint16_t appVer = bootReady[2] | (bootReady[3] << 8);
    DBG_PRINTF("Dbg: Updater READY reason %d, app v%d\n", bootReady[1], appVer);
    bootTransact(CH32_BOOT_CMD_PING, nullptr, 0, 0); // Liên lạc ngay: updater thôi gửi READY, tính giờ 30 s
    bootKeepAlive();

    Ch32ImageRecord r;
    if (!ch32LoadRecord(r))
    {
        if (bootReady[1] != CH32_BOOT_REASON_RESCUE) waitUpdaterPowerOff(false);
        myData.flags = MSG_FLAG_CH32_RESCUE;
        myData.status = PUMP_OFF; // Receiver bỏ qua khi có cờ cứu
        myData.ch32_ver = appVer == CH32_BOOT_APP_VERSION_UNKNOWN ? 0 : appVer;
        otaOrdered = false;
        const bool ordered = sendToReceiver() && otaOrdered && otaInfo.ota == OTA_CH32;
        bootKeepAlive();
        const bool ok = ordered && connectOtaWifi(bootKeepAlive) && ch32Download(otaInfo.ch32_ver, bootKeepAlive, r);
        wifiOff();
        if (!ok) waitUpdaterPowerOff(false);
    }
    waitUpdaterPowerOff(ch32Flash(r));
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
    case LINK_CH_BOOT_REPORT: return "Khởi động (nạp/mất nguồn)";
    default: return "Chưa có";
    }
}

// VCC đo ngay lúc mở trang (Wi-Fi đang phát), để so với đồng hồ cùng thời điểm
static uint16_t vccNow()
{
    uint32_t acc = 0;
    for (uint8_t i = 0; i < 8; i++) acc += EspClass::getVcc();
    return acc / 8;
}

static void handleLogsJson()
{
    char buf[200];
    snprintf(buf, sizeof(buf),
             "{\"wake\":%u,\"noack\":%u,\"fail\":%u,\"float_err\":%u,\"last_wake\":%u,"
             "\"vcc_mv\":%u,\"vcc_now\":%u,\"fw\":%u,\"ch32\":%u,\"remain_s\":%lu}",
             myData.log_wake, myData.log_noack, myData.log_fail, myData.log_float, myData.log_last,
             myData.vcc_mv, vccNow(), FW_VERSION_SENDER, myData.ch32_ver, logsRemainS());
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
             "<tr><td>VCC lúc thức (trước Wi-Fi)</td><td>%u mV</td></tr>"
             "<tr><td>VCC bây giờ (đang phát Wi-Fi, thô)</td><td>%u mV</td></tr>"
             "<tr><td>Phiên bản sender / CH32</td><td>%u / %u</td></tr>"
             "<tr><td>Thời gian còn lại</td><td>%lu s</td></tr></table>"
             "<form action=\"/exit\"><button>Thoát</button></form>"
             "<p><a href=\"/json\">JSON</a></p></body></html>",
             myData.log_wake, myData.log_noack, myData.log_fail, myData.log_float, wakeReasonText(myData.log_last),
             myData.vcc_mv, vccNow(), FW_VERSION_SENDER, myData.ch32_ver, logsRemainS());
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

    WiFi.setOutputPower(LOGS_AP_TX_POWER_DBM);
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

// Gói trạng thái đã được ACK: có lệnh OTA thì cập nhật (sender hoặc CH32), không thì báo xong
[[noreturn]] static void onStatusAcked()
{
    if (otaOrdered && otaInfo.ota == OTA_CH32) runCh32UpdateThenShutdown();
    if (otaOrdered) runOtaThenShutdown();
    finishAndShutdown(LINK_ESP_DONE);
}

// Gửi myData tới receiver: thử nhanh trên kênh đã lưu, không được thì quét kênh. true khi đã được ACK
// (OnDataRecv điền otaOrdered/otaInfo nếu ACK kèm lệnh OTA)
static bool sendToReceiver()
{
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
                        return true;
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
                            return true;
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

    return false;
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
    // UART0 nhận khung từ CH32 (RX = GPIO3); TX = GPIO1 chỉ để debug (DBG_*), cùng baud
    Serial.begin(LINK_BAUD_CH32_TO_ESP, SERIAL_8N1, SERIAL_FULL);
    // UART1 chỉ TX (GPIO2) gửi mã/khung updater sang CH32. Mở ở đây: ROM đã in log boot ra GPIO2 xong từ lâu
    linkTx.begin(LINK_BAUD_ESP_TO_CH32, SERIAL_8N1, SERIAL_TX_ONLY);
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
    myData.vcc_mv = vcc_acc / 8 + VCC_SS8550_OFFSET; // VCC đã hiệu chỉnh, chưa kẹp BATTERY_MAX, để receiver quyết định OTA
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
    if (frameState == FRAME_UPDATER_READY) runCh32Rescue(); // CH32 đang ở updater, không có khung trạng thái
    ackGotFrame();
    if (frameState == LINK_CH_MODE_LOGS) runLogsApThenShutdown();
    myData.status = frameState == LINK_CH_FLOAT_EMPTY ? PUMP_ON : PUMP_OFF;
    // Tin khởi động của CH32: chỉ báo phiên bản/VCC/logs, receiver bỏ qua status (vẫn nhận lệnh OTA như gói thường)
    if (frameState == LINK_CH_BOOT_REPORT) myData.flags |= MSG_FLAG_REPORT_ONLY;
    DBG_PRINTF("Dbg: Status to send: %s\n", myData.status == PUMP_ON ? "ON" : "OFF");

    if (sendToReceiver()) onStatusAcked();
    DBG_PRINTLN("Dbg: All attempts failed. Shutting down.");
    finishAndShutdown(LINK_ESP_SEND_FAIL);
}

void loop()
{
}
