# แผนการทดสอบระบบ Airtomic (Test Plan & Verification Matrix)

> **โปรเจกต์:** Airtomic — ระบบตรวจจับและป้องกันการลืมปิดไฟ-ปิดแอร์อัจฉริยะ (ESP32 + Edge AI)  
> **รายวิชา:** Embedded System (CEDT) Final Project 2026  
> **เกณฑ์อ้างอิง:** Section II (Scalability), Section III (M1–M8 & Embedded Depth E1, E2, E4, E5, E6/E7), Section IV (Test Plan 3/3, Quantitative Metrics 4/4, Analysis & Comparison 3/3)

---

## 1. ขอบเขตระบบที่ทดสอบตามโค้ดจริง (System Under Test — SUT)

| ชั้นระบบ | บอร์ด / โมดูล | อุปกรณ์และพารามิเตอร์ตามโค้ดปัจจุบัน |
| --- | --- | --- |
| **Sensor Node (`SN01`)** | `airtomic/src/main.cpp`, `include/node_config.h`, `include/messages.h` | `DHT11` (GPIO 4), `SW-420` (GPIO 27, ISR `CHANGE`), LED (GPIO 2); ส่ง `NodeMsg` (26 B, `ver=1`) ผ่าน ESP-NOW Unicast ทุก `5000 ms`, รอ `AckMsg` (13 B) ภายใน `200 ms`, Retry สูงสุด `3` ครั้ง, Auto-scan/sweep ช่อง 1–13 เมื่อพลาด `3` รอบติด |
| **Gateway (`GW01`)** | `airtomic/src/gateway/main.cpp`, `local_sensors.cpp`, `servo_actuator.cpp`, `firebase_cloud.cpp`, `discord_notify.cpp` | `LDR` (GPIO 34, ADC 12-bit ส่ง `light_raw`), `HC-SR501 PIR` (GPIO 32, ISR `RISING` + Warm-up `60 s`), `HC-SR04` (TRIG GPIO 27 / ECHO GPIO 33, Median-of-3 poll ทุก `150 ms`), **Servo ×2** (AC GPIO 26, Light GPIO 25, `maxActiveMs=1500 ms`, `minGapMs=3000 ms`, PWM detach หลังจบ), BLE RSSI *(รอเปิดใช้งานใน `gateway/main.cpp:525`)* |
| **Edge AI (`ai_model/`)** | `ai_model/cpp/AirtomicRuleAI.{h,cpp}` *(ต้องอัปเกรดเป็น Trained ML Model สำหรับ M4)* | จำแนก 3 สถานะ (`AWAKE`, `SLEEPING`, `ABSENT`) + `conf` (`0.00–0.99`), แยก slot อิสระสูงสุด `kMaxAiNodes=8`, Alert delay `60 s` (`15 s` demoFast), Auto-Off confirm `180 s` (`30 s` demoFast), Verification loop `verifyWaitMs=40 s` (`PENDING -> VERIFIED_OFF / RETRY_NEEDED / FAILED_MAX_RETRIES`, max `2` retries) |
| **Cloud & UI** | `firebase/database.rules.json`, `airtomic-dashboard/app/page.tsx` | Firebase RTDB over HTTPS TLS (`GOOGLE_ROOT_CAS`) + Email/Password Auth; Path `/nodes/<id>`, `/history/<id>/<bootId-seq>` (Append-only `If-Match: null_etag`), `/cmd/<id>/{ac,light}="OFF"` (poll ทุก `1500 ms`); Discord Webhook Alert + Next.js Real-time Dashboard รองรับ multi-node selector |
| **Scalability (`SN02`, `SN03`)** | `tests/sim_nodes/sim_nodes.ino` (หรือบอร์ดจริง `SN02`), `firebase_sim_nodes.py` | จำลองโหนดเพิ่ม `SN02` และ `SN03` ด้วยโครงสร้าง `NodeMsg` 26 B ตรงกัน ส่งพร้อม `SN01` เข้า `GW01` (Servo กายภาพสั่งเฉพาะ `kActuatorNodeId="SN01"`) |

