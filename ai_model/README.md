# Airtomic On-Device Machine Learning (`ai_model`)

โมดูล **On-Device ML (TinyML)** ที่รันบน **ESP32 Gateway** โดยตรง (ผ่านเกณฑ์ **M4** และ **E7: On-device AI**) ใช้เซนเซอร์สาย 5 ชนิดที่มีอยู่จริงบนบอร์ด (ไม่ต้องพึ่ง BLE และไม่ต้องลงไลบรารี ML ภายนอกเพิ่มใน PlatformIO)

---

## สถาปัตยกรรมโมเดล (Dual On-Device ML + Safety Guard)

แยกการทำนาย **สถานะห้อง** กับ **สถานะแอร์** ออกจากกันเป็น 2 โมเดลอิสระ เพื่อให้รองรับครบทุก Combination (`Status × AC × Light`) และแก้ปัญหา `SW-420` ตรวจแรงสั่นแอร์ไม่ติด:

| ส่วนประกอบ | อัลกอริทึม / วิธี | ฟีเจอร์อินพุต (Causal, ตรงกัน 100% ระหว่าง Python & C++) | ขนาดบน ESP32 |
| :--- | :--- | :--- | :---: |
| **Model 1 — Room Status**<br>(`AWAKE` / `SLEEPING` / `ABSENT`) | **Tiny MLP Neural Network**<br>(`7 → 8 → 3`, `StandardScaler` + ReLU + Softmax, L2 `alpha=1.0`, balanced weights) | **7 ฟีเจอร์จาก PIR + ประตู (HC-SR04) เท่านั้น:**<br>`pir`, `log_idle_ratio`, `pir_rate_short` (30s), `pir_rate_mid` (2m), `pir_rate_long` (5m), `unconfirmed_exit`, `door_delta_norm` | **420 bytes**<br>(105 floats) |
| **Model 2 — AC State**<br>(`ON` / `OFF`) | **Binary Logistic Regression**<br>(`6 → 1`, `StandardScaler` + Sigmoid, L2 `C=0.2`, capped weights `≤ 3×` + Hysteresis `0.60 / 0.40` + Debounce `3 ON / 4 OFF`) | **6 ฟีเจอร์จาก DHT11 (ไม่พึ่งระดับความชื้นห้องฐาน):**<br>`temp_ema30s`, `temp_ema_d15s`, `temp_ema_d30s`, `temp_ema_d60s`, `temp_ema_d120s`, `hum_ema_d120s` *(fallback เป็น SW-420 เฉพาะเมื่อ DHT11 หลุด/NaN)* | **76 bytes**<br>(19 floats) |
| **Light State**<br>(`ON` / `OFF`) | **Calibrated Hysteresis** | `LDR` (`ON >= 1500`, `OFF <= 1000`, รองรับ `lightInverted` สำหรับ KY-018) หรือ `BH1750 lux` | — |
| **Safety Guard (M7)** | Embedded State Guard (ไม่ใช่ตัวจำแนกสถานะ) | กัน PIR warm-up 60 วิแรก, ต้องมั่นใจ `ABSENT` (`conf >= 0.75`) ต่อเนื่องครบ `alertDelayMs` / `absentConfirmMs` ก่อนแจ้ง Discord / สั่ง Servo, พร้อม Verification + ล็อก target ที่ `VERIFIED_OFF` แล้วไม่ให้กดซ้ำ + Retry cap (สูงสุด 2 ครั้ง) | — |

- **รวมขนาดพารามิเตอร์ทั้ง 2 โมเดล:** **`496 bytes`** ใน Flash (`124 float32`), **`0 bytes` heap allocation**, รัน inference ระดับไมโครวินาที
- **Gateway Build จริง (`env:gateway` on DOIT ESP32 DevKit V1):** RAM `17.6%` (`57,588 / 327,680 B`), Flash `82.1%` (`1,076,211 / 1,310,720 B`)

---

## โครงสร้างไฟล์

