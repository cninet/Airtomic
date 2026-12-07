# โพยหลักฐาน Self-Assessment ข้อ 16–60 — โปรเจกต์ Airtomic

> **กำหนดส่ง MyCourseVille:** คืนวันจันทร์ที่ 7 ธ.ค. 2026 เวลา 23:59 น.  
> **GitHub Repository:** `https://github.com/cninet/Airtomic`  
> **วิธีใช้:** ก๊อปปี้ข้อความในคอลัมน์ **"หลักฐานพร้อมวางในฟอร์ม (File + Line / ตัวเลขจริง)"** ไปวางประกอบคะแนนแต่ละข้อในฟอร์ม Self-Assessment; รายการที่มีแท็ก **`[เติมก่อน 23:59 จ. 7 ธ.ค.]`** คือจุดที่ต้องนำลิงก์วิดีโอ/เลขหน้า PDF/ผลเทสต์ระยะสั้นมาเติมให้ครบก่อนกดส่ง

---

## 1. Minimum Requirements (M1–M8) — ป้องกันโดนหักคะแนน (-2 ต่อข้อที่ขาด)

| รหัส | เกณฑ์อาจารย์ | สถานะ | หลักฐานพร้อมวางในฟอร์ม (File + Line / ตัวเลขจริง) |
| :---: | --- | :---: | --- |
| **M1** | Sensors ≥ 5 ชนิด (Node ≥ 2, Gateway ≥ 2) | **ผ่านครบ 5 ชนิด** | • **Sensor Node (2 ชนิด):** DHT11 GPIO4 (`airtomic/include/node_config.h:18`, `airtomic/src/main.cpp:21,350-351`) + KY-002 GPIO27 (`airtomic/include/node_config.h:19`, `airtomic/src/main.cpp:73-77,327-329`)<br>• **Gateway (3 ชนิด):** LDR GPIO34 (`airtomic/src/gateway/local_sensors.cpp:10,130-132,200-201`) + HC-SR501 PIR GPIO32 (`local_sensors.cpp:11,54-96,142`) + HC-SR04 TRIG GPIO27/ECHO GPIO33 (`local_sensors.cpp:12-13,98-108,157-195`) |
| **M2** | Actuator ≥ 1 ชนิด (Physical motion) | **ผ่าน (2 ตัว)** | Servo MG90S/SG90 ×2: AC Servo GPIO26 + Light Servo GPIO25 ขับด้วย 50 Hz 14-bit LEDC PWM แบบ push-and-return (`airtomic/src/gateway/servo_actuator.cpp:44-71,128-189`) |
| **M3** | Node → Gateway Transmission | **ผ่าน** | ESP-NOW Unicast ส่งโครงสร้างไบนารี `NodeMsg` 26 B ทุก 5 s (`airtomic/include/messages.h:11-29`, `airtomic/src/main.cpp:237-266` ↔ `airtomic/src/gateway/main.cpp:412-419,553-616`) |
| **M4** | AI Component (Closed-loop, ห้าม if-else) | **ผ่าน (Dual ML)** | โมเดล On-device ML เทรนจากข้อมูลจริง 9,079 แถว (`ai_model/train_and_export.py`, `ai_model/cpp/AirtomicMLModel.h:23-192`): Model 1 Tiny MLP `7→8→3` (`predictRoomStateProba` L110-149) + Model 2 AC LogReg `6→1` (`predictAcOnProba` L172-187), เรียกใช้ใน `ai_model/cpp/AirtomicRuleAI.cpp:309,709` เพื่อตัดสินใจสั่ง Servo ปิดแอร์/ไฟอัตโนมัติแบบ Closed-loop (`airtomic/src/gateway/main.cpp:640-671`) |
| **M5** | Cloud Storage + Dashboard | **ผ่าน** | • **Cloud:** Firebase Realtime Database (`/nodes/<id>`, `/history/<id>/<historyId>`, `/cmd/<id>`) ที่ `airtomic/src/gateway/firebase_cloud.cpp:144-236`<br>• **Dashboard:** Next.js Real-time Web Dashboard (`airtomic-dashboard/app/page.tsx:54-190`, `LogPanel.tsx`) + โหมด Test Servo (`page.tsx:473,517,554`) |
| **M6** | Notification System | **ผ่าน** | Discord Webhook HTTPS Alert (`airtomic/src/gateway/discord_notify.cpp:24-52`, `airtomic/src/gateway/main.cpp:219-410,649-669,777-798`) แจ้งเตือน ABSENT+Wasting, AI/Remote สั่งปิด, AC/Light เปลี่ยนสถานะ, ประตูเปิดค้าง, เข้า/ออกห้อง, อุณหภูมิ/ความชื้นสูง, Wi-Fi หลุด/กลับมา และสรุปรายชั่วโมง |
| **M7** | Safety Rules (Section 4.3) | **ผ่านครบ** | • **No 220V Mains:** ทั้งระบบใช้ไฟ 5V DC + Servo กดสวิตช์/รีโมตแบบ Non-invasive<br>• **Servo Anti-stall Timeout:** `maxActiveMs = 1500 ms` + `detachPinLow()` เสมอ + Cooldown `minGapMs = 3000 ms` (`servo_actuator.cpp:55-56,68-69,100-126,178-179`)<br>• **Manual Emergency Stop:** กดปุ่ม BOOT GPIO0 (`gateway/main.cpp:50,737-752,852`) หรือพิมพ์ `STOP`/`RESUME` ผ่าน Serial (`gateway/main.cpp:755-775`) เรียก `setServoEmergencyStop()` (`servo_actuator.cpp:274-283`)<br>• **Cloud Safety:** `firebase/database.rules.json:35` อนุญาตเฉพาะคำสั่ง `"OFF"` |
| **M8** | Public Git Repo + Commit ครบ 5 คน | **ผ่าน** | Public Repo `github.com/cninet/Airtomic`; ตรวจ `git shortlog -sn` มีประวัติคอมมิตครบทั้ง 5 สมาชิก (`setthawut`, `Lattapol`, `Varanjit`, `Chotiwat`, `PeemPattadon`) |

