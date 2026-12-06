#!/usr/bin/env python3
"""
Airtomic On-Device ML Trainer & Pure C++ Exporter (`ai_model/train_and_export.py`)
==================================================================================
Trains two lightweight, zero-dependency On-Device ML models for ESP32 Gateway
(passing CEDT Embedded System M4 + E7 On-Device AI) and exports them as a single
header-only C++11/17 inference module (`ai_model/cpp/AirtomicMLModel.h`):

  1. Model 1 — Room Status Classifier (`AWAKE`, `SLEEPING`, `ABSENT`):
     - Architecture: Tiny MLP Neural Network (7 -> 8 -> 3, ReLU + Softmax)
       with StandardScaler normalization, L2 regularization (alpha=1.0), and
       class-balanced sample weights.
     - Features: PIR + Doorway (HC-SR04) temporal features ONLY (independent of
       AC and Light so all Status x AC x Light combinations work automatically).

  2. Model 2 — AC State Classifier (`OFF`, `ON`):
     - Architecture: Binary Logistic Regression (6 -> 1, Sigmoid) with
       StandardScaler normalization, L2 regularization (C=0.2), and capped
       class weights (<= 3x) to preserve physical temperature boundaries.
     - Features: DHT11 smoothed temperature EMA (30s), causal EMA temperature
       deltas (15s / 30s / 60s / 120s), and 120s EMA humidity delta —
       invariant to ambient room baseline RH (prevents false AC=ON on humid
       Bangkok days or false AC=OFF in dry demo rooms).

Evaluation uses strictly time-/episode-based holdout splits (NO random row
shuffling) to prevent temporal data leakage, and benchmarks Logistic Regression,
Tiny MLP, Random Forest, and Decision Tree side-by-side.

Usage:
  python ai_model/train_and_export.py --input "C:\\CEDT\\Y2T1\\EM SYS\\Project\\05122026-06122026-1033-clean.csv"
"""

from __future__ import annotations

import argparse
import math
import sys
import warnings
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np
import pandas as pd
from sklearn.ensemble import RandomForestClassifier
from sklearn.linear_model import LogisticRegression
from sklearn.metrics import (
    accuracy_score,
    classification_report,
    confusion_matrix,
    f1_score,
)
from sklearn.neural_network import MLPClassifier
from sklearn.pipeline import Pipeline
from sklearn.preprocessing import StandardScaler
from sklearn.tree import DecisionTreeClassifier
from sklearn.utils.class_weight import compute_sample_weight

warnings.filterwarnings("ignore", category=UserWarning)

# =============================================================================
# Shared Feature-Extraction Constants (exported verbatim into AirtomicMLModel.h)
# =============================================================================
DOOR_TRIGGER_DELTA_CM = 30.0   # > 24.2cm night echo noise, well below >=40cm crossings
DOOR_NOISE_MARGIN_CM = 8.0     # EMA baseline tracking deadband
DOOR_EXIT_GRACE_SEC = 15.0     # Post-door grace window for trailing PIR hold
DOOR_AJAR_TIMEOUT_SEC = 120.0  # Door held open timeout
STILL_TRANSITION_SEC = 180.0   # Reference stillness scale (scales with demoFast in C++)
IDLE_RATIO_CAP = 4.0           # Cap sec_since_pir / STILL_TRANSITION_SEC (12 min+)
DOOR_DELTA_CAP_CM = 80.0

PIR_WIN_SHORT = 6   # ~30s at 5s period
PIR_WIN_MID = 24    # ~2 min
PIR_WIN_LONG = 60   # ~5 min

AC_LAG_15S = 3      # ~15s at 5s period
AC_LAG_30S = 6      # ~30s
AC_LAG_60S = 12     # ~60s
AC_LAG_120S = 24    # ~120s
AC_TEMP_EMA_ALPHA = 2.0 / 7.0  # span=6 causal EMA (exact match to C++ 1-liner)
SENSOR_GAP_RESET_SEC = 30.0    # Reset sample-indexed ring buffers/EMA on >30s packet gaps
AC_LOGREG_C = 0.2              # Stronger L2 regularization prevents collinear sign-flips
AC_MAX_CLASS_WEIGHT = 3.0      # Cap minority class weight so steady-state T50 stays ~25C

STATUS_LABELS = ["AWAKE", "SLEEPING", "ABSENT"]
STATUS_LABEL_TO_ID = {
    "AWAKE": 0,
    "SLEEP": 1,
    "SLEEPING": 1,
    "ABSENT": 2,
}

STATUS_FEATURE_NAMES = [
    "pir",
    "log_idle_ratio",
    "pir_rate_short",
    "pir_rate_mid",
    "pir_rate_long",
    "unconfirmed_exit",
    "door_delta_norm",
]

AC_FEATURE_NAMES = [
    "temp_ema30s",
    "temp_ema_d15s",
    "temp_ema_d30s",
    "temp_ema_d60s",
    "temp_ema_d120s",
    "hum_ema_d120s",
]


@dataclass
class EvalResult:
    model_name: str
    accuracy: float
    macro_f1: float
    cm: np.ndarray
    report_text: str
    extra: Dict[str, float]


# =============================================================================
# 1. Data Loading & Schema Normalization
# =============================================================================
def load_dataset(csv_path: Path) -> pd.DataFrame:
    """Loads either the cleaned room CSV or prepare_ai_dataset.py CSV format."""
    if not csv_path.exists():
        raise FileNotFoundError(f"Dataset CSV not found: {csv_path}")

    df = pd.read_csv(csv_path)
    # Drop completely empty unnamed columns (e.g. blank separator column in Excel export)
    empty_unnamed = [c for c in df.columns if c.startswith("Unnamed:") and df[c].isna().all()]
    if empty_unnamed:
        df = df.drop(columns=empty_unnamed)

    # Normalize column names across both schemas
    rename_map = {
        "ts_ms": "timestamp_ms",
        "seq": "packet_seq",
        "temp": "temperature_c",
        "hum": "humidity_pct",
        "pir": "pir_motion",
        "dist": "door_distance_cm",
        "vib": "ac_vibration",
        "light_raw": "ldr_brightness",
        "label": "Real_Status",
        "ac": "Real_AC",
        "light": "Real_Light",
    }
    for old_col, new_col in rename_map.items():
        if old_col in df.columns and new_col not in df.columns:
            df = df.rename(columns={old_col: new_col})

    required = ["timestamp_ms", "pir_motion", "door_distance_cm", "Real_Status"]
    missing = [c for c in required if c not in df.columns]
    if missing:
        raise ValueError(f"Missing required columns in {csv_path}: {missing}")

    # Sort chronologically & drop invalid rows
    df["timestamp_ms"] = pd.to_numeric(df["timestamp_ms"], errors="coerce")
    df = df.dropna(subset=["timestamp_ms", "Real_Status"]).copy()
    df["timestamp_ms"] = df["timestamp_ms"].astype(np.int64)
    sort_cols = ["timestamp_ms", "packet_seq"] if "packet_seq" in df.columns else ["timestamp_ms"]
    df = df.sort_values(sort_cols).reset_index(drop=True)

    # Clean labels
    df["status_clean"] = df["Real_Status"].astype(str).str.strip().str.upper()
    df["status_id"] = df["status_clean"].map(STATUS_LABEL_TO_ID)
    if df["status_id"].isna().any():
        bad = df.loc[df["status_id"].isna(), "status_clean"].unique().tolist()
        raise ValueError(f"Unrecognized Real_Status values: {bad}")
    df["status_id"] = df["status_id"].astype(int)

    if "Real_AC" in df.columns:
        ac_clean = df["Real_AC"].astype(str).str.strip().str.upper()
        df["ac_id"] = ac_clean.map({"OFF": 0, "0": 0, "FALSE": 0, "ON": 1, "1": 1, "TRUE": 1})
    else:
        df["ac_id"] = np.nan

    for col in ("temperature_c", "humidity_pct", "pir_motion", "door_distance_cm", "ldr_brightness"):
        if col in df.columns:
            df[col] = pd.to_numeric(df[col], errors="coerce")

    return df


