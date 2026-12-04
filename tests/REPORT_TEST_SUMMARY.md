# สรุปแผนการทดสอบระบบ Airtomic (สำหรับรายงาน PDF)

> **ระบบที่ทดสอบ:** `SN01` (DHT11, SW-420 ผ่าน ESP-NOW/ACK) + `SN02/SN03` → `GW01` (LDR, PIR ISR, HC-SR04, Edge AI, Servo ×2) → **Firebase RTDB (HTTPS TLS)** → **Next.js Dashboard & Discord Alert**

## 1. ตารางกรณีทดสอบ (Normal Use / Edge Cases / Failure Conditions)

| ID | กลุ่ม / เกณฑ์ | ขั้นตอนทดสอบย่อ (ฮาร์ดแวร์จริง) | ผลที่คาดหวัง (Expected) | ผลจริง / ค่าที่วัดได้ | สถานะ |
| :---: | :---: | --- | --- | --- | :---: |
| **TC-N01** | Normal (M1, M3) | อ่าน DHT11, SW-420, LDR, PIR (หลัง 60s), HC-SR04 (50 cm) | `SN01` ได้ `ACK` ทุก 5s; `GW01` รายงานทุกเซนเซอร์ตรงจริง | | Pass / Fail |
| **TC-N02** | Normal (M4, E7) | ทดสอบ 3 สถานะจริง: `AWAKE`, `SLEEPING`, `ABSENT` | AI ทำนายตรง 3 คลาส (`conf` 0–0.99), Acc ≥ 85% | | Pass / Fail |
| **TC-N03** | Normal (M2, M7) | สั่งปิดแอร์/ไฟ (Auto-Off และกดปุ่มบน Dashboard) | Servo กดปิด ≤ 1.5s, PWM detach, `VERIFIED_OFF`, Remote ≤ 2s | | Pass / Fail |
| **TC-N04** | Normal (M5, M6) | ตรวจ Dashboard สด และปล่อย `ABSENT [WASTING]` | เว็บอัปเดตสดไม่รีเฟรช; Discord แจ้งเตือนใน ≤ 10s | | Pass / Fail |
| **TC-N05** | Normal (Scale, E1) | รัน `SN01`+`SN02`+`SN03` พร้อมกัน 15 นาที (4 Tasks) | แยกโหนดบน Firebase/เว็บ, ไม่ขยับ Servo ผิดโหนด, PDR ≥ 95% | | Pass / Fail |
| **TC-E01** | Edge (M4, M7) | นอนหลับ/นั่งนิ่ง (`PIR=0`) 15–30 นาที ไม่ผ่านประตู | คงสถานะ `SLEEPING` ห้ามตัดแอร์ (False-Absent < 5%) | | Pass / Fail |
| **TC-E02** | Edge (M4, M2) | เปิดแอร์ปิดไฟ (`ac=ON, light=OFF`) แล้วเดินออกห้อง | อยู่ในห้องไม่ตัด; หลังออกสั่ง Servo เฉพาะ AC (GPIO26) | | Pass / Fail |
| **TC-E03** | Edge (M7, E5) | เปิด Manual E-Stop + ยิงคำสั่งผิดกฎ `ac="ON"` | Servo หยุดทำงานทันที; Firebase Rules ปฏิเสธ `401` | | Pass / Fail |
| **TC-E04** | Edge (E4) | ยิง `seq` เดิมซ้ำ 2 ครั้งภายใน < 500 ms (`sim_nodes`) | ส่ง `ACK` กลับแต่ไม่บันทึกซ้ำลง `/history` (Dedup 100%) | | Pass / Fail |
| **TC-E05** | Edge (M1, E2) | โบกมือช่วง PIR warm-up 0–60s และเปิดประตูค้าง | ช่วง 0–60s ส่ง `PIR=-1` ไม่ตัดไฟ; ประตูค้างแจ้ง Discord | | Pass / Fail |
| **TC-F01** | Failure (E4) | ตัด Wi-Fi 60s (ไม่กด Reset) แล้วเปิดกลับคืน | เก็บใน `cloudQueue` (32 ช่อง), ต่อเอง ≤ 30s, Flush ครบ | | Pass / Fail |
| **TC-F02** | Failure (Robust) | ถอดสาย DATA ของ DHT11 และ ECHO ของ HC-SR04 20s | ไม่ค้าง/ไม่ Crash (`NaN` ถูกข้าม, `dist=-1`); เสียบคืนอ่านได้ | | Pass / Fail |
| **TC-F03** | Failure (Robust) | ตัดไฟ `GW01`/`SN01` 15s และทดสอบ Packet Loss | บูต+ต่อ Wi-Fi/NTP/ESP-NOW เอง ≤ 30s; Retry 3x ไม่ค้าง | | Pass / Fail |
| **TC-F04** | Failure (24h, E5) | รันต่อเนื่อง 24 ชม. + รัน `firebase/test_rules.sh` | Uptime ≥ 99%, PDR ≥ 95%, `test_rules.sh` ผ่าน 15/15 | | Pass / Fail |

## 2. สรุปผลตัวชี้วัดเชิงปริมาณ (เติมหลัง Field Test 24 ชม.)

| ตัวชี้วัดหลัก (Quantitative Metric) | เป้าหมาย | ค่าที่วัดได้จริง (`Mean ± Std`, `Min–Max`, `P95`, `n`) | สถานะ |
| --- | :---: | --- | :---: |
| 1. End-to-End / Actuator Latency | `< 1,000 ms` / `< 2,000 ms` | | Pass / Fail |
| 2. Packet Delivery Rate (PDR) & E4 Flush | `≥ 95.0%` | | Pass / Fail |
| 3. AI Classification Accuracy (3-Class) | `Acc ≥ 85%`, `False-Absent < 5%` | | Pass / Fail |
| 4. 24h System Uptime & Auto-Recovery | `≥ 99.0%` / `< 30 s` | | Pass / Fail |