---

## 2. Section I — Problem Definition (5 คะแนน) & Section II — Architecture & Scalability (5 คะแนน)

| หมวด / คะแนน | คะแนนที่เคลม | หลักฐานพร้อมวางในฟอร์ม (File + Line / ตัวเลขจริง) |
| --- | :---: | --- |
| **I. Relevance & Evidence (5/5)** | **5/5** | ปัญหานิสิตลืมปิดไฟ/แอร์ในหอพัก + ข้อจำกัด PIR เดิมที่ตัดไฟผิดขณะนอนหลับ; อ้างอิงใน Proposal + รายงาน PDF Section 1–2 (รายงานหลักหน้า 1) |
| **II. Architecture & Data Flow (2/2)** | **2/2** | • Binary Contract `NodeMsg` (26 B) / `AckMsg` (13 B) พร้อม `static_assert` (`airtomic/include/messages.h:11-29`)<br>• JSON Schema ขึ้น Firebase (`airtomic/src/gateway/firebase_cloud.cpp:151-168`, `airtomic-dashboard/interfaces.ts:1-18`)<br>• Real-time Gateway processing + Block Diagram ใน `README.md` และรายงาน PDF (รายงานหลักหน้า 2–4) |
| **II. Scalability (2/3 หรือ 3/3)** | **2/3** *(หรือ 3/3 หากมีบอร์ดจริงตัวที่ 2)* | • Gateway แยก `NodeAiSlot` อิสระสูงสุด `kMaxAiNodes = 8` โหนด (`gateway/main.cpp:27,164,198-214`) และล็อก Servo เฉพาะ `kActuatorNodeId = "SN01"` (`gateway/main.cpp:29,572-577`)<br>• Dashboard รองรับ Dropdown สลับหลายโหนด (`airtomic-dashboard/app/page.tsx:127-128,374-383`)<br>• **2/3:** 1 Physical (`SN01`) + 2 Simulated (`SN02`, `SN03`) ผ่าน `tests/sim_nodes/sim_nodes.ino` (ESP-NOW 26 B ตรง `messages.h`)<br>• **3/3:** หากแฟลชบอร์ดจริงตัวที่ 2 (`nodeId[] = "SN02"` ใน `airtomic/include/node_config.h:7`) รันพร้อม `SN01` (สาธิต 1 Physical + 2 Simulated เคลม 2/3 คะแนน; วิดีโอนาทีที่ 03:58–04:59) |

