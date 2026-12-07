# Airtomic ESP32 firmware

ใช้ PlatformIO และ Arduino framework บน DOIT ESP32 DevKit V1 ทั้งสองบอร์ด

## การต่อเซนเซอร์และแอคทูเอเตอร์

| บอร์ด | ตำแหน่งติดตั้ง | อุปกรณ์ | GPIO ของ ESP32 |
| --- | --- | --- | --- |
| Sensor Node | ที่แอร์ | DHT11 data | 25 |
| Sensor Node | ที่แอร์ | SW-420 digital out | 27 |
| Sensor Node | ที่แอร์ | LED สถานะ (บนบอร์ด) | 2 |
| Gateway | ข้างประตู | LDR analog | 34 (ADC1) |
| Gateway | ข้างประตู | HC-SR501 (PIR) OUT | 32 |
| Gateway | ข้างประตู | HC-SR04 TRIG / ECHO | 27 / 33 |
| Gateway | ข้างประตู | Servo แอร์ (กดรีโมต/เบรกเกอร์) | 26 |
| Gateway | ข้างประตู | Servo ไฟ (กดสวิตช์ไฟ) | 25 |
| Gateway | ข้างประตู | LED สถานะ (บนบอร์ด) | 2 |

- จ่ายไฟ 5 V ให้ HC-SR04 (บน Gateway) และลดแรงดัน ECHO ก่อนเข้า GPIO33 เช่น ECHO → 2.2 kΩ → GPIO33 → 3.3 kΩ → GND ใช้กราวด์ร่วมกับ ESP32
- จ่ายไฟ 3.3 V ให้ DHT11 (บน Sensor Node) และใช้ตัวต้านทาน pull-up จาก data ไป 3.3 V ถ้าเป็นเซนเซอร์เปล่า ใช้สัญญาณ SW-420 และ PIR ที่ระดับ 3.3 V กับ GPIO ของ ESP32
- ต่อ LDR ในวงจรแบ่งแรงดัน `3V3 → LDR → GPIO34 → 10 kΩ → GND` ค่า ADC จะเพิ่มเมื่อแสงเพิ่ม จ่ายไฟ HC-SR501 และ Servo (5 V แนะนำอะแดปเตอร์ ≥ 2 A) โดยใช้กราวด์ร่วมกับ ESP32

## ทดสอบ LDR, PIR และ HC-SR04 บน Gateway

เสียบเฉพาะ Gateway แล้วเลือก environment `gateway_sensor_test` ใน VS Code จากนั้นกด **PlatformIO: Upload and Monitor** เพื่อดูค่าที่ 115200 โหมดนี้อ่านค่าจากเซนเซอร์ทุกวินาทีและแสดงผลทาง Serial

- ลองบังหรือส่องไฟที่ LDR แล้วดูค่า `LDR` เปลี่ยน
- รอ PIR อุ่นเครื่องประมาณ 60 วินาที (`PIR=-1`) แล้วลองขยับมือหน้าเซนเซอร์ ค่า `PIR` จะเป็น `1` เมื่อตรวจพบการเคลื่อนไหว
- ลองเอามือบังหน้า HC-SR04 แล้วดูค่า `DIST` (หน่วย cm) เปลี่ยนตามระยะจริง

เมื่อจะใช้งาน ESP-NOW และ Firebase ให้เลือก environment `gateway` แล้วอัปโหลดอีกครั้ง

## ตั้งค่าและอัปโหลด