```text
ai_model/
├── README.md                    # เอกสารสถาปัตยกรรมและคำสั่งรันเทรน/ทดสอบ
├── train_and_export.py          # เทรน Model 1 + Model 2 (Episode Holdout CV) และ export .h
├── ml_evaluation_report.md      # สรุป Metrics, ตารางเทียบ 4 โมเดล และ Confusion Matrix
└── cpp/
    ├── AirtomicMLModel.h        # Pure C++11/17 ML inference header (สร้างอัตโนมัติจาก Python)
    ├── AirtomicRuleAI.h         # Interface ที่ Gateway เรียกใช้ (คง signature เดิม 100%)
    ├── AirtomicRuleAI.cpp       # Feature extraction + เรียก AirtomicMLModel.h + Safety Guard
    └── test_rule_ai.cpp         # Unit tests บน PC (24 เคส รวม auto-synced parity, humid/dry, debounce/verify & gap reset)
```

---

## ผลประเมินจากข้อมูลห้องพักจริง (`9,079` แถว · `12.62` ชม.)

- **Episode / Time-Based Holdout Validation (ไม่สุ่มแถวปนกัน กัน Data Leakage):**
  - **Model 1 (Room Status — Tiny MLP `7→8→3`, Purged Chronological 2-Fold, `purge=60`):**
    - Fold 1 (เทรนครึ่งแรก → เทสต์ครึ่งหลัง, `purge=60`): **Accuracy `96.10%`, Macro-F1 `93.31%`, `ABSENT Recall 100.0%` (`420/420`), `SLEEP → ABSENT 0.00%` (`0/3,447`)**
    - Fold 2 (สลับเทรนครึ่งหลัง → เทสต์ครึ่งแรก, `purge=60`): **Accuracy `90.20%`, Macro-F1 `75.86%`, `SLEEP → ABSENT 0.00%`**
  - **Model 2 (AC State — Logistic Regression `6→1`, `purge=24`):**
    - Leave-One-OFF-Episode-Out 3 Folds: **Accuracy `97.01% / 97.79% / 96.67%`** (Macro-F1 `96.56% / 97.06% / 96.63%`, ผ่าน physical weight-sign & humid/dry generalization `13/13`)
- **C++ End-to-End Replay ครบทั้ง `9,079` แถว (`AirtomicRuleEngine::update`):**
  - Status Acc: **`94.18%`** (`ABSENT Recall 99.31%`, `SLEEP → ABSENT = 0/6,520`, False Auto-Off ขณะนอน = **`0`**)
  - AC Acc: **`99.39%`** (สลับสถานะ **`5/5`** ตรงกับจริงทุกครั้ง, `0` false flips กลางคืน แม้ `ac_vibration = 0` ทุกแถว) · Light Acc: **`100.00%`**
  - ความตรงกันระหว่าง C++ กับ Python `scikit-learn`: ต่างกันสูงสุด `< 5 × 10⁻⁶`

รายละเอียด Confusion Matrix และตารางเปรียบเทียบกับ `Logistic Regression`, `Random Forest`, `Decision Tree` ดูได้ใน [ml_evaluation_report.md](ml_evaluation_report.md)

---

## คำสั่งใช้งาน (เทรนใหม่ / รันเทสต์ / Build ESP32)

### 1. เทรนโมเดลใหม่และ Export `AirtomicMLModel.h` ทันทีที่ได้ข้อมูล CSV ใหม่
```powershell
python ai_model\train_and_export.py --input "C:\CEDT\Y2T1\EM SYS\Project\05122026-06122026-1033-clean.csv"
```
*(หรือระบุไฟล์จาก `prepare_ai_dataset.py` เช่น `--input tests\metrics\data\real\ai_training_dataset.csv`)*

### 2. คอมไพล์และรัน C++ Unit Tests บน PC (24 เคส)
```powershell
g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iai_model\cpp ai_model\cpp\AirtomicRuleAI.cpp ai_model\cpp\test_rule_ai.cpp -o $env:TEMP\test_rule_ai.exe
& $env:TEMP\test_rule_ai.exe
```

### 3. Build เฟิร์มแวร์ ESP32 Gateway (`env:gateway`)
```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d airtomic -e gateway
```
*(ไม่ต้องแก้โค้ดใน `airtomic/src/gateway/main.cpp` เพราะเชื่อมผ่าน `airtomic/src/gateway/ai_rule_bridge.cpp` และ `-I../ai_model/cpp` ใน `platformio.ini` โดยอัตโนมัติ)*