---

## 3. Section II′ — Embedded Engineering Depth (เลือก 5 ข้อพอดี = 10/10 คะแนน)

| ข้อ | หัวข้อ | คะแนน | หลักฐานพร้อมวางในฟอร์ม (File + Line / ตัวเลขจริง) |
| :---: | --- | :---: | --- |
| **E1** | **RTOS Multitasking** | **2/2** | FreeRTOS 5 Tasks (+ Arduino `loopTask`) พร้อม Priority 4/3/2/1 ที่มีเหตุผลชัดเจน (`airtomic/src/gateway/main.cpp:35-46`):<br>• `servoTask` **Prio 4** (`servo_actuator.cpp:28,191-198,214`) — safety-critical ตัด PWM ทันทีเมื่อ timeout/E-Stop<br>• `aiControlTask` **Prio 3** (`gateway/main.cpp:43,720-734,848-849`) — รับ `radioQueue` รัน ML + สั่งงาน<br>• `pirEventTask` **Prio 3** (`local_sensors.cpp:24,62-96,137`) — bottom-half ของ PIR ISR<br>• `uploadTask` **Prio 2** (`gateway/main.cpp:44,674-716,842`) — HTTPS Firebase + `/cmd` poll ไม่ขวางงานควบคุม<br>• `discordTask` **Prio 1** (`gateway/main.cpp:45,777-798,832`) + `loopTask` **Prio 1** (`gateway/main.cpp:857-878`)<br>• การสื่อสาร: 5 FreeRTOS Queues (`radioQueue`, `cloudQueue`, `alertQueue`, `remoteCmdQueue`, `servoQueue`), Task Notification (`vTaskNotifyGiveFromISR`/`ulTaskNotifyTake`), และ `portMUX_TYPE` (`pirMux`, `doorMux`) |
| **E2** | **Interrupt-driven I/O** | **2/2** | • **PIR Deferred ISR (Gateway):** `IRAM_ATTR onPirEdgeIsr()` (`local_sensors.cpp:54-59`, `attachInterrupt` L142) ทำเฉพาะแจ้ง `vTaskNotifyGiveFromISR` (L57) + `portYIELD_FROM_ISR` (L58) ไม่ทำ Serial/GPIO/Lock ใน ISR แล้วปลุก `pirEventTask` (`local_sensors.cpp:62-96`, `ulTaskNotifyTake` L76) มาบันทึก timestamp/latch (0% CPU เมื่อนิ่ง ไม่มี busy polling)<br>• **KY-002 ISR (Node):** `IRAM_ATTR markVibration()` (`airtomic/src/main.cpp:73-77,328-329`) ตั้ง flag ใน critical section |
| **E4** | **Reliable Communication** | **2/2** | • **Node ↔ Gateway (ACK/Retry + Auto-sweep):** Unicast ESP-NOW รอ `AckMsg` ภายใน `ACK_TIMEOUT_MS = 200 ms`, Retry สูงสุด `MAX_RETRIES = 3` ด้วย `seq` เดิม, กวาดหาช่อง 1–13 อัตโนมัติเมื่อพลาด 3 รอบติด (`airtomic/src/main.cpp:237-315`)<br>• **Gateway Dedup:** `recentlyAccepted()` ในหน้าต่าง `kDuplicateWindowMs = 1100 ms` ส่ง ACK กลับแต่ไม่บันทึกซ้ำ (`gateway/main.cpp:22,433-443,560-563`) — พิสูจน์จริง 0 duplicates จาก 16,581 pkts<br>• **Store-and-Forward Buffer:** `kCloudQueueDepth = 64` slots (= 320 s หรือ >5 นาที, `gateway/main.cpp:25,688-703,815`) ใช้ `xQueuePeek` ก่อนค่อย `xQueueReceive` หลังอัปโหลดสำเร็จ + Idempotent `If-Match: null_etag` (`firebase_cloud.cpp:53,101-128`) |
| **E5** | **Security** | **2/2** | • **TLS CA Verification:** `WiFiClientSecure` + `tls.setCACert(GOOGLE_ROOT_CAS)` ไม่ใช้ `setInsecure()` (`firebase_cloud.cpp:42-43`, `discord_notify.cpp:39-40`, `firebase_certs.h`)<br>• **Auth + RBAC Rules:** Firebase Email/Password ID Token refresh ทุก 50 นาที (`firebase_cloud.cpp:22,60-86`) + `firebase/database.rules.json` (default deny, `operators/<uid>`, append-only `history`, `cmd` รับเฉพาะ `"OFF"`)<br>• **Secret Hygiene:** `gateway_secrets.h` อยู่ใน `.gitignore`, ล้าง Discord Webhook ออกจาก `gateway_secrets.example.h:18` แล้ว (รันจริงผ่าน 15/15 เคส `0 failure(s)` ใน `tests/metrics/data/real/manual_tests_2026-12-07/rules_test_2026-12-07.txt`) |
| **E7** | **On-Device AI** *(เปลี่ยนจาก E6 OTA)* | **2/2** | • **เหตุผลที่เปลี่ยน E6 → E7 (ระบุในรายงานตามเกณฑ์ Section II′):** เพื่อให้การจำแนกสถานะห้องและแอร์เป็น Machine Learning จริงรันบน ESP32 Gateway เอง (ตอบโจทย์ M4 และทำงานออฟไลน์ได้แม้เน็ตหลุด) ตาม FAQ ข้อ 4 ที่อาจารย์ยืนยันว่า E7 รันบน Gateway ได้<br>• **หลักฐานโค้ด:** `ai_model/train_and_export.py` → `ai_model/cpp/AirtomicMLModel.h` (`496 bytes` Flash, 124 float32, 0 B heap): Tiny MLP `7→8→3` (420 B, `L110-149`) + AC LogReg `6→1` (76 B, `L172-187`), เชื่อมเข้า Gateway via `airtomic/src/gateway/ai_rule_bridge.cpp:3`, Build จริง RAM 17.6% / Flash 82.1% (`ai_model/README.md:19`) |