1. คัดลอก `include/gateway_secrets.example.h` เป็น `include/gateway_secrets.h` แล้วใส่ Wi-Fi **2.4 GHz**, Firebase API key, บัญชี Email/Password ของ Gateway และ URL หลักของ Realtime Database ใช้ค่า Firebase จากเฟิร์มแวร์เดิมได้ถ้าเป็นโปรเจกต์เดียวกัน เก็บไฟล์นี้ไว้ในเครื่องและอย่า commit
2. อัปโหลด environment `gateway` ไปที่บอร์ด Gateway แล้วเปิด Serial Monitor ที่ 115200 เมื่อเชื่อม Wi-Fi สำเร็จ จะเห็น STA MAC และ Wi-Fi channel
3. ใส่ STA MAC ของ Gateway ใน `include/node_config.h` แล้วอัปโหลด environment `sensor_node` ไปที่บอร์ด Sensor Node โดย Node จะดึง `WIFI_SSID` จาก `include/gateway_secrets.h` (หรือ `gatewayWifiSsid` ใน `node_config.h`) มาสแกนหา Wi-Fi channel อัตโนมัติตอนบูต และสแกน/กวาดช่อง 1–13 ใหม่เองหากไม่ได้ ACK ติดกัน 3 ครั้ง
4. ตรวจว่า Serial ที่ Node ขึ้น `ACK` และ Gateway ขึ้น `Firebase saved` แล้วดูข้อมูลล่าสุดที่ `nodes/SN01` และประวัติที่ `history/SN01` ใน Realtime Database จากนั้นสามารถถอดออกจากคอมแล้วจ่ายไฟ 5 V แยกให้แต่ละบอร์ดเพื่อรันเองได้ทันที

### สถานะไฟ LED บนบอร์ด (`GPIO 2`) เมื่อไม่ต่อคอม
- **Sensor Node:** กะพริบสั้น 1 ครั้งทุก 5 วิ = ส่งข้อมูลได้ `ACK` | กะพริบถี่ 3 ครั้ง = ส่งไม่ถึง (`no ACK`) และจะค้นหาช่องใหม่ให้อัตโนมัติ
- **Gateway:** ติดค้าง (และดับแวบสั้นๆ ทุกครั้งที่รับแพ็กเก็ตจาก Node) = ต่อ Wi-Fi ปกติ | กะพริบเร็ว = Wi-Fi หลุด (ระบบจะพยายามต่อใหม่อัตโนมัติทุก 20 วิ)

ใน VS Code เลือก environment ของบอร์ดใน PlatformIO Project Tasks แล้วใช้ **Upload** เพื่อ build และอัปโหลด กด **Monitor** เพื่อดู Serial ที่ 115200 โปรเจกต์เลือก `gateway_sensor_test` เป็นค่าเริ่มต้น และเก็บผล build ใต้โฟลเดอร์ PlatformIO Core เพื่อเลี่ยงปัญหา linker กับพาธ OneDrive ที่มีอักษรไทย

## ข้อมูลใน Firebase

Gateway เก็บข้อมูลล่าสุดที่ `nodes/<node_id>` และแต่ละตัวอย่างที่ `history/<node_id>/<id>` บัญชี Gateway ต้องเขียนได้ทั้งสอง path และอ่านประวัติของตัวเองกลับได้เพื่อยืนยันการเขียนซ้ำเมื่อการตอบกลับจาก Firebase ขาดหาย

- `temp` เป็น °C และ `hum` เป็น %RH ฟิลด์ที่อ่านไม่ได้จะหายจากตัวอย่างนั้น `vib` เป็น 0 หรือ 1 และ `dist` เป็น cm โดยใช้ `-1` เมื่อวัดระยะไม่ได้
- `light_raw` เป็นค่า LDR จาก ADC 12 บิต (0–4095) ใช้ฟิลด์นี้แทนค่าความสว่างใน dashboard ส่วน `pir` เป็น 0 หรือ 1 และจะเริ่มส่งหลังเซนเซอร์อุ่นเครื่อง 60 วินาที
- `ts` เป็นเวลาที่ Firebase รับข้อมูลในหน่วย Unix milliseconds ใช้ฟิลด์นี้เรียงประวัติ Gateway เก็บได้สูงสุด 32 ตัวอย่างใน RAM ระหว่างรอส่ง เมื่อคิวเต็ม Node จะไม่ได้ ACK ของตัวอย่างใหม่
