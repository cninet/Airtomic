# Airtomic On-Device ML Evaluation Report

- **Generated:** `2026-12-06 18:30:56`
- **Dataset:** `05122026-06122026-1033-clean.csv` (9,079 rows, 12.62 hours)
- **Status Class Distribution:** AWAKE: 2,124, SLEEPING: 6,520, ABSENT: 435
- **Exported C++ Header:** `ai_model/cpp/AirtomicMLModel.h`
- **Total Model Footprint:** `124` float32 parameters (`496` bytes Flash, 0 bytes heap)

---

## 1. Model 1 — Room Status (`AWAKE` / `SLEEPING` / `ABSENT`)

- **Selected Model:** Tiny MLP Neural Network (`7 -> 8 -> 3`, ReLU + Softmax, `StandardScaler`, L2 `alpha=1.0`, balanced sample weights)
- **Features (PIR + Doorway ONLY — independent of AC & Light):** `pir, log_idle_ratio, pir_rate_short, pir_rate_mid, pir_rate_long, unconfirmed_exit, door_delta_norm`
- **Parameters:** `105` floats (`420` bytes)

### Episode / Time-Based Cross-Validation Comparison (No Random Split Leakage)

| Model | Mean Acc | Mean Macro-F1 | Fold Breakdown | `SLEEP -> ABSENT` |
| :--- | :---: | :---: | :--- | :---: |
| Tiny MLP (8) [SELECTED] | 93.53% | 85.08% | F1: 95.8% (ABS 100.0%) / F2: 91.2% (ABS 73.3%) | 0.00% |
| Logistic Regression | 93.82% | 83.26% | F1: 96.4% (ABS 100.0%) / F2: 91.3% (ABS 46.7%) | 0.00% |
| Random Forest (15, d=5) | 90.85% | 68.72% | F1: 90.6% (ABS 14.0%) / F2: 91.1% (ABS 13.3%) | 0.00% |
| Decision Tree (d=5) | 91.38% | 65.15% | F1: 90.9% (ABS 13.7%) / F2: 91.8% (ABS 6.7%) | 0.00% |

### Selected Model 1 Detailed Classification Reports & Confusion Matrices

#### Fold 1 (Train Early+MidAbsent -> Test Late+31mAbsent)
```text
precision    recall  f1-score   support

       AWAKE     0.8501    0.8767    0.8632       673
    SLEEPING     0.9888    0.9698    0.9792      3447
      ABSENT     0.8939    1.0000    0.9440       379

    accuracy                         0.9584      4499
   macro avg     0.9109    0.9488    0.9288      4499
weighted avg     0.9600    0.9584    0.9589      4499

Confusion Matrix (rows=True [AWAKE, SLEEPING, ABSENT], cols=Pred):
[[ 590   38   45]
 [ 104 3343    0]
 [   0    0  379]]
```

#### Fold 2 (Train 2ndHalf -> Test 1stHalf)
```text
precision    recall  f1-score   support

       AWAKE     0.8223    0.9249    0.8706      1451
    SLEEPING     0.9680    0.9069    0.9365      3073
      ABSENT     0.3929    0.7333    0.5116        15

    accuracy                         0.9121      4539
   macro avg     0.7277    0.8550    0.7729      4539
weighted avg     0.9196    0.9121    0.9140      4539

Confusion Matrix (rows=True [AWAKE, SLEEPING, ABSENT], cols=Pred):
[[1342   92   17]
 [ 286 2787    0]
 [   4    0   11]]
```

---

## 2. Model 2 — AC State (`OFF` / `ON`)

- **Selected Model:** Binary Logistic Regression (`6 -> 1`, Sigmoid, `StandardScaler`, L2 `C=0.2`, capped class weights `<= 3x`)
- **Features (DHT11 Temp EMA + Causal Temp/Humidity Deltas — ambient-RH invariant):** `temp_ema30s, temp_ema_d15s, temp_ema_d30s, temp_ema_d60s, temp_ema_d120s, hum_ema_d120s`
- **Class Distribution:** OFF: 695, ON: 8,384
- **Parameters:** `19` floats (`76` bytes)

### Leave-One-OFF-Episode-Out Holdout Comparison

| Model | Mean Acc | Mean Macro-F1 | Fold Breakdown |
| :--- | :---: | :---: | :--- |
| Logistic Regression [SELECTED] | 97.15% | 96.75% | F1: 97.0% (OFF 91.5%) / F2: 97.8% (OFF 91.5%) / F3: 96.7% (OFF 94.1%) |
| Tiny MLP (12,6) | 96.37% | 95.54% | F1: 98.7% (OFF 96.6%) / F2: 93.7% (OFF 80.3%) / F3: 96.7% (OFF 94.1%) |
| Random Forest (15, d=5) | 92.49% | 91.66% | F1: 97.3% (OFF 92.7%) / F2: 94.1% (OFF 81.7%) / F3: 86.1% (OFF 75.4%) |
| Decision Tree (d=5) | 91.52% | 90.36% | F1: 97.3% (OFF 92.3%) / F2: 92.6% (OFF 73.2%) / F3: 84.6% (OFF 72.8%) |