# =============================================================================
# 2. Strictly Causal, ESP32-Identical Feature Engineering
# =============================================================================
def extract_status_features(df: pd.DataFrame) -> np.ndarray:
    """
    Computes the 7 PIR + Doorway features using exact causal state transitions
    matching C++ `AirtomicRuleEngine` (zero future leakage, O(1) memory).
    """
    n = len(df)
    ts = df["timestamp_ms"].to_numpy(dtype=np.int64)
    pir = df["pir_motion"].fillna(0).to_numpy(dtype=np.int32)
    dist = df["door_distance_cm"].fillna(-1.0).to_numpy(dtype=np.float64)

    feats = np.zeros((n, len(STATUS_FEATURE_NAMES)), dtype=np.float32)

    door_baseline = -1.0
    door_init: List[float] = []
    door_dev = False
    door_dev_start_ms = 0
    has_door_event = False
    last_door_ms = 0
    motion_after_door = True

    pir_ready = False
    has_ever_motion = False
    pir_ready_ms = 0
    last_motion_ms = 0

    pir_ring = np.zeros(PIR_WIN_LONG, dtype=np.int32)
    pir_ring_idx = 0
    pir_ring_count = 0
    has_last_valid_pir = False
    last_valid_pir_ms = 0

    grace_ms = int(round(DOOR_EXIT_GRACE_SEC * 1000.0))
    ajar_ms = int(round(DOOR_AJAR_TIMEOUT_SEC * 1000.0))
    gap_reset_ms = int(round(SENSOR_GAP_RESET_SEC * 1000.0))

    for i in range(n):
        now_ms = int(ts[i])
        d = float(dist[i])
        p_raw = int(pir[i])

        # --- Doorway tracker (SHORTER_ONLY, median-of-3 auto-baseline + slow EMA) ---
        drop = 0.0
        if math.isfinite(d) and 2.0 <= d <= 400.0:
            if door_baseline <= 0.0:
                door_init.append(d)
                if len(door_init) >= 3:
                    door_baseline = float(np.median(door_init[:3]))
            else:
                drop = door_baseline - d
                if drop >= DOOR_TRIGGER_DELTA_CM:
                    if not door_dev:
                        door_dev = True
                        door_dev_start_ms = now_ms
                        has_door_event = True
                        last_door_ms = now_ms
                        motion_after_door = False
                    elif (now_ms - door_dev_start_ms) < ajar_ms:
                        last_door_ms = now_ms
                        motion_after_door = False
                else:
                    door_dev = False
                    if abs(drop) <= DOOR_NOISE_MARGIN_CM:
                        door_baseline = 0.05 * d + 0.95 * door_baseline

        door_open_too_long = door_dev and ((now_ms - door_dev_start_ms) >= ajar_ms)

        # --- PIR motion tracker ---
        p_bin = 1 if p_raw == 1 else 0
        if p_raw >= 0:
            if not pir_ready:
                pir_ready = True
                pir_ready_ms = now_ms
            if has_last_valid_pir and (now_ms - last_valid_pir_ms) >= gap_reset_ms:
                pir_ring[:] = 0
                pir_ring_idx = 0
                pir_ring_count = 0
            has_last_valid_pir = True
            last_valid_pir_ms = now_ms
            if p_bin == 1:
                has_ever_motion = True
                last_motion_ms = now_ms
                if (not has_door_event) or ((now_ms - last_door_ms) > grace_ms):
                    motion_after_door = True

            pir_ring[pir_ring_idx] = p_bin
            pir_ring_idx = (pir_ring_idx + 1) % PIR_WIN_LONG
            if pir_ring_count < PIR_WIN_LONG:
                pir_ring_count += 1

        # Compute trailing PIR rates from circular buffer (matches C++ exactly)
        def ring_mean(window: int) -> float:
            cnt = min(pir_ring_count, window)
            if cnt == 0:
                return 0.0
            total = 0
            for k in range(cnt):
                idx = (pir_ring_idx - 1 - k) % PIR_WIN_LONG
                total += int(pir_ring[idx])
            return total / float(cnt)

        if pir_ready:
            ref_ms = last_motion_ms if has_ever_motion else pir_ready_ms
            sec_since_pir = max(0.0, (now_ms - ref_ms) / 1000.0)
        else:
            sec_since_pir = 0.0

        idle_ratio = min(sec_since_pir / STILL_TRANSITION_SEC, IDLE_RATIO_CAP)
        log_idle_ratio = math.log1p(idle_ratio * 10.0)

        unconfirmed_exit = (
            has_door_event
            and (not motion_after_door)
            and (not door_open_too_long)
            and (p_bin == 0)
        )
        door_delta_norm = min(max(0.0, drop), DOOR_DELTA_CAP_CM) / DOOR_DELTA_CAP_CM

        feats[i, 0] = float(p_bin)
        feats[i, 1] = float(log_idle_ratio)
        feats[i, 2] = float(ring_mean(PIR_WIN_SHORT))
        feats[i, 3] = float(ring_mean(PIR_WIN_MID))
        feats[i, 4] = float(ring_mean(PIR_WIN_LONG))
        feats[i, 5] = 1.0 if unconfirmed_exit else 0.0
        feats[i, 6] = float(door_delta_norm)

    return feats


