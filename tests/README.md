# Airtomic QA, Simulation & Quantitative Evaluation Suite (`tests/`)

โฟลเดอร์นี้รวบรวมเครื่องมือทดสอบของโปรเจกต์ **Airtomic** (Embedded System CEDT 2026) ครอบคลุม:

1. **Section II — Scalability:** จำลองโหนด `SN02`, `SN03` (ผ่าน ESP-NOW หรือ Firebase) คู่กับบอร์ดจริง `SN01` พร้อมคู่มือเพิ่มบอร์ดจริง `SN02`
2. **Section IV — Test Plan (3/3):** [TEST_PLAN.md](TEST_PLAN.md) (ฉบับเต็ม) และ [REPORT_TEST_SUMMARY.md](REPORT_TEST_SUMMARY.md) (ฉบับย่อ 1–1.5 หน้าสำหรับวางในรายงาน PDF)
3. **Section IV — Quantitative Metrics (4/4) & Analysis (3/3):** เก็บข้อมูลจริง 1 ชม. → เตรียม Dataset เทรน AI → เก็บข้อมูลจริง 24 ชม. → วิเคราะห์ 4 ตัวชี้วัดหลักพร้อมกราฟ 300 DPI และตารางเปรียบเทียบ

---

## Checklist ลำดับคำสั่งรันจริง (ตั้งแต่เก็บข้อมูล 1 ชม. → 24 ชม. → ออกกราฟจริง)

> ก๊อปปี้รันทีละบรรทัดจากโฟลเดอร์รากของโปรเจกต์ (`Airtomic/`) — เปลี่ยน `<PORT>` เป็นพอร์ต USB ของ Gateway (เช่น `/dev/cu.usbserial-0001` บน macOS หรือ `COM6` บน Windows)

### เตรียมสภาพแวดล้อมครั้งเดียว
```bash
python3 -m venv .venv
.venv/bin/pip install -r tests/metrics/requirements.txt
cp tests/sim_nodes/.env.example tests/sim_nodes/.env   # กรอก FB_DB_URL, FB_API_KEY, FB_EMAIL, FB_PASSWORD
cp tests/metrics/data/real/ai_ground_truth_intervals.example.csv tests/metrics/data/real/ai_ground_truth_intervals.csv
```

### เฟสที่ 1: เก็บข้อมูลจริง 1 ชม. แรก → สร้าง Dataset ให้ทีม AI เทรนโมเดลทันที
```bash
# 1.1 เปิดจับ Serial สดจาก Gateway ระหว่างทดลองครบ 3 สถานะ (AWAKE / SLEEPING / ABSENT) นาน 1 ชม.
.venv/bin/python tests/metrics/collect_serial_log.py --port <PORT> --duration-hours 1 --out tests/metrics/data/real/serial_1h.csv --raw-log tests/metrics/data/real/gateway_1h.log

# 1.2 Export ข้อมูล 1 ชม. จาก Firebase RTDB
.venv/bin/python tests/metrics/export_firebase.py --since-hours 1 --out tests/metrics/data/real/firebase_export_1h.json

# 1.3 แก้ช่วงเวลาเฉลยใน tests/metrics/data/real/ai_ground_truth_intervals.csv (คอลัมน์ start_time,end_time,label) แล้วสร้างชุดข้อมูลเทรน AI
.venv/bin/python tests/metrics/prepare_ai_dataset.py --input tests/metrics/data/real/firebase_export_1h.json --intervals tests/metrics/data/real/ai_ground_truth_intervals.csv --out tests/metrics/data/real/ai_training_dataset.csv
```
ส่งไฟล์ `tests/metrics/data/real/ai_training_dataset.csv` ให้ทีม AI นำไปเทรนและ Export เป็น C++ บน Gateway ได้ทันทีโดยไม่ต้องรอครบ 24 ชม.

### เฟสที่ 2: เก็บข้อมูล Field Test จริง 24 ชม. (หลังแฟลชโมเดล AI จริงแล้ว)
```bash
# 2.1 เปิดจับ Serial สดจาก Gateway ต่อเนื่อง 24 ชม. (ระหว่างรันให้ทดสอบตัด Wi-Fi 60s และตัดไฟ 15s อย่างน้อยอย่างละ 1–2 ครั้ง)
.venv/bin/python tests/metrics/collect_serial_log.py --port <PORT> --duration-hours 24 --out tests/metrics/data/real/serial_events_real.csv --raw-log tests/metrics/data/real/gateway_raw.log

# 2.2 (ทางเลือก) หากเก็บ raw log แยก หรือมี SIM_LOG จาก sim_nodes.ino ให้แปลง/รวมภายหลัง:
.venv/bin/python tests/metrics/collect_serial_log.py --parse-file tests/metrics/data/real/gateway_raw.log --sim-file tests/metrics/data/real/sim_nodes_raw.log --out tests/metrics/data/real/serial_events_real.csv

# 2.3 หลังครบ 24 ชม. Export ข้อมูลจริงจาก Firebase RTDB
.venv/bin/python tests/metrics/export_firebase.py --since-hours 24 --out tests/metrics/data/real/firebase_export_real.json

# 2.4 ตรวจ Security Rules บน Firebase จริง (E5)
FB_PASSWORD='<gateway-password>' bash firebase/test_rules.sh
```

