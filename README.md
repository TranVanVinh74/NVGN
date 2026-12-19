# SWMS DHT11 Demo

ESP32 DevKit V1 đọc DHT11 mỗi 3 giây. Mỗi mẫu mang `device_id` từ MAC Wi-Fi, `boot_id` ngẫu nhiên khi khởi động, `seq` tăng dần và thời điểm `ts` UTC.

## Đấu cảm biến

Nối DATA hoặc OUT vào GPIO27, GND vào GND và VCC vào 3V3 nếu module hỗ trợ nguồn 3,3 V. Nếu cảm biến chưa có điện trở kéo lên, dùng điện trở khoảng 4,7–10 kΩ từ DATA lên 3V3. Với module yêu cầu nguồn 5 V, dùng mạch chuyển mức cho DATA.

## Chuẩn bị TLS và chạy server

Trên Windows, mở Docker Desktop và bảo đảm `openssl` có trong PATH. Chạy trong PowerShell ở thư mục dự án.

```powershell
git clone https://github.com/TranVanVinh74/NVGN.git
cd NVGN
$brokerIp = '172.20.10.2'
python tools/provision_demo.py --broker-ip $brokerIp
$env:SWMS_DEMO_BIND_IP = $brokerIp
cd server
docker compose up -d --build
```

Script sinh CA công khai ở `.demo-secrets/ca.pem`, chứng chỉ broker có SAN đúng IP, mật khẩu MQTT cho firmware và collector cùng khóa AES 128-bit. Firmware nhúng CA lúc build và dùng CA kiểm tra broker, tên máy/IP và thời hạn chứng chỉ. Broker chỉ mở listener MQTTS `8883`, yêu cầu xác thực MQTT và giới hạn topic theo tài khoản. Giữ thư mục `.demo-secrets` riêng trên máy.

Khi chuyển sang hotspot, kiểm tra IPv4 Wi-Fi bằng `ipconfig`. Thay `172.20.10.2` bằng IPv4 Wi-Fi thực tế trên máy chạy Docker. Khi đổi IP hoặc bộ CA, chạy `docker compose up -d --force-recreate` trong thư mục `server` để broker và collector nạp lại chứng chỉ. Nạp lại ESP32 để firmware chứa CA phù hợp.

## Nạp ESP32

Mở ESP-IDF PowerShell trong thư mục repo `NVGN`. Dùng ESP-IDF 6.0.3 và chạy `idf.py set-target esp32` ở lần đầu. Vào `idf.py menuconfig` → **SWMS DHT11 Demo** để chỉnh Wi-Fi và broker `mqtts://<IP-laptop>:8883`. ESP32 thử SNTP qua IP Cloudflare rồi dùng pool.ntp.org dự phòng. Bạn có thể chỉnh hai nguồn trong menuconfig. ESP32 đợi đồng bộ giờ để xác minh thời hạn chứng chỉ.

Ở **MQTT payload mode**, chọn **JSON and encrypted CBOR comparison** để xem cả hai log cùng lúc, rồi build và nạp. Thay `COM7` bằng cổng của kit.

```powershell
idf.py -p COM7 build flash monitor
```

| Chế độ | Topic | Dữ liệu |
| --- | --- | --- |
| CBOR mặc định | `swms/demo/dht11/cbor` | 4 mẫu, nén bằng heatshrink 8/4 nếu nhỏ hơn bản gốc, sau đó mã hóa AES-128-GCM |
| JSON debug | `swms/demo/dht11` | 1 mẫu JSON dễ đọc, được bảo vệ trên đường truyền bằng MQTTS |
| JSON and encrypted CBOR comparison | `swms/demo/dht11/debug` và `swms/demo/dht11/cbor` | Gửi cùng lô 4 mẫu trên hai topic để so sánh kích thước ở Grafana |

Trong chế độ so sánh, JSON debug đi qua MQTTS và broker đọc được nội dung. Bản CBOR vẫn được mã hóa AES-GCM. Chỉ mẫu từ bản CBOR được đưa vào biểu đồ và REST trong chế độ này.

Các chế độ đều gửi **QoS 1**, monitor in `PUBACK msg_id=...` khi broker xác nhận. Last Will retained báo offline sau khi MQTT phát hiện mất kết nối và bản tin retained online thay thế khi kit kết nối lại. Server dùng SQLite để bỏ qua mẫu giao lặp theo `device_id`, `boot_id` và `seq`.

## Kiểm tra dữ liệu

- Mở [Grafana DHT11](http://127.0.0.1:3000/d/swms-dht11). Dashboard có nhiệt độ, độ ẩm, trạng thái online và hai khung log theo chế độ. Khi dùng CBOR, log hiện số byte CBOR gốc, sau nén và sau mã hóa, kèm số đo đã giải mã.
- Xem lịch sử log 24 giờ bằng nguồn **Loki** trong **Explore** với LogQL `{job="dht11"}`.
- Đọc mẫu hợp lệ mới nhất bằng REST. API trả HTTP 404 trước khi nhận được mẫu đầu tiên.

```powershell
Invoke-RestMethod http://127.0.0.1:8080/api/v1/latest
```

- Tắt nguồn kit để kiểm tra trạng thái Offline. Bật lại để kiểm tra Online và các số thứ tự mới. Khi chọn CBOR, đợi khoảng 12 giây cho batch đầu tiên.