def extract_ac_features(df: pd.DataFrame) -> Tuple[np.ndarray, np.ndarray]:
    """
    Computes the 6 humidity-level-invariant DHT11 causal features using fixed
    EMA ring buffers matching C++ `AirtomicRuleEngine` bit-for-bit:
      [temp_ema30s, temp_ema_d15s, temp_ema_d30s, temp_ema_d60s, temp_ema_d120s, hum_ema_d120s]
    Omits raw `hum_pct` level and collinear raw `temp_c` so steady-state AC
    classification generalizes across both humid and dry ambient rooms.
    Returns (features[n, 6], valid_mask[n]).
    """
    n = len(df)
    ts = df["timestamp_ms"].to_numpy(dtype=np.int64)
    temp = df["temperature_c"].to_numpy(dtype=np.float64)
    hum = df["humidity_pct"].to_numpy(dtype=np.float64)

    feats = np.zeros((n, len(AC_FEATURE_NAMES)), dtype=np.float32)
    valid = np.zeros(n, dtype=bool)

    hist_cap = AC_LAG_120S + 1
    t_ring = np.zeros(hist_cap, dtype=np.float64)
    h_ring = np.zeros(hist_cap, dtype=np.float64)
    ring_idx = 0
    ring_count = 0
    ema_initialized = False
    temp_ema = 25.0
    hum_ema = 50.0
    has_last_valid_dht = False
    last_valid_dht_ms = 0
    gap_reset_ms = int(round(SENSOR_GAP_RESET_SEC * 1000.0))

    for i in range(n):
        tc = float(temp[i])
        hp = float(hum[i])
        if not (math.isfinite(tc) and math.isfinite(hp)):
            continue

        now_ms = int(ts[i])
        if has_last_valid_dht and (now_ms - last_valid_dht_ms) >= gap_reset_ms:
            t_ring[:] = 0.0
            h_ring[:] = 0.0
            ring_idx = 0
            ring_count = 0
            ema_initialized = False
        has_last_valid_dht = True
        last_valid_dht_ms = now_ms

        valid[i] = True
        if not ema_initialized:
            temp_ema = tc
            hum_ema = hp
            ema_initialized = True
        else:
            temp_ema = AC_TEMP_EMA_ALPHA * tc + (1.0 - AC_TEMP_EMA_ALPHA) * temp_ema
            hum_ema = AC_TEMP_EMA_ALPHA * hp + (1.0 - AC_TEMP_EMA_ALPHA) * hum_ema

        t_ring[ring_idx] = temp_ema
        h_ring[ring_idx] = hum_ema
        cur_idx = ring_idx
        ring_idx = (ring_idx + 1) % hist_cap
        if ring_count < hist_cap:
            ring_count += 1

        feats[i, 0] = temp_ema
        feats[i, 1] = 0.0 if ring_count <= AC_LAG_15S else (temp_ema - t_ring[(cur_idx - AC_LAG_15S) % hist_cap])
        feats[i, 2] = 0.0 if ring_count <= AC_LAG_30S else (temp_ema - t_ring[(cur_idx - AC_LAG_30S) % hist_cap])
        feats[i, 3] = 0.0 if ring_count <= AC_LAG_60S else (temp_ema - t_ring[(cur_idx - AC_LAG_60S) % hist_cap])
        feats[i, 4] = 0.0 if ring_count <= AC_LAG_120S else (temp_ema - t_ring[(cur_idx - AC_LAG_120S) % hist_cap])
        feats[i, 5] = 0.0 if ring_count <= AC_LAG_120S else (hum_ema - h_ring[(cur_idx - AC_LAG_120S) % hist_cap])

    return feats, valid


# =============================================================================
# 3. Episode / Time-Based Split Helpers (Zero Temporal Data Leakage)
# =============================================================================
def build_status_splits(y_status: np.ndarray) -> List[Tuple[str, np.ndarray, np.ndarray]]:
    """
    Builds leak-free chronological / episode-based train-test folds ensuring
    every fold's train & test sets contain all 3 classes whenever possible.
    """
    n = len(y_status)
    # Find contiguous blocks of ABSENT (class 2)
    abs_mask = y_status == 2
    blk_ids = (abs_mask != np.roll(abs_mask, 1)).cumsum()
    blk_ids[0] = 0
    absent_ranges: List[Tuple[int, int]] = []
    for bid in np.unique(blk_ids[abs_mask]):
        idxs = np.where(blk_ids == bid)[0]
        absent_ranges.append((int(idxs[0]), int(idxs[-1]) + 1))

    mid = n // 2
    splits: List[Tuple[str, np.ndarray, np.ndarray]] = []

    if len(absent_ranges) >= 3:
        # Hold out last major ABSENT episode + 2nd half of recording; train on 1st half + middle ABSENT episode
        s_mid, e_mid = absent_ranges[1]
        tr1 = np.unique(np.concatenate([np.arange(0, mid), np.arange(s_mid, e_mid)]))
        te1 = np.setdiff1d(np.arange(n), tr1)
        splits.append(("Fold 1 (Train Early+MidAbsent -> Test Late+31mAbsent)", tr1, te1))

        # Reverse chronological fold
        tr2 = np.arange(mid, n)
        te2 = np.arange(0, mid)
        splits.append(("Fold 2 (Train 2ndHalf -> Test 1stHalf)", tr2, te2))
    else:
        # Generic 70/30 chronological split fallback
        cut = int(n * 0.70)
        splits.append(("Chronological 70/30 Split", np.arange(0, cut), np.arange(cut, n)))

    return splits


def build_ac_splits(y_ac: np.ndarray) -> List[Tuple[str, np.ndarray, np.ndarray]]:
    """Builds leave-one-OFF-episode-out holdout folds for AC evaluation."""
    n = len(y_ac)
    changes = np.where(y_ac != np.roll(y_ac, 1))[0]
    starts = [0] + [int(c) for c in changes if c > 0]
    ends = starts[1:] + [n]

    off_blocks = [(s, e) for s, e in zip(starts, ends) if y_ac[s] == 0 and (e - s) >= 10]
    splits: List[Tuple[str, np.ndarray, np.ndarray]] = []

    if len(off_blocks) >= 2:
        for k, (s, e) in enumerate(off_blocks, start=1):
            # Include surrounding ON context around each OFF episode so test has both ON and OFF
            pad = min(300, max(100, (e - s)))
            te_start = max(0, s - pad)
            te_end = min(n, e + pad)
            te = np.arange(te_start, te_end)
            tr = np.setdiff1d(np.arange(n), te)
            if len(np.unique(y_ac[tr])) == 2 and len(np.unique(y_ac[te])) == 2:
                splits.append((f"AC Episode Fold {k} (Holdout rows {te_start}..{te_end})", tr, te))

    if not splits:
        cut = int(n * 0.70)
        splits.append(("AC Chronological 70/30", np.arange(0, cut), np.arange(cut, n)))

    return splits


# =============================================================================
# 4. Model Factories & Evaluation
# =============================================================================
def make_status_mlp() -> Pipeline:
    return Pipeline([
        ("scaler", StandardScaler()),
        (
            "clf",
            MLPClassifier(
                hidden_layer_sizes=(8,),
                activation="relu",
                solver="adam",
                alpha=1.0,
                max_iter=600,
                random_state=42,
            ),
        ),
    ])


def fit_status_mlp(pipe: Pipeline, X: np.ndarray, y: np.ndarray) -> Pipeline:
    sw = compute_sample_weight("balanced", y)
    pipe.fit(X, y, clf__sample_weight=sw)
    return pipe


def compute_capped_ac_class_weight(
    y: np.ndarray,
    max_ratio: float = AC_MAX_CLASS_WEIGHT,
) -> Dict[int, float]:
    """Caps inverse-frequency binary class weights at `max_ratio` (e.g. 3:1)."""
    n_off = int(np.sum(y == 0))
    n_on = int(np.sum(y == 1))
    if n_off == 0 or n_on == 0:
        return {0: 1.0, 1: 1.0}
    w_off = min(max_ratio, max(1.0, float(n_on) / float(n_off)))
    w_on = min(max_ratio, max(1.0, float(n_off) / float(n_on)))
    return {0: w_off, 1: w_on}


