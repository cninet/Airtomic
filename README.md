# Airtomic — Smart Privacy-First Room Energy Saver (ESP32 + On-Device ML)

> **Embedded System (CEDT) Final Project 2026 — Group `IamAtomic`**  
> Intelligent, non-invasive dormitory/bedroom energy-saving system that prevents forgotten lights and air conditioners using **Multi-Sensor Fusion**, **ESP-NOW Reliable Messaging**, **On-Device Machine Learning (496 B Flash)**, and **Closed-Loop Servo Actuation**.

---

## Key Highlights

- **Privacy-First (No Camera):** Classifies room state (`AWAKE` / `SLEEPING` / `ABSENT`) purely from environmental & motion sensors — zero optical recording in private bedrooms.
- **Safety-First & Non-Invasive (5V DC Only):** Dual SG90/MG90S servos physically press existing wall switches and AC remotes without touching 220V mains wiring, protected by a 1.5 s anti-stall PWM cutoff timeout and physical/Serial Manual Emergency Stop (`BOOT` GPIO 0 / `STOP`).
- **Solves False Shutoff While Sleeping:** On-device Tiny MLP (`7 → 8 → 3`) distinguishes still/sleeping occupants from genuine room exits (`0.00%` `SLEEP → ABSENT` false triggers across 6,520 real overnight samples).
- **Closed-Loop Verification:** On-device AC Logistic Regression (`6 → 1`, DHT11 thermal/humidity dynamics + SW-420 fallback) and LDR hysteresis verify appliances actually turned off after servo actuation.

---

## System Architecture & Real Hardware

```text
┌────────────────────────────────────┐    ESP-NOW (26 B)     ┌───────────────────────────────────────────────┐
│   Sensor Node — SN01 (ESP32 #1)    │ ─── ACK / Retry 3x ──▶│          Gateway — GW01 (ESP32 #2)            │
│  • DHT11 (Temp/Hum, GPIO 4)        │                       │  • LDR (Light ADC1, GPIO 34)                  │
│  • SW-420 (AC Vibration, GPIO 27)  │                       │  • HC-SR501 PIR (Deferred ISR, GPIO 32)       │
│  (+ SN02/SN03 Scalability Nodes)   │                       │  • HC-SR04 (Doorway Distance, GPIO 27/33)     │
└────────────────────────────────────┘                       │  • Dual On-Device ML (496 B Flash, 0 B Heap)  │
                                                             │  • Servo ×2 (AC GPIO 26, Light GPIO 25)       │
                                                             │  • Manual E-Stop (BOOT GPIO 0 / Serial STOP)  │
                                                             └───────────────┬──────────────────┬────────────┘
                                                                             │ HTTPS TLS (CA)   │ HTTPS TLS (CA)
                                                                             ▼                  ▼
                                                             ┌─────────────────────────┐  ┌──────────────────┐
                                                             │ Firebase RTDB + Auth    │  │ Discord Webhook  │
                                                             │ (/nodes, /history, /cmd)│  │ (Alerts & Stats) │
                                                             └────────────┬────────────┘  └──────────────────┘
                                                                          │ Real-time WebSocket
                                                                          ▼
                                                             ┌─────────────────────────┐
                                                             │ Next.js Web Dashboard   │
                                                             │ Multi-node / Remote OFF │
                                                             └─────────────────────────┘
```

### Hardware Configuration (Actual Implementation — 5 Sensor Types + 2 Actuators)