---

## 4. Section III — Implementation (20 คะแนน) & Section IV — Testing & Analysis (10 คะแนน)

| หมวด / คะแนน | คะแนนที่เคลม | หลักฐานพร้อมวางในฟอร์ม (File + Line / ตัวเลขจริง) |
| --- | :---: | --- |
| **III. Functionality (8/8)** | **8/8** | ครบทุกฟีเจอร์: 5 เซนเซอร์ + ESP-NOW ACK + On-device Dual ML + Servo ×2 Auto/Remote + Verification + E-Stop + Firebase + Next.js Dashboard + Discord Alert (สาธิตครบในวิดีโอนาทีที่ 01:40–04:59) |
| **III. Field Testing (2/3 หรือ 3/3)** | **2/3** *(3/3 หากมีผู้ใช้จริง/หลายห้อง)* | เก็บข้อมูลต่อเนื่องจริง **24.00 ชม.** ในห้องพักจริง (`tests/metrics/data/real/05122026-06122026-1033-raw.csv`, 16,581 pkts) + ชุดสะอาดต่อเนื่องข้ามคืน **12.62 ชม.** (`05122026-06122026-1033-clean`, 9,079 pkts, 100% continuity) (ติดตั้งทดสอบในห้องพักนิสิตจริงต่อเนื่อง 24 ชม.) |
| **III. Robustness (3/3)** | **3/3** | Operational Uptime 24h **99.41%** (Overnight 12.62h **100.00%**), กู้คืนเองได้หลังรีบูต 5 ครั้งใน 24h + Auto Wi-Fi retry (`gateway/main.cpp:183-196`) + Channel sweep (`main.cpp:268-315`) (Power Cycle ฟื้นตัว 11.57 ± 0.86 s `n=3`, Wi-Fi Drop 60 s Flush ครบ `0 reboots`, ถอด DHT11 สลับ KY-002 Fallback สำเร็จใน `manual_tests_2026-12-07/`) |
| **III. Build Quality (3/3)** | **3/3** | Enclosure / การจัดสายไฟ / ขายึด Servo แบบ Non-invasive (ยึดแผ่นฟิวเจอร์บอร์ดกาว 3M ไม่เจาะผนัง ดังรูปที่ 3-2 หน้า 3 และวิดีโอนาทีที่ 01:40–02:09) |
| **III. User Experience (3/3)** | **3/3** | Next.js Dashboard (`airtomic-dashboard/app/page.tsx`, Responsive มือถือ, Live `LogPanel`, โหมด Test Servo, สลับหลายโหนด) + Discord Alert ภาษาไทยชัดเจน |
| **IV. Test Plan & Procedure (3/3)** | **3/3** | `tests/TEST_PLAN.md` + `tests/REPORT_TEST_SUMMARY.md` ครบ 3 กลุ่ม (Normal Use `TC-N01..N05`, Edge Cases `TC-E01..E04`, Failure Conditions `TC-F01..F04`) พร้อมขั้นตอนและผลจริง (บันทึกผลครบทั้ง 13 เคสใน `tests/REPORT_TEST_SUMMARY.md` และ `manual_tests_2026-12-07/`) |
| **IV. Quantitative Metrics (4/4)** | **4/4** | วัดด้วยข้อมูลจริงครบ ≥ 3 ตัวชี้วัดพร้อม Repeat Variation (`n, mean, std, min, max, p95`) ใน `tests/metrics/output_real/summary_metrics.md` และกราฟ 300 DPI (`01..04_*.png`):<br>1. **PDR (24h):** Active **99.68%** (`16,581/16,635`), All monotonic **98.18%**, Hourly **99.54 ± 1.18%** (`n=27`), Overnight 12.62h **100.00%**<br>2. **AI Accuracy (`ai_model/ml_evaluation_report.md`):** MLP CV **93.15%** (F1 **96.10%**, Replay **94.18%**, `SLEEP→ABS` **0.00%**); AC LogReg CV **97.15%** (Replay **99.39%**); Light **100.00%**<br>3. **Uptime (24h):** Operational **99.41%** (Overnight **100.00%**)<br>4. **Latency & Auto-Recovery:** `Sensor→Dashboard` 1,593.54 ± 31.91 ms (`n=30`), `Dashboard→Servo` มัธยฐาน 2,805.40 ms / เฉลี่ย 4,002.27 ms (`n=10`), Power Recovery 11.57 ± 0.86 s (`n=3`), Wi-Fi Recovery 32.25 ± 7.00 s (`n=2`) |
| **IV. Analysis & Comparison (3/3)** | **3/3** | ตาราง 4.1 (เทียบค่าจริงกับเป้าหมายโปรเจกต์) และ ตาราง 4.2 (เทียบกับ PIR ทั่วไป / SwitchBot Bot / Smart IR Blaster) ใน `tests/metrics/output_real/summary_metrics.md` |

