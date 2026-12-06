# สรุปแผนและผลการทดสอบระบบ Airtomic (สำหรับรายงาน PDF)

> **ระบบจริง:** `SN01` (DHT11, SW-420 ผ่าน ESP-NOW/ACK) + `SN02/SN03` → `GW01` (LDR, PIR Deferred ISR, HC-SR04, On-Device ML `496 B`, Servo ×2, E-Stop) → **Firebase RTDB (HTTPS TLS)** → **Next.js Dashboard & Discord**

## 1. ตารางกรณีทดสอบ (Normal / Edge / Failure)

| ID | กลุ่ม / เกณฑ์ | ขั้นตอนทดสอบย่อ | ผลที่คาดหวัง | ผลจริง / ค่าที่วัดได้ | สถานะ |
| :---: | :---: | --- | --- | --- | :---: |
| **TC-N01** | Normal (M1,M3) | อ่าน 5 เซนเซอร์ส่งผ่าน ESP-NOW ทุก 5s | ได้ `ACK` ครบทุกเซนเซอร์ | 24h จริง 16,581 pkts, คาบกลาง 5,004 ms | **Pass** |
| **TC-N02** | Normal (M4,E7) | ทำนาย 3 สถานะ (MLP `7→8→3`) + AC (`6→1`) + Light | Acc ≥ 85%, `SLEEP→ABS` < 5% | MLP CV 93.15% (F1 96.10%, Replay 94.18%), AC CV 97.15% (Replay 99.39%), Light 100% | **Pass** |
| **TC-N03** | Normal (M2,M7) | สั่ง Servo ปิด (Auto + Remote) & ตรวจผลซ้ำ | กด ≤ 1.5s, PWM detach, Remote ≤ 2s | *[รอผล Latency 10–20 ครั้ง]* | Pending |
| **TC-N04** | Normal (M5,M6) | ตรวจ Dashboard สด และ Discord Alert | เว็บสด < 1s; Discord ≤ 10s | เว็บอัปเดตสดปกติ *[รอผล 20–30 ครั้ง]* | Pending |
| **TC-N05** | Normal (Scale,E1) | รัน `SN01`+`SN02`+`SN03` (5 Tasks Prio 4/3/2/1 `main.cpp:35-45`) | แยกโหนด, ไม่ขยับ Servo ผิดโหนด | แยก `kMaxAiNodes=8` (`main.cpp:27`), เว็บสลับได้ | Pending |
| **TC-E01** | Edge (M4,M7) | นอนหลับ/นั่งนิ่ง (`PIR=0`) 12.62 ชม. | คง `SLEEPING` ห้ามตัดแอร์ | `SLEEP→ABSENT` **0.00%** (0/6,520), 0 false off | **Pass** |
| **TC-E02** | Edge (M4,M2) | แอร์เปิด+ไฟปิด แล้วเดินออกประตู | อยู่ในห้องไม่ตัด; ออกแล้วปิดเฉพาะ AC | Replay 5/5 AC transitions, Light 100% | **Pass** |
| **TC-E03** | Edge (M7,E5) | E-Stop BOOT GPIO0/`STOP` (`main.cpp:50,737-775`) + `cmd` ผิดกฎ | Servo หยุดทันที; Rules ปฏิเสธ `401` | *[รอผล E-Stop + `test_rules.sh` 15/15]* | Pending |
| **TC-E04** | Edge (E4,E2) | ยิง `seq` ซ้ำ + PIR ISR (`local_sensors.cpp:54-96`, warm-up 60s) | Dedup 100%, `PIR=-1` ไม่ตัดไฟ | 0 duplicates ใน 16,581 pkts จริง | **Pass** |
| **TC-F01** | Failure (E4) | ตัด Wi-Fi 60s ตรวจ `kCloudQueueDepth=64` (`main.cpp:25,688`) | ต่อเอง ≤ 30s, Flush ย้อนหลังครบ | *[รอผล Wi-Fi Recovery 3–5 ครั้ง]* | Pending |
| **TC-F02** | Failure (Robust) | ถอดสาย DHT11 (SW-420 fallback) / HC-SR04 | ไม่ค้าง (`NaN` ข้าม, `dist=-1`) | *[รอผลถอดสายเซนเซอร์จริง]* | Pending |
| **TC-F03** | Failure (Robust) | ตัดไฟ `GW01`/`SN01` 15s + ช่องเปลี่ยน | บูต+ต่อเอง ≤ 30s; Retry 3x+sweep | บูตใหม่ 5 รอบใน 24h กลับมาส่งต่อเองครบ | Pending |
| **TC-F04** | Failure (24h,E5) | Field Test 24 ชม. + `firebase/test_rules.sh` | Uptime ≥ 99%, PDR ≥ 95%, Rules 15/15 | PDR 99.68%/98.18%, Op Uptime 99.41% *[รอ Rules]* | Pending |

## 2. ตัวชี้วัดเชิงปริมาณจริง (อ้างอิง `tests/metrics/output_real/`)

| ตัวชี้วัดหลัก | เป้าหมาย | ค่าที่วัดได้จริง (Real Data) | สถานะ |
| --- | :---: | --- | :---: |
| 1. Packet Delivery Rate (24h) | `≥ 95%` | Active **99.68%** (`16,581/16,635`), All **98.18%**, Hourly **99.54 ± 1.18%** (`n=27`), Overnight 12.62h **100.00%** | **Pass** |
| 2. On-Device ML (`496 B` Flash) | `Acc ≥ 85%` | MLP `7→8→3` CV **93.15%** (F1 **96.10%**, Replay **94.18%**, `SLEEP→ABS` **0.00%**); AC `6→1` CV **97.15%** (Replay **99.39%**); Light **100%** | **Pass** |
| 3. System Uptime (24h) | `≥ 99%` | Operational 24h **99.41%** (Overnight 12.62h **100.00%**, Raw incl. maintenance **95.85%**) | **Pass** |
| 4. End-to-End & Servo Latency | `< 1s`/`< 2s` | *[รอกรอกผล 20–30 ครั้งใน `latency_and_failure_tests.csv`]* | Pending |
| 5. Auto-Recovery & Rules | `< 30s`/`15/15` | *[รอกรอกผล Wi-Fi/Power Recovery 3–5 ครั้ง + `test_rules.sh`]* | Pending |