### Selected Model 2 Detailed Classification Reports & Confusion Matrices

#### AC Episode Fold 1 (Holdout rows 349..1051)
```text
precision    recall  f1-score   support

         OFF     0.9953    0.9145    0.9532       234
          ON     0.9589    0.9979    0.9780       468

    accuracy                         0.9701       702
   macro avg     0.9771    0.9562    0.9656       702
weighted avg     0.9711    0.9701    0.9698       702

Confusion Matrix (rows=True [OFF, ON], cols=Pred):
[[214  20]
 [  1 467]]
```

#### AC Episode Fold 2 (Holdout rows 7920..8191)
```text
precision    recall  f1-score   support

         OFF     1.0000    0.9155    0.9559        71
          ON     0.9709    1.0000    0.9852       200

    accuracy                         0.9779       271
   macro avg     0.9854    0.9577    0.9706       271
weighted avg     0.9785    0.9779    0.9775       271

Confusion Matrix (rows=True [OFF, ON], cols=Pred):
[[ 65   6]
 [  0 200]]
```

#### AC Episode Fold 3 (Holdout rows 8389..9079)
```text
precision    recall  f1-score   support

         OFF     1.0000    0.9410    0.9696       390
          ON     0.9288    1.0000    0.9631       300

    accuracy                         0.9667       690
   macro avg     0.9644    0.9705    0.9663       690
weighted avg     0.9690    0.9667    0.9668       690

Confusion Matrix (rows=True [OFF, ON], cols=Pred):
[[367  23]
 [  0 300]]
```

---

## 3. Extrapolation Sanity Checks
```text

=== Deployment Extrapolation Sanity Checks (Full Trained Models) ===
  [PASS] Status | Moving inside (PIR=1)                  -> AWAKE    (p=[AWK:1.00, SLP:0.00, ABS:0.00]) expected=AWAKE
  [PASS] Status | Brief 20s stillness inside             -> AWAKE    (p=[AWK:0.96, SLP:0.03, ABS:0.00]) expected=AWAKE
  [PASS] Status | Sitting still 5 min (no door exit)     -> SLEEPING (p=[AWK:0.06, SLP:0.94, ABS:0.00]) expected=SLEEPING
  [PASS] Status | Sleeping 8 hours / booted inside       -> SLEEPING (p=[AWK:0.01, SLP:0.98, ABS:0.00]) expected=SLEEPING
  [PASS] Status | Exited door 3 min ago (unconfirmed)    -> ABSENT   (p=[AWK:0.05, SLP:0.01, ABS:0.94]) expected=ABSENT
  [PASS] Status | Exited door 8 hours ago (unconfirmed)  -> ABSENT   (p=[AWK:0.00, SLP:0.00, ABS:1.00]) expected=ABSENT
  Status Sanity Summary: 6/6 passed
  [PASS] AC     | Physical weight signs                  -> temp_ema30s=-2.82, temp_ema_d15s=-0.74, temp_ema_d30s=-0.29, temp_ema_d60s=-0.68, temp_ema_d120s=-0.49, hum_ema_d120s=+0.85
  [PASS] AC     | Boot with AC ON (15C, 82%RH)           -> ON       (p_on=0.999) expected=ON
  [PASS] AC     | Boot with AC OFF dry (29C, 45%RH)      -> OFF      (p_on=0.064) expected=OFF
  [PASS] AC     | Night compressor cycle (21C, +2%RH/2m) -> ON       (p_on=0.879) expected=ON
  [PASS] AC     | AC turned OFF 60s ago (+3.5C, -5%RH)   -> OFF      (p_on=0.005) expected=OFF
  [PASS] AC     | AC turned ON 60s ago (-3.5C, +8%RH)    -> ON       (p_on=1.000) expected=ON
  [PASS] AC     | BKK humid AC OFF (30C, 65%RH)          -> OFF      (p_on=0.033) expected=OFF
  [PASS] AC     | Rainy BKK AC OFF (28C, 75%RH)          -> OFF      (p_on=0.124) expected=OFF
  [PASS] AC     | Humid night AC OFF (27C, 80%RH)        -> OFF      (p_on=0.224) expected=OFF
  [PASS] AC     | Hot humid AC OFF (33C, 70%RH)          -> OFF      (p_on=0.004) expected=OFF
  [PASS] AC     | Dry room AC ON (20C, 55%RH)            -> ON       (p_on=0.977) expected=ON
  [PASS] AC     | Demo room AC ON (22C, 50%RH)           -> ON       (p_on=0.912) expected=ON
  [PASS] AC     | Cold dry AC ON (18C, 60%RH)            -> ON       (p_on=0.995) expected=ON
  AC Sanity Summary    : 13/13 passed
```