def make_ac_logreg(class_weight: Optional[Dict[int, float]] = None) -> Pipeline:
    return Pipeline([
        ("scaler", StandardScaler()),
        (
            "clf",
            LogisticRegression(
                C=AC_LOGREG_C,
                max_iter=500,
                class_weight=class_weight if class_weight is not None else "balanced",
                random_state=42,
            ),
        ),
    ])


def benchmark_status_models(
    X: np.ndarray,
    y: np.ndarray,
    splits: List[Tuple[str, np.ndarray, np.ndarray]],
) -> Tuple[List[str], Dict[str, List[EvalResult]]]:
    candidates = {
        "Tiny MLP (8) [SELECTED]": (make_status_mlp, True),
        "Logistic Regression": (
            lambda: Pipeline([
                ("scaler", StandardScaler()),
                ("clf", LogisticRegression(max_iter=500, class_weight="balanced", random_state=42)),
            ]),
            False,
        ),
        "Random Forest (15, d=5)": (
            lambda: RandomForestClassifier(
                n_estimators=15, max_depth=5, class_weight="balanced", random_state=42
            ),
            False,
        ),
        "Decision Tree (d=5)": (
            lambda: DecisionTreeClassifier(
                max_depth=5, class_weight="balanced", random_state=42
            ),
            False,
        ),
    }

    lines: List[str] = []
    results: Dict[str, List[EvalResult]] = {k: [] for k in candidates}

    for fold_name, tr, te in splits:
        lines.append(f"\n--- Model 1 (Room Status) | {fold_name} (train={len(tr):,}, test={len(te):,}) ---")
        for mname, (factory, use_sw) in candidates.items():
            clf = factory()
            if use_sw:
                fit_status_mlp(clf, X[tr], y[tr])
            else:
                clf.fit(X[tr], y[tr])
            pred = clf.predict(X[te])
            acc = accuracy_score(y[te], pred)
            mf1 = f1_score(y[te], pred, average="macro", zero_division=0)
            cm = confusion_matrix(y[te], pred, labels=[0, 1, 2])
            slp_mask = y[te] == 1
            slp_to_abs = float((pred[slp_mask] == 2).mean() * 100.0) if slp_mask.any() else 0.0
            recs = [
                float((pred[y[te] == c] == c).mean() * 100.0) if (y[te] == c).any() else 0.0
                for c in (0, 1, 2)
            ]
            rep = classification_report(
                y[te], pred, labels=[0, 1, 2], target_names=STATUS_LABELS, digits=4, zero_division=0
            )
            results[mname].append(
                EvalResult(
                    model_name=mname,
                    accuracy=acc,
                    macro_f1=mf1,
                    cm=cm,
                    report_text=rep,
                    extra={
                        "rec_awake": recs[0],
                        "rec_sleep": recs[1],
                        "rec_absent": recs[2],
                        "slp_to_abs": slp_to_abs,
                    },
                )
            )
            lines.append(
                f"  {mname:28s} | Acc={acc*100:5.2f}% MacroF1={mf1*100:5.2f}% | "
                f"Rec(AWK={recs[0]:5.1f}%, SLP={recs[1]:5.1f}%, ABS={recs[2]:5.1f}%) | "
                f"SLP->ABS={slp_to_abs:4.2f}%"
            )

    return lines, results


def benchmark_ac_models(
    X: np.ndarray,
    y: np.ndarray,
    splits: List[Tuple[str, np.ndarray, np.ndarray]],
) -> Tuple[List[str], Dict[str, List[EvalResult]]]:
    candidates = {
        "Logistic Regression [SELECTED]": lambda cw: make_ac_logreg(class_weight=cw),
        "Tiny MLP (12,6)": lambda cw: Pipeline([
            ("scaler", StandardScaler()),
            ("clf", MLPClassifier(hidden_layer_sizes=(12, 6), alpha=0.05, max_iter=500, random_state=42)),
        ]),
        "Random Forest (15, d=5)": lambda cw: RandomForestClassifier(
            n_estimators=15, max_depth=5, class_weight=cw, random_state=42
        ),
        "Decision Tree (d=5)": lambda cw: DecisionTreeClassifier(
            max_depth=5, class_weight=cw, random_state=42
        ),
    }

    lines: List[str] = []
    results: Dict[str, List[EvalResult]] = {k: [] for k in candidates}

    for fold_name, tr, te in splits:
        lines.append(f"\n--- Model 2 (AC State) | {fold_name} (train={len(tr):,}, test={len(te):,}) ---")
        fold_cw = compute_capped_ac_class_weight(y[tr])
        for mname, factory in candidates.items():
            clf = factory(fold_cw)
            clf.fit(X[tr], y[tr])
            pred = clf.predict(X[te])
            acc = accuracy_score(y[te], pred)
            mf1 = f1_score(y[te], pred, average="macro", zero_division=0)
            cm = confusion_matrix(y[te], pred, labels=[0, 1])
            off_rec = float((pred[y[te] == 0] == 0).mean() * 100.0) if (y[te] == 0).any() else 0.0
            on_rec = float((pred[y[te] == 1] == 1).mean() * 100.0) if (y[te] == 1).any() else 0.0
            rep = classification_report(
                y[te], pred, labels=[0, 1], target_names=["OFF", "ON"], digits=4, zero_division=0
            )
            results[mname].append(
                EvalResult(
                    model_name=mname,
                    accuracy=acc,
                    macro_f1=mf1,
                    cm=cm,
                    report_text=rep,
                    extra={"rec_off": off_rec, "rec_on": on_rec},
                )
            )
            lines.append(
                f"  {mname:30s} | Acc={acc*100:5.2f}% MacroF1={mf1*100:5.2f}% | "
                f"Rec(OFF={off_rec:5.1f}%, ON={on_rec:5.1f}%)"
            )

    return lines, results


# =============================================================================
# 5. Pure C++ Header Generator (`ai_model/cpp/AirtomicMLModel.h`)
# =============================================================================
def fmt_float(v: float) -> str:
    return f"{float(v):.8f}f"


def fmt_1d_array(name: str, arr: np.ndarray, indent: str = "    ") -> str:
    vals = ", ".join(fmt_float(x) for x in arr.ravel())
    return f"static constexpr float {name}[{len(arr)}] = {{\n{indent}{vals}\n}};"


def fmt_2d_array(name: str, mat: np.ndarray, indent: str = "    ") -> str:
    rows, cols = mat.shape
    row_strs = []
    for r in range(rows):
        vals = ", ".join(fmt_float(x) for x in mat[r])
        row_strs.append(f"{indent}{{{vals}}}")
    body = ",\n".join(row_strs)
    return f"static constexpr float {name}[{rows}][{cols}] = {{\n{body}\n}};"