---

## 2. ตารางกรณีทดสอบ (Test Cases Matrix — 3 กลุ่มครบตามเกณฑ์)

> **วิธีบันทึกผลจริง:** กรอกค่าตัวเลข/ข้อความ Serial Log หรือหลักฐานจริงในช่อง **Actual Result** และระบุ `Pass` หรือ `Fail`

### กลุ่มที่ 1: การทำงานปกติ (Normal Use Cases — `TC-N01` ถึง `TC-N08`)

| Test ID | เกณฑ์ | Precondition | ขั้นตอนการทดสอบบนฮาร์ดแวร์จริง | Expected Result (อ้างอิงค่า/Log จริงจากโค้ด) | Actual Result (Pass/Fail) |
| :---: | :---: | --- | --- | --- | --- |
| **TC-N01** | M1 (Node Sensors) | แฟลช `env:sensor_node` ลง `SN01` ต่อ DHT11 (GPIO4), SW-420 (GPIO27) เปิด Serial 115200 | 1. รอ `dhtWarmupMs` (2.1 s) อ่านค่าปกติ<br>2. เป่าลมเย็น/อุ่นใส่ DHT11<br>3. เคาะ SW-420 เบา ๆ แล้วปล่อยนิ่ง 1 รอบ (5 s) | Serial `SN01`: พิมพ์ `SN01 ch=<ch> seq=<n> temp_c=<15..40> hum_pct=<20..95> vib=1 \| ACK` เมื่อเคาะ และ `vib=0` รอบถัดไปเมื่อนิ่ง; LED GPIO2 กะพริบสั้น 1 ครั้ง | |
| **TC-N02** | M1, E2 (Gateway Sensors + PIR ISR) | แฟลช `env:gateway` ลง `GW01` ต่อ LDR (GPIO34), PIR (GPIO32), HC-SR04 (27/33) ผ่าน Warm-up PIR 60 s | 1. เปิด/ปิดไฟห้องเทียบค่า `LDR`<br>2. โบกมือหน้า PIR 1 ครั้งแล้วนิ่ง 15 s<br>3. ยื่นวัตถุระยะ ~50 cm หน้า HC-SR04 | Serial `GW01`: `AI SN01 #<seq> \| ... \| LDR=<raw> PIR=1 dist=<50±3>` ค่า `LDR` เปลี่ยนชัดตามแสง (`>=1500` เปิด / `<=1000` ปิด), PIR ISR (`onPirRising`) ตั้ง flag แบบ Deferred Processing แล้วกลับ `PIR=0` เมื่อนิ่ง | |
| **TC-N03** | M1, M4 (BLE RSSI Proximity) | เปิด BLE Scanner บน `GW01` (`bleScannerEnabled=true`) และเปิด Bluetooth มือถือเจ้าของห้อง | 1. วางมือถือในห้องห่าง ~1–3 ม. สังเกต `rssi`<br>2. นำมือถือออกนอกห้อง (>10 ม. หรือปิด BT) นาน >45 s (`bleLostTimeoutMs`) | ในห้อง: Firebase/Dashboard แสดง `rssi` ราว `-45` ถึง `-75 dBm` (`>= -82 dBm` = NEAR); ออกนอกห้อง: `rssi < -92 dBm` หรือหลุดเกิน 45 s (DEPARTED) *(หมายเหตุ: ปัจจุบัน `gateway/main.cpp:525` ยังส่ง `-127` ต้องเปิด BLE ก่อนรันเคสนี้)* | |
| **TC-N04** | M4, E7 (AI 3 States) | `GW01` รันโมเดล AI จริงครบทุกฟีเจอร์ (ปรับ `kUseDemoFastAi=true` เพื่อเดโมเร็ว หรือ `false` สำหรับเทสต์จริง) | ทดสอบ 3 สถานการณ์จริง:<br>1. เดิน/ขยับในห้อง เปิดไฟ+แอร์ (`AWAKE`)<br>2. ปิดไฟ นอนนิ่ง ไม่เดินออกประตู (`SLEEPING`)<br>3. เดินผ่าน HC-SR04 ออกนอกห้อง ทิ้งแอร์/ไฟเปิด นิ่งเกิน `absentConfirmMs` (`ABSENT`) | Serial `GW01` และ Dashboard แสดง `state=AWAKE`, `state=SLEEPING`, `state=ABSENT` ตรงตามจริงพร้อม `conf` (`0.00–0.99`); เมื่อเข้า `ABSENT` ขณะเปิดอุปกรณ์แสดง `[WASTING]` และความแม่นยำบนชุดข้อมูลจริง `>= 85%` | |
| **TC-N05** | M2, M7 (Servo Actuation + Verification Loop) | ต่อ Servo AC (GPIO26) และ Light (GPIO25) ไฟเลี้ยง 5V แยก, เปิดแอร์ (`vib=1`) + ไฟ (`LDR>=1500`) | 1. ปล่อยเข้า `ABSENT` + `[WASTING]` ครบ `absentConfirmMs` (Auto-Off)<br>2. สังเกต Servo กดปุ่มปิดแล้วตรวจสถานะ `vib`/`LDR` ในช่วง `verifyWaitMs` (40 s / 25 s demoFast)<br>3. ลองกดปุ่ม **สั่งปิด** บน Dashboard (Remote-Off) | Serial `GW01`: พิมพ์ `Servo SN01 [AUTO] ac pressing on GPIO26 (90 deg -> 0 deg)` และ `finished (<1500 ms, PWM detached)`; เมื่อ `vib=0`/`LDR<=1000` Verification เปลี่ยนเป็น `VERIFIED_OFF`; กรณี Remote-Off ทำงานภายใน `<= 2 s` (`kCmdPollIntervalMs=1500 ms`) และลบ `/cmd/SN01/*` | |
| **TC-N06** | M5, M6, E5 (Dashboard Live & Discord Alert) | ล็อกอิน Dashboard ด้วยบัญชี `operators/<uid>=true`, ตั้ง `DISCORD_WEBHOOK_URL` ใน `gateway_secrets.h` | 1. เทียบค่าทุกการ์ดบน Dashboard กับ Serial `GW01`<br>2. ปล่อยเข้า `ABSENT` + `[WASTING]` เกิน `alertDelayMs` (60 s / 15 s demoFast) | Dashboard อัปเดต Real-time (ไม่รีเฟรช) แสดง `temp, hum, light_raw, pir, dist, vib, state, conf, ac, light` + LogPanel ครบ; Serial พิมพ์ `AI SN01 ALERT: ABSENT & wasting energy` และ `Discord message sent`; Discord ได้รับแจ้งเตือนภายใน `<= 10 s` และไม่ส่งสแปมซ้ำก่อนครบ `kAlertCooldownMs` (10 นาที) | |
| **TC-N07** | Scalability (Multi-node `SN01`+`SN02`+`SN03`) | รัน `SN01` (Physical) พร้อม `tests/sim_nodes/sim_nodes.ino` (`SN02`, `SN03`) ส่งหา `GW01` นาน 15 นาที | 1. ตรวจ Serial `GW01` ว่าสลับรับทั้ง 3 โหนด<br>2. เปิด Dashboard กด Dropdown เลือก `SN01`, `SN02`, `SN03`<br>3. ตรวจว่า `SN02`/`SN03` ไม่สั่งขยับ Servo จริง | `GW01` แยก `NodeAiSlot`, เขียน `/nodes/SN01..SN03` และ `/history/SN01..SN03` ไม่ปนกัน; Dashboard สลับดูได้ครบ 3 โหนด; `SN02`/`SN03` ที่เป็น `ABSENT` พิมพ์ `AUTO-OFF (dry-run/deferred)` ไม่ขยับ Servo; PDR `>= 95%` ทุกโหนด | |
| **TC-N08** | E1 (FreeRTOS Concurrency >= 3 Tasks) | `GW01` รัน 4 Tasks (`loopTask`, `Firebase`, `Discord`, `Servo`) พร้อมโหลด 3 โหนด | รัน 3 โหนดพร้อมกัน 15 นาที + กดสั่งปิดบน Dashboard + ส่ง Discord alert พร้อมกัน | ไม่เกิด Watchdog Reset (`Task watchdog got triggered`), การรับ ESP-NOW และ PIR ISR ไม่ค้างขณะ HTTPS upload, Servo ตอบสนองปกติ (Priority 2 > Cloud Priority 1) | |

