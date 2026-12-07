เซนเซอร์ทั้งหมด 5 ชนิด (Sensor Node 2 ชนิด + Gateway 3 ชนิด):
1. DHT11 (อุณหภูมิและความชื้น) — อยู่ที่ Sensor Node (SN01, GPIO 4)
2. SW-420 (ตรวจจับแรงสั่นสะเทือนหน้าแอร์ ใช้เป็น Fallback) — อยู่ที่ Sensor Node (SN01, GPIO 27, ISR)
3. LDR Module (วัดความสว่างแยกไฟเปิด/ปิด) — อยู่ที่ Gateway (GW01, GPIO 34, ADC1 12-bit)
4. HC-SR501 PIR (ตรวจจับการเคลื่อนไหวในห้อง) — อยู่ที่ Gateway (GW01, GPIO 32, Deferred ISR)
5. HC-SR04 Ultrasonic (วัดระยะหน้าประตูตรวจการเข้า–ออก/ประตูเปิดค้าง) — อยู่ที่ Gateway (GW01, TRIG GPIO 27 / ECHO GPIO 33 ผ่านวงจรแบ่งแรงดัน 2.2kΩ/3.3kΩ)

แอ็กทูเอเตอร์ทั้งหมด 2 ตัว (Physical Motion, 5V DC Non-invasive):
1. Servo Motor MG90S/SG90 (กดปุ่มรีโมตแอร์) — อยู่ที่ Gateway (GW01, GPIO 26)
2. Servo Motor MG90S/SG90 (กดสวิตช์ไฟห้อง) — อยู่ที่ Gateway (GW01, GPIO 25)