def export_cpp_header(
    out_path: Path,
    status_pipe: Pipeline,
    ac_pipe: Optional[Pipeline],
    source_name: str,
    n_rows: int,
    status_parity_samples: List[Tuple[np.ndarray, np.ndarray]],
    ac_parity_samples: List[Tuple[np.ndarray, float]],
) -> Tuple[int, int]:
    """Generates standalone, zero-dependency C++11/17 header `AirtomicMLModel.h`."""
    st_scaler: StandardScaler = status_pipe.named_steps["scaler"]
    st_mlp: MLPClassifier = status_pipe.named_steps["clf"]

    # Map sklearn class order to canonical [0=AWAKE, 1=SLEEPING, 2=ABSENT]
    cls_order = [list(st_mlp.classes_).index(c) for c in (0, 1, 2)]
    w1 = np.asarray(st_mlp.coefs_[0], dtype=np.float32)                  # (7, 8)
    b1 = np.asarray(st_mlp.intercepts_[0], dtype=np.float32)             # (8,)
    w2 = np.asarray(st_mlp.coefs_[1][:, cls_order], dtype=np.float32)    # (8, 3)
    b2 = np.asarray(st_mlp.intercepts_[1][cls_order], dtype=np.float32)  # (3,)
    st_mean = np.asarray(st_scaler.mean_, dtype=np.float32)
    st_scale = np.where(st_scaler.scale_ == 0.0, 1.0, st_scaler.scale_).astype(np.float32)

    status_params = st_mean.size + st_scale.size + w1.size + b1.size + w2.size + b2.size

    has_ac_model = ac_pipe is not None
    if has_ac_model:
        ac_scaler: StandardScaler = ac_pipe.named_steps["scaler"]
        ac_lr: LogisticRegression = ac_pipe.named_steps["clf"]
        ac_mean = np.asarray(ac_scaler.mean_, dtype=np.float32)
        ac_scale = np.where(ac_scaler.scale_ == 0.0, 1.0, ac_scaler.scale_).astype(np.float32)
        # sklearn binary LogisticRegression coef_[0] gives log-odds for classes_[1] (ON=1)
        sign = 1.0 if int(ac_lr.classes_[1]) == 1 else -1.0
        ac_w = (sign * np.asarray(ac_lr.coef_[0], dtype=np.float32)).astype(np.float32)
        ac_b = float(sign * ac_lr.intercept_[0])
        ac_params = ac_mean.size + ac_scale.size + ac_w.size + 1
    else:
        ac_mean = np.zeros(len(AC_FEATURE_NAMES), dtype=np.float32)
        ac_scale = np.ones(len(AC_FEATURE_NAMES), dtype=np.float32)
        ac_w = np.zeros(len(AC_FEATURE_NAMES), dtype=np.float32)
        ac_b = 0.0
        ac_params = 0

    total_bytes = (status_params + ac_params) * 4
    generated_at = datetime.now().strftime("%Y-%m-%d %H:%M:%S")

    # Build numerical parity comment block for C++ unit test verification
    parity_lines = ["// Reference Python predictions (for C++ numerical parity checks):"]
    for idx, (feat, proba) in enumerate(status_parity_samples):
        f_str = ", ".join(f"{v:.4f}" for v in feat)
        p_str = ", ".join(f"{v:.5f}" for v in proba)
        parity_lines.append(f"//   Status[{idx}] in=[{f_str}] -> proba=[{p_str}]")
    for idx, (feat, proba) in enumerate(ac_parity_samples):
        f_str = ", ".join(f"{v:.3f}" for v in feat)
        parity_lines.append(f"//   AC[{idx}]     in=[{f_str}] -> p_on={proba:.5f}")

    code = f"""#pragma once
// ============================================================================
// Auto-generated by ai_model/train_and_export.py on {generated_at}
// Source dataset : {source_name} ({n_rows:,} rows)
// Target platform: ESP32 Gateway (zero external libs, zero heap allocation)
//
// Model 1 (Room Status): Tiny MLP (7 -> 8 -> 3, StandardScaler + ReLU + Softmax)
//   Classes: [0] AWAKE, [1] SLEEPING, [2] ABSENT
//   Features: {", ".join(STATUS_FEATURE_NAMES)}
//
// Model 2 (AC State): Binary Logistic Regression ({len(AC_FEATURE_NAMES)} -> 1, StandardScaler + Sigmoid)
//   Output: P(AC == ON) in [0.0, 1.0]
//   Features: {", ".join(AC_FEATURE_NAMES)}
//
// Footprint: {status_params + ac_params} float32 parameters ({total_bytes} bytes in Flash)
// ============================================================================

#include <cmath>
#include <cstdint>

namespace airtomic_ml {{

// ---- Model Metadata & Feature Dimensions ----
static constexpr int kStatusNumFeatures = {len(STATUS_FEATURE_NAMES)};
static constexpr int kStatusHidden = {w1.shape[1]};
static constexpr int kStatusNumClasses = 3;  // 0=AWAKE, 1=SLEEPING, 2=ABSENT

static constexpr int kAcNumFeatures = {len(AC_FEATURE_NAMES)};
static constexpr bool kHasTrainedAcModel = {"true" if has_ac_model else "false"};

static constexpr int kStatusModelParamCount = {status_params};
static constexpr int kAcModelParamCount = {ac_params};
static constexpr int kTotalModelBytes = {total_bytes};

// ---- Shared Causal Feature-Extraction Constants (must match Python trainer) ----
static constexpr float kDoorTriggerDeltaCm = {fmt_float(DOOR_TRIGGER_DELTA_CM)};
static constexpr float kDoorNoiseMarginCm = {fmt_float(DOOR_NOISE_MARGIN_CM)};
static constexpr float kDoorExitGraceSec = {fmt_float(DOOR_EXIT_GRACE_SEC)};
static constexpr float kDoorAjarTimeoutSec = {fmt_float(DOOR_AJAR_TIMEOUT_SEC)};
static constexpr float kStillTransitionSec = {fmt_float(STILL_TRANSITION_SEC)};
static constexpr float kIdleRatioCap = {fmt_float(IDLE_RATIO_CAP)};
static constexpr float kDoorDeltaCapCm = {fmt_float(DOOR_DELTA_CAP_CM)};

static constexpr uint8_t kPirWinShort = {PIR_WIN_SHORT};
static constexpr uint8_t kPirWinMid = {PIR_WIN_MID};
static constexpr uint8_t kPirWinLong = {PIR_WIN_LONG};

static constexpr uint8_t kAcLag15 = {AC_LAG_15S};
static constexpr uint8_t kAcLag30 = {AC_LAG_30S};
static constexpr uint8_t kAcLag60 = {AC_LAG_60S};
static constexpr uint8_t kAcLag120 = {AC_LAG_120S};
static constexpr float kAcTempEmaAlpha = {fmt_float(AC_TEMP_EMA_ALPHA)};

// ============================================================================
// Model 1 Parameters: Room Status Tiny MLP (7 -> 8 -> 3)
// ============================================================================
{fmt_1d_array("kStatusMean", st_mean)}
{fmt_1d_array("kStatusScale", st_scale)}

{fmt_2d_array("kStatusW1", w1)}
{fmt_1d_array("kStatusB1", b1)}

{fmt_2d_array("kStatusW2", w2)}
{fmt_1d_array("kStatusB2", b2)}

// ============================================================================
// Model 2 Parameters: AC State Logistic Regression ({len(AC_FEATURE_NAMES)} -> 1)
// ============================================================================
{fmt_1d_array("kAcMean", ac_mean)}
{fmt_1d_array("kAcScale", ac_scale)}
{fmt_1d_array("kAcWeights", ac_w)}
static constexpr float kAcBias = {fmt_float(ac_b)};

// ============================================================================
// Pure Inference Functions (Predict ONLY — no hardware / actuator logic)
// ============================================================================

// Model 1: Predicts room state probabilities [AWAKE, SLEEPING, ABSENT].
inline void predictRoomStateProba(const float rawFeatures[kStatusNumFeatures],
                                  float outProba[kStatusNumClasses]) {{
  float x[kStatusNumFeatures];
  for (int i = 0; i < kStatusNumFeatures; ++i) {{
    const float v = std::isfinite(rawFeatures[i]) ? rawFeatures[i] : kStatusMean[i];
    x[i] = (v - kStatusMean[i]) / kStatusScale[i];
  }}

  float h1[kStatusHidden];
  for (int j = 0; j < kStatusHidden; ++j) {{
    float acc = kStatusB1[j];
    for (int i = 0; i < kStatusNumFeatures; ++i) {{
      acc += x[i] * kStatusW1[i][j];
    }}
    h1[j] = (acc > 0.0f) ? acc : 0.0f;  // ReLU
  }}

  float logits[kStatusNumClasses];
  float maxLogit = -1e30f;
  for (int c = 0; c < kStatusNumClasses; ++c) {{
    float acc = kStatusB2[c];
    for (int i = 0; i < kStatusHidden; ++i) {{
      acc += h1[i] * kStatusW2[i][c];
    }}
    logits[c] = acc;
    if (acc > maxLogit) {{
      maxLogit = acc;
    }}
  }}

  float expSum = 0.0f;
  for (int c = 0; c < kStatusNumClasses; ++c) {{
    outProba[c] = std::exp(logits[c] - maxLogit);
    expSum += outProba[c];
  }}
  const float invSum = (expSum > 0.0f) ? (1.0f / expSum) : (1.0f / 3.0f);
  for (int c = 0; c < kStatusNumClasses; ++c) {{
    outProba[c] *= invSum;
  }}
}}

// Model 1 convenience wrapper: returns argmax class (0=AWAKE, 1=SLEEPING, 2=ABSENT)
// and writes its probability to outConfidence (if non-null).
inline uint8_t predictRoomState(const float rawFeatures[kStatusNumFeatures],
                                float *outConfidence = nullptr) {{
  float proba[kStatusNumClasses] = {{}};
  predictRoomStateProba(rawFeatures, proba);
  uint8_t bestClass = 0;
  float bestProb = proba[0];
  for (uint8_t c = 1; c < kStatusNumClasses; ++c) {{
    if (proba[c] > bestProb) {{
      bestProb = proba[c];
      bestClass = c;
    }}
  }}
  if (outConfidence != nullptr) {{
    *outConfidence = bestProb;
  }}
  return bestClass;
}}

// Model 2: Predicts probability P(AC == ON) in [0.0, 1.0].
inline float predictAcOnProba(const float rawFeatures[kAcNumFeatures]) {{
  if (!kHasTrainedAcModel) {{
    return 0.0f;
  }}
  float z = kAcBias;
  for (int i = 0; i < kAcNumFeatures; ++i) {{
    const float v = std::isfinite(rawFeatures[i]) ? rawFeatures[i] : kAcMean[i];
    z += ((v - kAcMean[i]) / kAcScale[i]) * kAcWeights[i];
  }}
  if (z >= 0.0f) {{
    const float ez = std::exp(-z);
    return 1.0f / (1.0f + ez);
  }}
  const float ez = std::exp(z);
  return ez / (1.0f + ez);
}}

// Model 2 convenience wrapper: returns true if P(AC == ON) >= threshold.
inline bool predictAcOn(const float rawFeatures[kAcNumFeatures], float threshold = 0.5f) {{
  return predictAcOnProba(rawFeatures) >= threshold;
}}

{chr(10).join(parity_lines)}

}}  // namespace airtomic_ml
"""

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(code, encoding="utf-8")
    return status_params, ac_params