---

### กลุ่มที่ 2: กรณีขอบเขต (Edge Cases — `TC-E01` ถึง `TC-E07`)

| Test ID | เกณฑ์ | Precondition | ขั้นตอนการทดสอบบนฮาร์ดแวร์จริง | Expected Result (อ้างอิงค่า/Log จริงจากโค้ด) | Actual Result (Pass/Fail) |
| :---: | :---: | --- | --- | --- | --- |
| **TC-E01** | M4, M7 (นั่งนิ่ง/นอนหลับ — ห้ามตัดไฟ) | อยู่ในห้อง เปิดแอร์ (`vib=1`), ปิดไฟ (`LDR<=1000`), ไม่มีการเดินออกประตู (และมือถืออยู่ในห้องเมื่อเปิด BLE) | นั่งนิ่งหรือนอนหลับไม่ขยับตัวให้ `PIR=0` ต่อเนื่องนาน 15–30 นาที (เกิน `stillTransitionMs=180 s`) | Serial `GW01` แสดง `state=SLEEPING` (ไม่เข้า `ABSENT`), **ห้าม** เกิด `Servo SN01 [AUTO]` ตัดแอร์โดยเด็ดขาด; False-Absent Rate ขณะนอน `< 5%` | |
| **TC-E02** | M4, M2 (เปิดแอร์แต่ปิดไฟ — `ac=ON, light=OFF`) | อยู่ในห้อง เปิดแอร์ (`vib=1`) ปิดไฟ (`LDR<=1000`) | 1. นอนนิ่งในห้อง (ไม่ผ่านประตู) 5 นาที<br>2. เดินผ่าน HC-SR04 ออกนอกห้อง (เปิดแอร์ค้าง ไฟปิดอยู่) นิ่งจนครบ `absentConfirmMs` | ขั้น 1: สถานะ `SLEEPING` (`ac=ON light=OFF`) ไม่ตัดแอร์<br>ขั้น 2: หลังผ่าน `darkAbsentAfterDoorMs` เข้า `ABSENT [WASTING]`, สั่ง Servo **เฉพาะ AC (`GPIO26`)** ไม่กด Servo Light (`GPIO25`) | |
| **TC-E03** | M7, E5 (Manual Stop & Invalid Command) | ระบบเชื่อมต่อ Firebase และเตรียม/กำลังสั่งงาน Servo | 1. กดปุ่ม Manual Emergency Stop (เมื่อต่อปุ่ม/คำสั่งเรียก `setServoEmergencyStop(true)`) แล้วลองกด "สั่งปิด" จาก Dashboard<br>2. ส่งค่าผิดกฎ `cmd/SN01/ac="ON"` และ `cmd/SN01/fan="OFF"` ผ่าน `firebase/test_rules.sh` | 1. Serial พิมพ์ `Servo emergency stop ENGAGED` และ `Remote CMD SN01 ac=OFF rejected (emergency stop); clearing cmd` Servo ไม่ขยับ<br>2. Firebase Rules ปฏิเสธด้วย HTTP `401` ครบทุกเคสผิดกฎ (`0 failure(s)`) | |
| **TC-E04** | E4 (Duplicate Packet — `seq` เดิม) | รัน `GW01` คู่กับ `tests/sim_nodes/sim_nodes.ino` | พิมพ์ `d` ใน Serial Monitor ของ `sim_nodes.ino` เพื่อยิง `SN02` ด้วย `seq` เดิมซ้ำ 2 ครั้งภายใน `< 500 ms` (อยู่ใน `kDuplicateWindowMs = 1100 ms`) | `sim_nodes.ino` ได้ `acked=1` ทุกครั้ง (Gateway ส่ง `AckMsg` กลับเพื่อหยุด retry) แต่ `GW01` **ไม่** ส่งขึ้น Firebase ซ้ำ และไม่เกิด `seq` ซ้ำใน `/history/SN02` (Dedup Accuracy = `100%`) | |
| **TC-E05** | M7 (Servo Anti-Stall Timeout & Cooldown) | ต่อ Servo AC/Light บน `GW01` | สั่งปิด Servo 1 ครั้งแล้วจับเวลาการทำงาน และลองสั่งปิดซ้ำทันทีภายใน `< 3 s` (`minGapMs=3000 ms`) | รอบกดจบและตัดสัญญาณ PWM (`PWM detached`) ภายใน `<= 1500 ms` (`maxActiveMs`); คำสั่งซ้ำในช่วง cooldown ถูกหน่วงด้วย `deferred (servo busy/cooldown)` ไม่สั่นค้าง | |
| **TC-E06** | M1, M4 (ประตูเปิดค้างเกินเวลา) | HC-SR04 คาลิเบรต baseline ปกติแล้ว (~80–120 cm) | เปิดประตูค้างหรือวางสิ่งกีดขวางให้ `dist` สั้นกว่า baseline `>= 20 cm` นานเกิน `doorAjarTimeoutMs` (`120 s` / `30 s` demoFast) | Serial พิมพ์ `AI SN01 ALERT: door open too long (baseline=... cm)` และส่งแจ้งเตือน Discord `🚪 [SN01] ประตูเปิดค้างนานเกินไป` 1 ครั้ง (มี cooldown 10 นาที) ระบบไม่ค้าง | |
| **TC-E07** | M1, E2 (PIR 60s Warm-up Guard) | รีบูต `GW01` ใหม่ | โบกมือหน้า HC-SR501 ในวินาทีที่ 10–50 หลังบูต และโบกมืออีกครั้งหลังวินาทีที่ 65 | วินาที 0–60: Serial แสดง `PIR=-1`, Firebase ละเว้นฟิลด์ `pir`, AI อยู่ในโหมดปลอดภัยไม่ตัดไฟ; หลังวินาทีที่ 60: รายงาน `PIR=1` เมื่อขยับและ `PIR=0` เมื่อนิ่ง | |