| Board | Component | Interface / GPIO | Role in System |
| --- | --- | :---: | --- |
| **Sensor Node (`SN01`)** | ESP32 DevKit V1 | ESP-NOW Unicast | Reads AC-side sensors and transmits `NodeMsg` (26 B) every 5 s |
| **Sensor Node (`SN01`)** | **DHT11** | GPIO 4 | Sensor #1: AC outlet temperature & humidity (drives AC ML model) |
| **Sensor Node (`SN01`)** | **SW-420** | GPIO 27 (ISR `CHANGE`) | Sensor #2: AC vibration sensor (fallback AC detector if DHT11 disconnects) |
| **Gateway (`GW01`)** | ESP32 DevKit V1 | Wi-Fi + ESP-NOW | Runs FreeRTOS tasks, On-Device ML, Servo control, Firebase & Discord |
| **Gateway (`GW01`)** | **LDR Module** | GPIO 34 (ADC1 12-bit) | Sensor #3: Room ambient brightness (`light_raw`) for light state & verification |
| **Gateway (`GW01`)** | **HC-SR501 (PIR)** | GPIO 32 (ISR `CHANGE`) | Sensor #4: Room occupancy motion via hardware interrupt + deferred task |
| **Gateway (`GW01`)** | **HC-SR04** | TRIG 27 / ECHO 33 | Sensor #5: Doorway distance (median-of-3) for exit/entry & door-ajar detection |
| **Gateway (`GW01`)** | **Servo ×2 (SG90/MG90S)** | AC GPIO 26 / Light GPIO 25 | Actuators: Non-invasive push-and-return button pressers with anti-stall timeout |

---

## Embedded Engineering Depth (5 Selected Items: E1, E2, E4, E5, E7)

| Code | Topic | Implementation Highlights | Key Files |
| :---: | --- | --- | --- |
| **E1** | **RTOS Multitasking** | 5 FreeRTOS tasks with reasoned priorities (`servoTask` Prio 4 > `aiControlTask` Prio 3 & `pirEventTask` Prio 3 > `uploadTask` Prio 2 > `discordTask`/`loopTask` Prio 1), 5 Queues, Task Notifications & spinlocks | `airtomic/src/gateway/main.cpp`, `servo_actuator.cpp`, `local_sensors.cpp` |
| **E2** | **Interrupt-Driven I/O** | Top-half `IRAM_ATTR onPirEdgeIsr()` wakes bottom-half `pirEventTask` via `vTaskNotifyGiveFromISR` (0% CPU idle, no busy polling) + `SW-420` `IRAM_ATTR` ISR on Sensor Node | `airtomic/src/gateway/local_sensors.cpp`, `airtomic/src/main.cpp` |
| **E4** | **Reliable Communication** | Unicast ESP-NOW with `AckMsg` (200 ms timeout), up to 3 retries + 1–13 channel sweep, Gateway duplicate suppression (`kDuplicateWindowMs`), **64-slot (>5 min) Store-and-Forward `cloudQueue`**, and idempotent `If-Match: null_etag` Firebase writes | `airtomic/include/messages.h`, `airtomic/src/main.cpp`, `airtomic/src/gateway/main.cpp`, `firebase_cloud.cpp` |
| **E5** | **Security** | HTTPS TLS with `GOOGLE_ROOT_CAS` CA pinning (no `setInsecure()`), Firebase Auth ID tokens, strict RBAC RTDB Rules (`operators/<uid>`, append-only `history`, `cmd="OFF"` only), all secrets git-ignored | `airtomic/src/gateway/firebase_cloud.cpp`, `discord_notify.cpp`, `firebase/database.rules.json`, `firebase/test_rules.sh` |
| **E7** | **On-Device AI** *(switched from E6 OTA)* | Dual ML models trained on 9,079 real room samples running natively on ESP32 (`496 B` Flash, `0 B` heap): **Tiny MLP `7→8→3`** (CV Acc `93.15%`, Fold 1 `96.10%`, `SLEEP→ABSENT 0.00%`, C++ Replay `94.18%`) + **AC LogReg `6→1`** (CV Acc `97.15%`, C++ Replay `99.39%`) | `ai_model/train_and_export.py`, `ai_model/cpp/AirtomicMLModel.h`, `AirtomicRuleAI.cpp`, `ai_model/ml_evaluation_report.md` |

---

## Repository Structure

