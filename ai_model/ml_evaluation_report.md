# Airtomic On-Device ML Evaluation Report

- **Generated:** `2026-12-06 14:15:31`
- **Dataset:** `05122026-06122026-1033-clean.csv` (9,079 rows, 12.62 hours)
- **Status Class Distribution:** AWAKE: 2,124, SLEEPING: 6,520, ABSENT: 435
- **Exported C++ Header:** `ai_model/cpp/AirtomicMLModel.h`
- **Total Model Footprint:** `133` float32 parameters (`532` bytes Flash, 0 bytes heap)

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

- **Selected Model:** Binary Logistic Regression (`9 -> 1`, Sigmoid, `StandardScaler`, `class_weight='balanced'`)
- **Features (DHT11 Temp + Humidity + Causal Deltas):** `temp_c, hum_pct, temp_d15s, temp_d30s, temp_d60s, temp_d120s, hum_d30s, hum_d60s, temp_ema30s`
- **Class Distribution:** OFF: 695, ON: 8,384
- **Parameters:** `28` floats (`112` bytes)

### Leave-One-OFF-Episode-Out Holdout Comparison

| Model | Mean Acc | Mean Macro-F1 | Fold Breakdown |
| :--- | :---: | :---: | :--- |
| Logistic Regression [SELECTED] | 97.84% | 97.30% | F1: 98.0% (OFF 97.0%) / F2: 95.9% (OFF 87.3%) / F3: 99.6% (OFF 99.7%) |
| Tiny MLP (12,6) | 96.69% | 96.01% | F1: 98.6% (OFF 97.0%) / F2: 94.8% (OFF 83.1%) / F3: 96.7% (OFF 94.1%) |
| Random Forest (15, d=5) | 97.06% | 96.45% | F1: 98.7% (OFF 97.0%) / F2: 95.2% (OFF 85.9%) / F3: 97.2% (OFF 95.1%) |
| Decision Tree (d=5) | 96.72% | 96.22% | F1: 98.7% (OFF 97.0%) / F2: 95.9% (OFF 88.7%) / F3: 95.5% (OFF 92.1%) |

### Selected Model 2 Detailed Classification Reports & Confusion Matrices

#### AC Episode Fold 1 (Holdout rows 349..1051)
```text
precision    recall  f1-score   support

         OFF     0.9701    0.9701    0.9701       234
          ON     0.9850    0.9850    0.9850       468

    accuracy                         0.9801       702
   macro avg     0.9776    0.9776    0.9776       702
weighted avg     0.9801    0.9801    0.9801       702

Confusion Matrix (rows=True [OFF, ON], cols=Pred):
[[227   7]
 [  7 461]]
```

#### AC Episode Fold 2 (Holdout rows 7920..8191)
```text
precision    recall  f1-score   support

         OFF     0.9688    0.8732    0.9185        71
          ON     0.9565    0.9900    0.9730       200

    accuracy                         0.9594       271
   macro avg     0.9626    0.9316    0.9457       271
weighted avg     0.9597    0.9594    0.9587       271

Confusion Matrix (rows=True [OFF, ON], cols=Pred):
[[ 62   9]
 [  2 198]]
```

#### AC Episode Fold 3 (Holdout rows 8389..9079)
```text
precision    recall  f1-score   support

         OFF     0.9949    0.9974    0.9962       390
          ON     0.9967    0.9933    0.9950       300

    accuracy                         0.9957       690
   macro avg     0.9958    0.9954    0.9956       690
weighted avg     0.9957    0.9957    0.9957       690

Confusion Matrix (rows=True [OFF, ON], cols=Pred):
[[389   1]
 [  2 298]]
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
  [PASS] AC     | Boot with AC ON (15C, 82%RH)           -> ON       (p_on=0.998) expected=ON
  [PASS] AC     | Boot with AC OFF (29C, 45%RH)          -> OFF      (p_on=0.001) expected=OFF
  [PASS] AC     | Night compressor cycle (21C, 90%RH)    -> ON       (p_on=1.000) expected=ON
  [PASS] AC     | AC turned OFF 60s ago (warming +3.5C)  -> OFF      (p_on=0.001) expected=OFF
  [PASS] AC     | AC turned ON 60s ago (cooling -3.5C)   -> ON       (p_on=1.000) expected=ON
  AC Sanity Summary    : 5/5 passed
```