### เฟสที่ 3: วิเคราะห์ข้อมูลจริง 24 ชม. → ออกกราฟ 300 DPI + ตารางรายงาน
```bash
# อัปเดตช่วงเวลาเฉลย 24 ชม. ใน tests/metrics/data/real/ai_ground_truth_intervals.csv แล้วรัน:
.venv/bin/python tests/metrics/analyze_metrics.py \
  --firebase tests/metrics/data/real/firebase_export_real.json \
  --serial tests/metrics/data/real/serial_events_real.csv \
  --ground-truth tests/metrics/data/real/ai_ground_truth_intervals.csv \
  --output tests/metrics/output_real
```
ผลลัพธ์ใน `tests/metrics/output_real/` พร้อมยกไปใส่รายงาน PDF 10 หน้าได้ทันที:
- `01_latency_analysis.png` — End-to-End Latency (Sensor→Firebase) & Sensor→Servo Latency
- `02_pdr_and_e4_reliability.png` — PDR รายโหนด (±1 Hourly SD) + E4 Retries / Store-and-Forward / Dedup
- `03_ai_confusion_matrix.png` — Confusion Matrix 3×3 + Precision/Recall/F1
- `04_uptime_and_recovery.png` — 24h Uptime Timeline + Auto-Recovery Time เทียบเป้า `< 30 s`
- `summary_metrics.md` — ตารางสถิติ (`n, mean, std, min, median, p95, max`) + **ตาราง 5.1 (Measured vs Target)** + **ตาราง 5.2 (เทียบ PIR / SwitchBot / Smart IR)**

---

## โครงสร้างไฟล์

```text
tests/
├── README.md
├── TEST_PLAN.md                                   # แผนการทดสอบฉบับเต็ม + Rubric Audit
├── REPORT_TEST_SUMMARY.md                         # ตาราง Test Plan ฉบับย่อ (1–1.5 หน้าสำหรับรายงาน PDF)
├── sim_nodes/
│   ├── secrets.example.h                          # คัดลอกเป็น secrets.h (git-ignored)
│   ├── sim_nodes.ino                              # ESP32 จำลอง SN02 + SN03 ผ่าน ESP-NOW (NodeMsg 26 B)
│   ├── .env.example                               # คัดลอกเป็น .env (git-ignored)
│   └── firebase_sim_nodes.py                      # ยิง SN02/SN03 เข้า Firebase ตรงตาม firebase_cloud.cpp
└── metrics/
    ├── requirements.txt                           # Python dependencies (รวม pyserial)
    ├── collect_serial_log.py                      # เก็บ/แปลง Serial Log จริงจาก Gateway (115200 baud)
    ├── export_firebase.py                         # ดึงข้อมูลจริง /history + /nodes จาก Firebase RTDB
    ├── prepare_ai_dataset.py                      # รวม Log จริง + ช่วงเวลาเฉลย -> ai_training_dataset.csv
    ├── analyze_metrics.py                         # วิเคราะห์ 4 ตัวชี้วัด + 4 กราฟ 300 DPI + summary_metrics.md
    ├── generate_mock_data.py                      # สร้าง Mock Data เฉพาะโหมด --mock ไว้เทสต์สคริปต์เท่านั้น
    └── data/real/
        └── ai_ground_truth_intervals.example.csv  # ตัวอย่างไฟล์เฉลยช่วงเวลา (start_time,end_time,label)
```

---

## Multi-Node Scalability (`SN01` + `SN02` + `SN03`)

- **ทางเลือก A (จำลองด้วย ESP32 1 ตัว — `sim_nodes.ino`):** คัดลอก `tests/sim_nodes/secrets.example.h` → `secrets.h` กรอก `GATEWAY_MAC_STR` + `GATEWAY_WIFI_CHANNEL` แล้วแฟลช `tests/sim_nodes/sim_nodes.ino` (กด `h` ใน Serial Monitor 115200 เพื่อดูเมนูล็อกสถานะ/ฉีด Fault: `1/2/3`, `a/s/e`, `d`, `r`, `g`, `n`, `p`)
- **ทางเลือก B (บอร์ดจริง 2 ตัวเพื่อ Scalability 3/3 เต็ม):** เปลี่ยน `nodeId[] = "SN02"` ใน `airtomic/include/node_config.h` บรรทัดที่ 7 แล้วแฟลช `env:sensor_node` ลงบอร์ดลูกตัวที่ 2
- **ทางเลือก C (เทสต์ Dashboard ตรงผ่าน Python):**
  ```bash
  .venv/bin/python tests/sim_nodes/firebase_sim_nodes.py --dry-run --count 4
  .venv/bin/python tests/sim_nodes/firebase_sim_nodes.py --nodes SN02 SN03 --interval 5
  ```

---

## โหมด `--mock` (ไว้เทสต์สคริปต์เท่านั้น — ถูก ignore ใน `.gitignore` และห้ามส่งอาจารย์)

```bash
.venv/bin/python tests/metrics/generate_mock_data.py --mock
.venv/bin/python tests/metrics/prepare_ai_dataset.py --mock
.venv/bin/python tests/metrics/analyze_metrics.py --mock
```
`analyze_metrics.py` จะบล็อกทันทีหากเจอข้อมูล Mock ในโหมดปกติ และจะติดลายน้ำ `[MOCK DATA — DO NOT SUBMIT]` ใน `tests/metrics/output_mock/` เสมอ