# =============================================================================
# 6. Extrapolation Sanity Check & Report Generation
# =============================================================================
def run_sanity_checks(status_pipe: Pipeline, ac_pipe: Optional[Pipeline]) -> List[str]:
    lines: List[str] = ["\n=== Deployment Extrapolation Sanity Checks (Full Trained Models) ==="]

    status_cases = [
        ("Moving inside (PIR=1)",                 [1.0, math.log1p(0.0),    0.5, 0.3, 0.2, 0.0, 0.0], "AWAKE"),
        ("Brief 20s stillness inside",            [0.0, math.log1p(1.111),  0.2, 0.2, 0.1, 0.0, 0.0], "AWAKE"),
        ("Sitting still 5 min (no door exit)",    [0.0, math.log1p(16.67),  0.0, 0.0, 0.0, 0.0, 0.0], "SLEEPING"),
        ("Sleeping 8 hours / booted inside",      [0.0, math.log1p(40.0),   0.0, 0.0, 0.0, 0.0, 0.0], "SLEEPING"),
        ("Exited door 3 min ago (unconfirmed)",   [0.0, math.log1p(10.0),   0.0, 0.0, 0.0, 1.0, 0.0], "ABSENT"),
        ("Exited door 8 hours ago (unconfirmed)", [0.0, math.log1p(40.0),   0.0, 0.0, 0.0, 1.0, 0.0], "ABSENT"),
    ]
    st_pass = 0
    for desc, feat, exp in status_cases:
        proba = status_pipe.predict_proba(np.array([feat], dtype=np.float32))[0]
        cls_order = [list(status_pipe.named_steps["clf"].classes_).index(c) for c in (0, 1, 2)]
        p_canon = proba[cls_order]
        pred_lbl = STATUS_LABELS[int(np.argmax(p_canon))]
        ok = pred_lbl == exp
        st_pass += int(ok)
        mark = "PASS" if ok else "FAIL"
        lines.append(
            f"  [{mark}] Status | {desc:38s} -> {pred_lbl:8s} "
            f"(p=[AWK:{p_canon[0]:.2f}, SLP:{p_canon[1]:.2f}, ABS:{p_canon[2]:.2f}]) expected={exp}"
        )
    lines.append(f"  Status Sanity Summary: {st_pass}/{len(status_cases)} passed")

    if ac_pipe is not None:
        # Verify physical sign monotonicity: colder temp / cooling deltas => AC ON (<0),
        # rising vent RH delta (wet-coil compressor cycle / cooling) => AC ON (>=0).
        ac_lr: LogisticRegression = ac_pipe.named_steps["clf"]
        sign = 1.0 if int(ac_lr.classes_[1]) == 1 else -1.0
        ac_w = sign * np.asarray(ac_lr.coef_[0], dtype=np.float64)
        temp_signs_ok = all(ac_w[i] < 0.0 for i in range(5))
        hum_delta_ok = ac_w[5] >= 0.0
        signs_ok = temp_signs_ok and hum_delta_ok
        w_summary = ", ".join(f"{name}={w:+.2f}" for name, w in zip(AC_FEATURE_NAMES, ac_w))
        lines.append(
            f"  [{'PASS' if signs_ok else 'FAIL'}] AC     | Physical weight signs                  -> {w_summary}"
        )

        # Features: [temp_ema30s, temp_ema_d15s, temp_ema_d30s, temp_ema_d60s, temp_ema_d120s, hum_ema_d120s]
        ac_cases = [
            ("Boot with AC ON (15C, 82%RH)",              [15.0,  0.0,  0.0,  0.0,  0.0,  0.0], "ON"),
            ("Boot with AC OFF dry (29C, 45%RH)",         [29.0,  0.0,  0.0,  0.0,  0.0,  0.0], "OFF"),
            ("Night compressor cycle (21C, +2%RH/2m)",    [20.8,  0.2,  0.3,  0.5,  1.0,  2.0], "ON"),
            ("AC turned OFF 60s ago (+3.5C, -5%RH)",      [16.5,  1.5,  2.5,  3.5,  4.0, -5.0], "OFF"),
            ("AC turned ON 60s ago (-3.5C, +8%RH)",       [26.8, -1.5, -2.5, -3.5, -4.0,  8.0], "ON"),
            ("BKK humid AC OFF (30C, 65%RH)",             [30.0,  0.0,  0.0,  0.0,  0.0,  0.0], "OFF"),
            ("Rainy BKK AC OFF (28C, 75%RH)",             [28.0,  0.0,  0.0,  0.0,  0.0,  0.0], "OFF"),
            ("Humid night AC OFF (27C, 80%RH)",           [27.0,  0.0,  0.0,  0.0,  0.0,  0.0], "OFF"),
            ("Hot humid AC OFF (33C, 70%RH)",             [33.0,  0.0,  0.0,  0.0,  0.0,  0.0], "OFF"),
            ("Dry room AC ON (20C, 55%RH)",               [20.0,  0.0,  0.0,  0.0,  0.0,  0.0], "ON"),
            ("Demo room AC ON (22C, 50%RH)",              [22.0,  0.0,  0.0,  0.0,  0.0,  0.0], "ON"),
            ("Cold dry AC ON (18C, 60%RH)",               [18.0,  0.0,  0.0,  0.0,  0.0,  0.0], "ON"),
        ]
        ac_pass = int(signs_ok)
        for desc, feat, exp in ac_cases:
            p_on = float(ac_pipe.predict_proba(np.array([feat], dtype=np.float32))[0, 1])
            pred_lbl = "ON" if p_on >= 0.5 else "OFF"
            ok = pred_lbl == exp
            ac_pass += int(ok)
            mark = "PASS" if ok else "FAIL"
            lines.append(
                f"  [{mark}] AC     | {desc:38s} -> {pred_lbl:8s} (p_on={p_on:.3f}) expected={exp}"
            )
        lines.append(f"  AC Sanity Summary    : {ac_pass}/{len(ac_cases) + 1} passed")

    return lines