```text
Airtomic/
├── airtomic/                  # PlatformIO ESP32 firmware (env:sensor_node, env:gateway, env:gateway_sensor_test)
│   ├── include/               # messages.h (binary contract), node_config.h, gateway_secrets.example.h
│   └── src/                   # Sensor Node (main.cpp) & Gateway (gateway/*.cpp)
├── ai_model/                  # On-Device ML training, evaluation & C++ export
│   ├── train_and_export.py    # Trains Model 1 (Tiny MLP) & Model 2 (AC LogReg) -> AirtomicMLModel.h
│   ├── ml_evaluation_report.md# Episode/Chronological CV benchmarks & confusion matrices
│   └── cpp/                   # AirtomicMLModel.h (496 B), AirtomicRuleAI.{h,cpp}, 24 PC unit tests
├── airtomic-dashboard/        # Next.js + TypeScript real-time web dashboard (Firebase Auth + RTDB)
├── firebase/                  # database.rules.json (strict RBAC) & test_rules.sh (15 automated checks)
└── tests/                     # QA suite, scalability simulators, real field-test data & analysis scripts
    ├── TEST_PLAN.md           # Full verification matrix (Normal / Edge / Failure)
    ├── REPORT_TEST_SUMMARY.md # Concise 1–1.5 page summary table for Final Report PDF
    ├── SELF_ASSESSMENT_EVIDENCE.md # Rubric evidence map with exact file paths & line numbers
    ├── sim_nodes/             # ESP32 ESP-NOW simulator (SN02/SN03) & Firebase direct simulator
    └── metrics/               # Serial collector, Firebase exporter, AI dataset builder, analyzer & 300 DPI plots
```

---

## Quick Build & Run Guide

### 1. ESP32 Firmware (`airtomic/` — PlatformIO)
```bash
# Copy secret template and fill in your Wi-Fi, Firebase, and Discord credentials (git-ignored)
cp airtomic/include/gateway_secrets.example.h airtomic/include/gateway_secrets.h

# Build & flash Gateway (GW01)
pio run -d airtomic -e gateway -t upload

# Set Gateway STA MAC in airtomic/include/node_config.h, then build & flash Sensor Node (SN01)
pio run -d airtomic -e sensor_node -t upload
```

### 2. On-Device ML Training & C++ Unit Tests (`ai_model/`)
```bash
# Re-train both models on labeled CSV and regenerate ai_model/cpp/AirtomicMLModel.h
python3 ai_model/train_and_export.py --input "tests/metrics/data/real/05122026-06122026-1033-clean - 05122026-06122026-1033.csv"

# Compile & run all 24 C++ unit & Python-parity tests on PC
g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iai_model/cpp ai_model/cpp/AirtomicRuleAI.cpp ai_model/cpp/test_rule_ai.cpp -o /tmp/test_rule_ai
/tmp/test_rule_ai
```

### 3. Next.js Real-Time Dashboard (`airtomic-dashboard/`)
```bash
cd airtomic-dashboard
npm install
npm run dev   # Open http://localhost:3000 and sign in with an authorized operator account
```

### 4. Real-Data Evaluation & Firebase Security Verification (`tests/` & `firebase/`)
```bash
# Generate 300 DPI real field-test plots & summary tables in tests/metrics/output_real/
python3 tests/metrics/analyze_metrics.py

# Verify all 15 Firebase Realtime Database security rules (E5)
FB_PASSWORD='<gateway-password>' bash firebase/test_rules.sh
```

---

## Team Members & Roles (`IamAtomic`)

| Name | Student ID | Role |
| --- | :---: | --- |
| **Setthawut Jitsom** | `6833276321` | System Architect & Integration / On-Device ML |
| **Pattadon Plubladpho** | `6833194521` | Embedded Developer (Sensor Node) |
| **Varanjit Virasakdi** | `6833243621` | Embedded Developer (Gateway, FreeRTOS, Cloud & Security) |
| **Lattapol Premprasopchok** | `6833237921` | UI/UX & Web Dashboard Developer |
| **Chotiwat Tangsathaphorn** | `6833053721` | Project Manager & Test Lead |

---

## AI Tools Declaration (Section 4.6)

In accordance with course academic integrity policy, AI coding assistants (such as ChatGPT, Claude, and Google Antigravity) were used by team members to assist with boilerplate code review, ML feature-engineering validation, test script scaffolding, and documentation formatting. All firmware, on-device ML pipelines, dashboard logic, security rules, and hardware evaluations were reviewed, tested on physical ESP32 hardware, and verified by the respective team members.