---

## 5. Section V & VI — Presentation, Video & Report (20 คะแนน)

| รายการ | สถานะ / สิ่งที่ต้องแนบ |
| --- | --- |
| **Video (3–5 นาที, 4 คะแนน)** | อัปโหลด YouTube ความยาว 4:59 นาที (00:00 แนะนำทีม/จุฬาฯ, 00:04 ปัญหา/สำรวจ, 01:00 สถาปัตยกรรม, 01:40 ชิ้นงานจริง, 02:10 สั่งปิดผ่านเว็บ, 02:49 Auto-Off + Discord, 03:58 Multi-node `SN01–SN03`) |
| **Final Report PDF (≤ 10 หน้า, 6 คะแนน)** | ครบ 6 ส่วน (Intro, Related Work, System Design, Test Results, Discussion, Roles + Git Link + AI Tools Declaration) เนื้อหาหลักหน้า 1–8 (รวม 8 หน้า ≤ 10 หน้า) ครบทั้ง 6 บท + เอกสารอ้างอิง + ภาคผนวก ก–ข |
| **Presentation & Live Demo (10 คะแนน)** | เตรียม Hotspot มือถือส่วนตัว + ปรับ `kUseDemoFastAi = true` (`gateway/main.cpp:34`) เฉพาะตอนเดโม 8 ธ.ค. + ซ้อม Q&A ทุกคน |
