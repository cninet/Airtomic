# Airtomic Quantitative Evaluation & Analysis Summary (Section IV)

## 1. Packet Delivery Rate (PDR) & 24-Hour Field Test Uptime

| Node ID | Reboot Segments | Expected (Monotonic) | Received (Unique) | PDR All Monotonic (%) | PDR Active Sessions (%) | Duplicates in DB | Median Interval (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **SN01** | 5 | 16,889 | 16,581 | **98.18%** | **99.68%** | 0 | 5004 |

- **Hourly PDR Variation (`n=27` windows):** Mean = **99.54%**, Std = 1.18%, Min = 95.24%, Median = 100.00%, P95 = 100.00%, Max = 100.00%
- **Observation Span:** **24.00 hours** (16,581 packets)
- **Operational Uptime (excluding 2 planned hardware-repositioning pauses totaling 51.6 min):** **99.41%** (Unplanned gaps > 30 s: 9 events, 487.4 s total)
- **Raw 24-Hour Uptime (including planned maintenance pauses):** 95.85%
- **Uninterrupted Overnight Clean Run (`05122026-06122026-1033-clean - 05122026-06122026-1033.csv`):** **12.62 hours**, **9,079 packets** (`seq 1490..10568`), PDR = **100.00%**, Uptime = **100.00%** (max gap = 12.7 s, median interval = 5004 ms)

### Monotonic Session Breakdown

| Segment | Seq Range | Duration (min) | Expected | Received | PDR (%) |
| :---: | :---: | ---: | ---: | ---: | ---: |
| Seg 1 | `583..2420` | 153.2 | 1,838 | 1,833 | **99.73%** |
| Seg 2 | `1..4417` | 368.3 | 4,417 | 4,406 | **99.75%** |
| Seg 3 | `1..18` | 1.4 | 18 | 18 | **100.00%** |
| Seg 4 | `1..48` | 3.9 | 48 | 48 | **100.00%** |
| Seg 5 | `1..294` | 24.5 | 294 | 280 | **95.24%** |
| Seg 6 | `549..10568` | 835.1 | 10,020 | 9,996 | **99.76%** |

## 2. On-Device ML Evaluation (Dual Model — 496 Bytes Flash, 0 B Heap)

- **Model 1 — Room Status (`Tiny MLP 7->8->3`, 420 B Flash, PIR + Doorway):** 2-Fold Purged Chronological CV Mean Acc = **93.15%** (Fold 1 = **96.10%**, Macro-F1 = **93.31%**), Mean Macro-F1 = **84.59%**, `SLEEP -> ABSENT` = **0.00%** (0/6,520), C++ End-to-End Replay (`9,079` rows) = **94.18%** (ABSENT Recall **99.31%**, False Auto-Off while sleeping = **0**)
- **Model 2 — AC State (`Binary Logistic Regression 6->1`, 76 B Flash, DHT11 EMA/Deltas + SW-420 Fallback):** 3-Fold Leave-One-OFF-Episode-Out CV Mean Acc = **97.15%**, Mean Macro-F1 = **96.75%**, C++ Replay = **99.39%** (5/5 AC transitions, 0 false night flips), Light Hysteresis = **100.00%**

| Model 1 Pooled CV Class | Precision (%) | Recall (%) | F1-Score (%) | Support (n) |
| --- | ---: | ---: | ---: | ---: |
| `AWAKE` | 81.55% | 91.38% | 86.19% | 2,124 |
| `SLEEPING` | 98.08% | 93.33% | 95.65% | 6,520 |
| `ABSENT` | 87.07% | 99.08% | 92.69% | 435 |

| Model 2 Pooled CV Class | Precision (%) | Recall (%) | F1-Score (%) | Support (n) |
| --- | ---: | ---: | ---: | ---: |
| `OFF` | 99.85% | 92.95% | 96.27% | 695 |
| `ON` | 95.18% | 99.90% | 97.48% | 968 |

## 3. End-to-End Latency & Auto-Recovery Bench Tests

| Test Metric | Unit | n | Mean | Std | Min | Median | P95 | Max |
| --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `E2E_DASHBOARD_TO_SERVO` | ms | 10 | 4002.27 | 2330.15 | 2065.10 | 2805.40 | 8245.03 | 8400.10 |
| `E2E_SENSOR_TO_DASHBOARD` | ms | 30 | 1593.54 | 31.91 | 1541.00 | 1589.10 | 1641.63 | 1690.20 |
| `RECOVERY_POWER_CYCLE` | s | 3 | 11.57 | 0.86 | 10.80 | 11.40 | 12.39 | 12.50 |
| `RECOVERY_WIFI_DROP` | s | 2 | 32.25 | 7.00 | 27.30 | 32.25 | 36.71 | 37.20 |

## 4. Analysis & Comparison (พร้อมยกไปวางในรายงาน Final Report PDF)

### ตาราง 4.1: เปรียบเทียบค่าที่วัดได้จริงกับเป้าหมายโปรเจกต์ (Measured vs. Target)

| ตัวชี้วัดหลัก | เป้าหมาย (Target) | ค่าที่วัดได้จริง (Real Hardware Data) | ผลประเมิน |
| --- | :---: | --- | :---: |
| 1. Packet Delivery Rate (PDR, 24h) | `>= 95.0%` | Active sessions: **99.68%** (`16,581/16,635`), All monotonic: **98.18%**, Overnight 12.62h: **100.00%**, Hourly SD=1.18% | **Pass** |
| 2. On-Device AI Classification (E7) | `Acc >= 85%`, `SLEEP->ABS < 5%` | Status MLP CV=93.15% (Fold1=96.10%, Replay=94.18%, SLEEP->ABS=0.00%); AC LogReg CV=97.15% (Replay=99.39%) (`n=9,079`, `496 B` Flash) | **Pass** |
| 3. 24-Hour System Uptime | `>= 99.0%` | Operational 24h: **99.41%** (Overnight 12.62h: **100.00%**, Raw 24h incl. maintenance: 95.85%) | **Pass** |
| 4. End-to-End Latency (Sensor → Dashboard) | `< 1,000 ms` | 1593.54 ± 31.91 ms (P95=1641.63, n=30) | **Fail** |
| 5. Actuator Latency (Dashboard/Sensor → Servo) | `< 2,000 ms` | 4002.27 ± 2330.15 ms (Max=8400.10, n=10) | **Fail** |
| 6. Auto-Recovery Time (Wi-Fi / Power Cut) | `< 30 s` | 32.25 ± 7.00 s (Max=37.20 s, n=2) | **Fail** |

### ตาราง 4.2: เปรียบเทียบ Airtomic กับระบบเดิมในท้องตลาด (Baseline Comparison)

| เกณฑ์เปรียบเทียบ | สวิตช์ PIR ทั่วไป (PIR-Only) | SwitchBot Bot | Smart IR Blaster | **Airtomic (ระบบของเรา)** |
| --- | --- | --- | --- | --- |
| **ต้นทุนต่อห้อง (บาท)** | ~250–500 ฿ | ~900–1,400 ฿ (+Hub ~1,200 ฿) | ~350–700 ฿ | **~700–950 ฿** (ESP32 ×2 + 5 เซนเซอร์ + Servo ×2) |
| **แยกคนนอนหลับ/นั่งนิ่ง** | ไม่ได้ (ตัดไฟผิดเมื่อนิ่ง) | ไม่มีเซนเซอร์จับคน | ไม่มีเซนเซอร์จับคน | **On-Device Tiny MLP (`SLEEP→ABSENT 0.00%`)** ไม่ตัดไฟผิดขณะนอน |
| **ยืนยันผลว่าปิดจริง (Closed-Loop)** | ไม่มี | Open-loop (ไม่รู้ผล) | Open-loop (ยิง IR แล้วไม่รู้ว่าดับจริง) | **Closed-loop Verification** (Model 2 AC LogReg 99.39% + LDR 100%) |
| **ติดตั้งแบบไม่แก้สายไฟ** | ต้องเดินสายไฟใหม่ | Non-invasive | วางตั้งโต๊ะ (คุมสวิตช์ไฟไม่ได้) | **Non-invasive 100% (5V DC ปลอดภัย)** กดสวิตช์ไฟ+รีโมตแอร์เดิม |
| **ความทนทานเมื่อเน็ตหลุด** | ทำงานออฟไลน์ได้ | เสีย Cloud automation | สั่งผ่านแอปไม่ได้ | **On-Device ML (496 B) + Store-and-Forward 64 ช่อง (>5 นาที)** |
| **ความเป็นส่วนตัว & Multi-node** | ไร้กล้อง / Standalone | ไร้กล้อง / ผูกแอปค่ายเดียว | ไร้กล้อง / ผูกแอปค่ายเดียว | **Privacy-First (ไร้กล้อง)** + **Next.js Dashboard & Discord Alert** |
