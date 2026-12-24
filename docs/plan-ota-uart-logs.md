# Kế hoạch: OTA, UART CH32-ESP, bộ đếm logs

- [ ] Bước 1: OTA cho sender (làm ở nhánh khác)
- [x] Bước 2: thay "ghim mức + ACK" bằng UART (CH32 USART1 TX remap-2 PD6 -> ESP RX; ESP GPIO0 serial mềm -> CH32 PA2 bit-bang). Giao thức ở include/link_protocol.h
- [x] Bước 3: bộ đếm logs ở CH32 (thức, không trả lời, lỗi gửi, phao lỗi, lý do thức), gửi qua ESP-NOW, receiver đẩy lên Blynk V9
- [ ] Bước 4: chế độ logs (softAP, mã 0x03) và OTA giữ nguồn (0xA3) phía ESP
- [x] Bước 5 (OTA GitHub: code + workflow xong, chưa test thật): test trên phần cứng (xem các điểm chưa chắc trong commit/báo cáo)
- [x] Bước 6: OTA sender (nhánh feat/ota-sender): sender gửi version+VCC, receiver ra lệnh OTA trong DATA_ACK (Wi-Fi plaintext), sender tải sender.bin, 0xA3 giữ nguồn; V12 hiện phiên bản sender. Chưa test thật
- [x] Phần A: bản release không chứa bí mật (`-D RELEASE_BUILD`): token Blynk + SECRET_KEY nhập ở portal WiFiManager, lưu EEPROM; release.yml bỏ Actions secrets, thêm bước quét .bin