---

### กลุ่มที่ 3: สภาวะความล้มเหลว (Failure Conditions — `TC-F01` ถึง `TC-F06`)

| Test ID | เกณฑ์ | Precondition | ขั้นตอนการทดสอบบนฮาร์ดแวร์จริง | Expected Result (อ้างอิงค่า/Log จริงจากโค้ด) | Actual Result (Pass/Fail) |
| :---: | :---: | --- | --- | --- | --- |
| **TC-F01** | E4, Robustness (Wi-Fi หลุด + Store-and-Forward) | `SN01` (+ `SN02`/`SN03`) ส่งข้อมูลเข้า `GW01` ขึ้น Firebase ปกติ | 1. ปิด Wi-Fi Hotspot นาน 60 s (ห้ามกด Reset บอร์ด)<br>2. เปิด Wi-Fi กลับคืนและจับเวลา Auto-Recovery<br>3. ตรวจ Serial และ Firebase `/history/` | ขณะเน็ตหลุด: LED `GW01` กะพริบเร็ว, Serial พิมพ์ `Gateway Wi-Fi disconnected`, ยังรับ ESP-NOW และเก็บลง `cloudQueue` (สูงสุด 32 ช่อง); เมื่อเน็ตกลับ: `maintainWifi()` ต่อเองภายใน `<= 30 s`, Flush `Firebase saved` ย้อนหลังครบโดย `seq` ไม่หาย (หากเกิน 32 ช่อง พิมพ์ `Firebase queue full; reading not accepted` อย่างสงบไม่ Crash) | |
| **TC-F02** | Robustness (ถอดสายเซนเซอร์ 1 ตัวกลางคัน) | ระบบรันปกติทุกเซนเซอร์ | 1. ถอดสาย DATA ของ DHT11 (GPIO4) นาน 20 s แล้วเสียบกลับ<br>2. ถอดสาย ECHO ของ HC-SR04 (GPIO33) นาน 20 s แล้วเสียบกลับ | 1. `SN01` พิมพ์ `DHT11 read failed on GPIO4`, ส่ง `temp=NAN, hum=NAN`; `GW01` ละเว้น `temp`/`hum` ใน JSON ไม่พังและยังส่ง `vib`/`LDR`/`PIR` ต่อได้<br>2. `GW01` รายงาน `dist=-1.0` โดยไม่ค้าง (`kEchoTimeoutUs=30000 us`); เสียบสายคืนแล้วอ่านค่าได้เองทันที | |
| **TC-F03** | Robustness (ไฟดับ / รีบูตบอร์ด) | ระบบทำงานปกติมีข้อมูลล่าสุดบน Firebase | 1. ถอดไฟเลี้ยง `GW01` 15 s แล้วเสียบใหม่ (จับเวลาจน `Firebase saved` แพ็กเก็ตแรก)<br>2. ถอดไฟเลี้ยง `SN01` 15 s แล้วเสียบใหม่ | ทั้ง 2 บอร์ดบูตเอง, เชื่อม Wi-Fi + NTP + Firebase Auth และซิงก์ช่อง ESP-NOW (`recoverGatewayChannel` หากเปลี่ยนช่อง) กลับมาส่งข้อมูลปกติภายใน `<= 30 s` โดยไม่ต้องกดปุ่มใด ๆ | |
| **TC-F04** | E4 (Packet Loss & Retry Exhaustion) | `SN01` หรือ `sim_nodes.ino` ทำงานปกติ | 1. พิมพ์ `r` บน `sim_nodes.ino` (เมิน 2 ACK เพื่อบังคับ retry)<br>2. ปิดไฟ `GW01` ชั่วคราว 20 s สังเกต `SN01` | 1. ส่งซ้ำ `seq` เดิมครบ 3 ครั้งแล้วได้ `ACK`<br>2. `SN01` retry ครบ `MAX_RETRIES=3` (รวม 4 ครั้ง ~800 ms) พิมพ์ `no ACK` LED กะพริบถี่ 3 ครั้ง ไม่ค้าง loop; พลาด 3 รอบติดพิมพ์ `No ACK received repeatedly; searching for gateway channel...` | |
| **TC-F05** | E6 (OTA Update & Failure/Rollback) *(เฉพาะกรณีเลือก E6)* | `GW01` ตั้ง partition OTA (`min_spiffs.csv`) และเชื่อม Wi-Fi *(หากทีมสลับ E6 เป็น E7 On-Device ML ให้ข้ามเคสนี้และบันทึกผล Inference Latency/RAM แทน)* | 1. อัปเดตเฟิร์มแวร์ผ่าน Wi-Fi OTA (เปลี่ยนเลข `FW_VERSION`)<br>2. จำลองตัด Wi-Fi หรือส่งไฟล์เสียหายระหว่างอัปโหลด OTA เพื่อตรวจความปลอดภัย | 1. อัปเดตสำเร็จโดยไม่เสียบสาย USB และรายงาน `FW_VERSION` ใหม่หลังรีบูต<br>2. เมื่อ OTA ล้มเหลว บอร์ดไม่ brick และ Rollback/รันเฟิร์มแวร์เดิมต่อได้ตามปกติ | |
| **TC-F06** | Field Test 24 ชม. & E5 Security Audit | `SN01` + `SN02` + `SN03` + `GW01` รันต่อเนื่องในห้องจริง | 1. รันต่อเนื่อง 24 ชม. พร้อมเก็บ Serial (`collect_serial_log.py`) + Export Firebase (`export_firebase.py`) + Ground Truth<br>2. รัน `FB_PASSWORD='...' bash firebase/test_rules.sh` และตรวจ Git ว่าไม่มี secret หลุด | Uptime `>= 99%`, PDR `>= 95%`, AI Accuracy `>= 85%`, E2E Latency `< 1000 ms`, `test_rules.sh` ผ่าน `15/15` (`0 failure(s)`), ไม่มี Webhook/Password หลุดใน Git | |