def write_evaluation_report(
    report_path: Path,
    csv_path: Path,
    df: pd.DataFrame,
    status_results: Dict[str, List[EvalResult]],
    ac_results: Optional[Dict[str, List[EvalResult]]],
    status_splits: List[Tuple[str, np.ndarray, np.ndarray]],
    ac_splits: List[Tuple[str, np.ndarray, np.ndarray]],
    sanity_lines: List[str],
    status_params: int,
    ac_params: int,
) -> None:
    counts_status = df["status_id"].value_counts().sort_index().to_dict()
    status_dist = ", ".join(f"{STATUS_LABELS[k]}: {counts_status.get(k, 0):,}" for k in (0, 1, 2))
    dur_hr = (df["timestamp_ms"].iloc[-1] - df["timestamp_ms"].iloc[0]) / 3_600_000.0

    md: List[str] = [
        "# Airtomic On-Device ML Evaluation Report",
        "",
        f"- **Generated:** `{datetime.now().strftime('%Y-%m-%d %H:%M:%S')}`",
        f"- **Dataset:** `{csv_path.name}` ({len(df):,} rows, {dur_hr:.2f} hours)",
        f"- **Status Class Distribution:** {status_dist}",
        f"- **Exported C++ Header:** `ai_model/cpp/AirtomicMLModel.h`",
        f"- **Total Model Footprint:** `{status_params + ac_params}` float32 parameters (`{(status_params + ac_params)*4:,}` bytes Flash, 0 bytes heap)",
        "",
        "---",
        "",
        "## 1. Model 1 — Room Status (`AWAKE` / `SLEEPING` / `ABSENT`)",
        "",
        f"- **Selected Model:** Tiny MLP Neural Network (`7 -> 8 -> 3`, ReLU + Softmax, `StandardScaler`, L2 `alpha=1.0`, balanced sample weights)",
        f"- **Features (PIR + Doorway ONLY — independent of AC & Light):** `{', '.join(STATUS_FEATURE_NAMES)}`",
        f"- **Parameters:** `{status_params}` floats (`{status_params*4:,}` bytes)",
        "",
        "### Episode / Time-Based Cross-Validation Comparison (No Random Split Leakage)",
        "",
        "| Model | Mean Acc | Mean Macro-F1 | Fold Breakdown | `SLEEP -> ABSENT` |",
        "| :--- | :---: | :---: | :--- | :---: |",
    ]

    for mname, fold_res in status_results.items():
        mean_acc = np.mean([r.accuracy for r in fold_res]) * 100.0
        mean_f1 = np.mean([r.macro_f1 for r in fold_res]) * 100.0
        max_slp_abs = max(r.extra["slp_to_abs"] for r in fold_res)
        fold_str = " / ".join(f"F{i+1}: {r.accuracy*100:.1f}% (ABS {r.extra['rec_absent']:.1f}%)" for i, r in enumerate(fold_res))
        md.append(f"| {mname} | {mean_acc:.2f}% | {mean_f1:.2f}% | {fold_str} | {max_slp_abs:.2f}% |")

    sel_st = status_results["Tiny MLP (8) [SELECTED]"]
    md.append("")
    md.append("### Selected Model 1 Detailed Classification Reports & Confusion Matrices")
    for (fname, _, _), res in zip(status_splits, sel_st):
        md.extend([
            "",
            f"#### {fname}",
            "```text",
            res.report_text.strip(),
            "",
            "Confusion Matrix (rows=True [AWAKE, SLEEPING, ABSENT], cols=Pred):",
            str(res.cm),
            "```",
        ])

    if ac_results is not None:
        counts_ac = df["ac_id"].dropna().astype(int).value_counts().to_dict()
        md.extend([
            "",
            "---",
            "",
            "## 2. Model 2 — AC State (`OFF` / `ON`)",
            "",
            f"- **Selected Model:** Binary Logistic Regression (`{len(AC_FEATURE_NAMES)} -> 1`, Sigmoid, `StandardScaler`, L2 `C={AC_LOGREG_C}`, capped class weights `<= {AC_MAX_CLASS_WEIGHT:.0f}x`)",
            f"- **Features (DHT11 Temp EMA + Causal Temp/Humidity Deltas — ambient-RH invariant):** `{', '.join(AC_FEATURE_NAMES)}`",
            f"- **Class Distribution:** OFF: {counts_ac.get(0, 0):,}, ON: {counts_ac.get(1, 0):,}",
            f"- **Parameters:** `{ac_params}` floats (`{ac_params*4:,}` bytes)",
            "",
            "### Leave-One-OFF-Episode-Out Holdout Comparison",
            "",
            "| Model | Mean Acc | Mean Macro-F1 | Fold Breakdown |",
            "| :--- | :---: | :---: | :--- |",
        ])
        for mname, fold_res in ac_results.items():
            mean_acc = np.mean([r.accuracy for r in fold_res]) * 100.0
            mean_f1 = np.mean([r.macro_f1 for r in fold_res]) * 100.0
            fold_str = " / ".join(
                f"F{i+1}: {r.accuracy*100:.1f}% (OFF {r.extra['rec_off']:.1f}%)"
                for i, r in enumerate(fold_res)
            )
            md.append(f"| {mname} | {mean_acc:.2f}% | {mean_f1:.2f}% | {fold_str} |")

        sel_ac = ac_results["Logistic Regression [SELECTED]"]
        md.append("")
        md.append("### Selected Model 2 Detailed Classification Reports & Confusion Matrices")
        for (fname, _, _), res in zip(ac_splits, sel_ac):
            md.extend([
                "",
                f"#### {fname}",
                "```text",
                res.report_text.strip(),
                "",
                "Confusion Matrix (rows=True [OFF, ON], cols=Pred):",
                str(res.cm),
                "```",
            ])

    md.extend([
        "",
        "---",
        "",
        "## 3. Extrapolation Sanity Checks",
        "```text",
        *[ln for ln in sanity_lines if ln.strip()],
        "```",
        "",
    ])

    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text("\n".join(md), encoding="utf-8")