---

## 3. ตารางสรุปสถานะ Rubric Audit (อัปเดตจากโค้ดจริง ณ 4 ธ.ค. 2026)

| หัวข้อ | เกณฑ์อาจารย์ | สถานะโค้ดจริงปัจจุบัน | สิ่งที่ต้องทำก่อน Demo (8 ธ.ค.) |
| :---: | --- | :---: | --- |
| **M1** | Sensors >= 5 ชนิด (ลูก >= 2, แม่ >= 2) | **ผ่านขั้นต่ำ (5 ชนิด)** | ลูก: DHT11 + SW-420 (2); แม่: LDR + PIR + HC-SR04 (3); **BLE Scanner ยังเป็น `false` (`-127`)** — แนะนำเปิดใช้งานเพื่อให้ตรง Proposal |
| **M2** | Actuator >= 1 ชนิด | **ผ่าน** | Servo ×2 (AC GPIO26, Light GPIO25) ทำงานผ่าน `servoTask` |
| **M4** | AI Model (ห้าม if-else / fixed threshold) | **เสี่ยงตก (Rule-Based)** | `AirtomicRuleAI.cpp` ยังเป็น Rule-Based Scoring → **ต้องเทรน ML จากข้อมูลจริงแล้ว export รันบน ESP32** |
| **M7** | Safety (Servo Timeout + Manual Stop) | **ผ่านบางส่วน** | Timeout `1500 ms` + PWM detach ผ่านแล้ว; **`setServoEmergencyStop()` ยังไม่มีปุ่ม/ตัวเรียกใช้** |
| **E1** | FreeRTOS >= 3 Tasks + Priorities + Sync | **ผ่าน (ควรปรับ Priority)** | มี 4 Tasks (`loopTask`, `Firebase`, `Discord`, `Servo`) + 5 Queues; ควรแยก Priority ให้มีเหตุผลชัดกว่านี้ |
| **E2** | Hardware Interrupt + Deferred Processing | **ผ่าน** | PIR (`onPirRising`) และ SW-420 (`markVibration`) ใช้ `IRAM_ATTR` ISR + critical section |
| **E4** | Reliable Comms (ACK/Retry + Buffer) | **ผ่านครบ** | Unicast ESP-NOW ACK/Retry (3x) + Dedup + `cloudQueue` (32 slots `xQueuePeek`) + `If-Match: null_etag` |
| **E5** | TLS + Auth + Secret Hygiene | **ต้องแก้ Secret หลุด** | TLS CA pinning + RTDB Rules ผ่านแล้ว แต่ **`gateway_secrets.example.h:17` มี Discord Webhook จริงหลุด!** ต้อง Revoke & ลบทันที |
| **E6/E7** | OTA Update (E6) หรือ On-Device ML (E7) | **ยังไม่มี E6 OTA** | **แนะนำสลับเป็น E7 (On-Device ML)** พร้อมกับการแก้ M4 เพื่อให้ครบทั้งคู่ในงานเดียว |
| **Scale** | Multi-node Scalability | **ผ่าน (พร้อมทดสอบ)** | Gateway (`kMaxAiNodes=8`) + Dashboard `<select>` + `tests/sim_nodes/` พร้อมรัน `SN01`+`SN02`+`SN03` |