# =============================================================================
# 7. CLI Entry Point
# =============================================================================
def parse_args() -> argparse.Namespace:
    repo_root = Path(__file__).resolve().parent.parent
    default_candidates = [
        repo_root.parent / "05122026-06122026-1033-clean.csv",
        repo_root / "tests/metrics/data/real/ai_training_dataset.csv",
    ]
    default_input = next((p for p in default_candidates if p.exists()), default_candidates[0])

    parser = argparse.ArgumentParser(
        description="Train Airtomic On-Device ML models (Status MLP + AC LogReg) and export C++ header."
    )
    parser.add_argument(
        "--input",
        type=Path,
        default=default_input,
        help=f"Input labeled CSV dataset (default: {default_input})",
    )
    parser.add_argument(
        "--out-header",
        type=Path,
        default=repo_root / "ai_model/cpp/AirtomicMLModel.h",
        help="Output pure C++ header path (default: ai_model/cpp/AirtomicMLModel.h)",
    )
    parser.add_argument(
        "--out-report",
        type=Path,
        default=repo_root / "ai_model/ml_evaluation_report.md",
        help="Output Markdown evaluation report path (default: ai_model/ml_evaluation_report.md)",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    print(f"Loading dataset: {args.input}")
    df = load_dataset(args.input)
    dur_hr = (df["timestamp_ms"].iloc[-1] - df["timestamp_ms"].iloc[0]) / 3_600_000.0
    print(f"Loaded {len(df):,} rows spanning {dur_hr:.2f} hours.")

    # ---- Model 1: Room Status ----
    X_status = extract_status_features(df)
    y_status = df["status_id"].to_numpy(dtype=np.int32)
    status_splits = build_status_splits(y_status)
    st_lines, st_results = benchmark_status_models(X_status, y_status, status_splits)
    print("\n".join(st_lines))

    # Print detailed confusion matrix of selected Model 1 on Fold 1
    sel_st_fold1 = st_results["Tiny MLP (8) [SELECTED]"][0]
    print("\n[Selected Model 1 — Fold 1 Classification Report]")
    print(sel_st_fold1.report_text)
    print("Confusion Matrix (AWAKE / SLEEPING / ABSENT):\n", sel_st_fold1.cm)

    # Fit final deployment Model 1 on full dataset
    final_status_pipe = fit_status_mlp(make_status_mlp(), X_status, y_status)

    # ---- Model 2: AC State (if Real_AC column with both ON & OFF is present) ----
    ac_pipe: Optional[Pipeline] = None
    ac_results: Optional[Dict[str, List[EvalResult]]] = None
    ac_splits: List[Tuple[str, np.ndarray, np.ndarray]] = []
    ac_parity_samples: List[Tuple[np.ndarray, float]] = []

    has_ac_labels = (
        "ac_id" in df.columns
        and "temperature_c" in df.columns
        and "humidity_pct" in df.columns
        and df["ac_id"].notna().all()
        and df["ac_id"].nunique() >= 2
    )
    if has_ac_labels:
        X_ac_all, ac_valid = extract_ac_features(df)
        X_ac = X_ac_all[ac_valid]
        y_ac = df.loc[ac_valid, "ac_id"].to_numpy(dtype=np.int32)
        ac_splits = build_ac_splits(y_ac)
        ac_lines, ac_results = benchmark_ac_models(X_ac, y_ac, ac_splits)
        print("\n".join(ac_lines))

        ac_cw = compute_capped_ac_class_weight(y_ac)
        ac_pipe = make_ac_logreg(class_weight=ac_cw)
        ac_pipe.fit(X_ac, y_ac)

        # Pick 3 representative rows for C++ numerical parity checks
        for idx in (0, len(X_ac) // 2, len(X_ac) - 1):
            p_on = float(ac_pipe.predict_proba(X_ac[idx : idx + 1])[0, 1])
            ac_parity_samples.append((X_ac[idx], p_on))
    else:
        print("\n[Info] Real_AC labels unavailable or single-class; skipping Model 2 (AC).")

    # Pick 3 representative rows (one per class) for Status C++ numerical parity checks
    status_parity_samples: List[Tuple[np.ndarray, np.ndarray]] = []
    cls_order = [list(final_status_pipe.named_steps["clf"].classes_).index(c) for c in (0, 1, 2)]
    for cls_id in (0, 1, 2):
        matches = np.where(y_status == cls_id)[0]
        if len(matches) > 0:
            idx = int(matches[len(matches) // 2])
            proba = final_status_pipe.predict_proba(X_status[idx : idx + 1])[0][cls_order]
            status_parity_samples.append((X_status[idx], proba))

    # Sanity checks
    sanity_lines = run_sanity_checks(final_status_pipe, ac_pipe)
    print("\n".join(sanity_lines))

    # Export C++ Header & Markdown Report
    st_params, ac_params = export_cpp_header(
        out_path=args.out_header,
        status_pipe=final_status_pipe,
        ac_pipe=ac_pipe,
        source_name=args.input.name,
        n_rows=len(df),
        status_parity_samples=status_parity_samples,
        ac_parity_samples=ac_parity_samples,
    )
    write_evaluation_report(
        report_path=args.out_report,
        csv_path=args.input,
        df=df,
        status_results=st_results,
        ac_results=ac_results,
        status_splits=status_splits,
        ac_splits=ac_splits,
        sanity_lines=sanity_lines,
        status_params=st_params,
        ac_params=ac_params,
    )

    print(f"\nExported C++ ML Header : {args.out_header} ({(st_params + ac_params)*4:,} bytes Flash)")
    print(f"Saved Evaluation Report: {args.out_report}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
