#!/usr/bin/env python3
"""
Airtomic AI Training Dataset Builder (`prepare_ai_dataset.py`)
==============================================================
Combines real sensor telemetry (from Firebase JSON export OR Gateway Serial CSV)
with human-labeled time intervals (`ai_ground_truth_intervals.csv`:
`start_time,end_time,label` where `label` is `AWAKE`, `SLEEPING`, or `ABSENT`)
and outputs a clean ML-ready CSV (`ai_training_dataset.csv`) so the AI team can
train a real ML model immediately after the first 1-hour capture without waiting
for the full 24-hour Field Test.

Causal, ESP32-friendly temporal features generated per node (no future leakage):
  - Raw sensors : `temp, hum, vib, dist, light_raw, pir, rssi`
  - Engineered  : `sec_since_pir_motion, door_delta_cm, sec_since_door_event,
                   motion_after_door, vib_hits_win4, temp_delta_2m, light_on_flag`
  - Target      : `label` (`AWAKE` | `SLEEPING` | `ABSENT`)

Examples:
  # Build dataset from 1-hour Firebase export + intervals CSV:
  python3 tests/metrics/prepare_ai_dataset.py \
    --input tests/metrics/data/real/firebase_export_1h.json \
    --intervals tests/metrics/data/real/ai_ground_truth_intervals.csv \
    --out tests/metrics/data/real/ai_training_dataset.csv

  # Build dataset from Gateway Serial CSV (from collect_serial_log.py):
  python3 tests/metrics/prepare_ai_dataset.py \
    --input tests/metrics/data/real/serial_events_real.csv \
    --intervals tests/metrics/data/real/ai_ground_truth_intervals.csv

  # Self-test against mock data (writes to output_mock/, never overwrites real/):
  python3 tests/metrics/prepare_ai_dataset.py --mock
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import deque
from pathlib import Path
from typing import Dict, List, Optional

import numpy as np
import pandas as pd

VALID_LABELS = {"AWAKE", "SLEEPING", "ABSENT"}
TZ_NAME = "Asia/Bangkok"


def load_telemetry(path: Path) -> pd.DataFrame:
    if not path.exists():
        raise FileNotFoundError(f"Telemetry input not found: {path}")

    if path.suffix.lower() == ".json":
        raw = json.loads(path.read_text(encoding="utf-8"))
        hist_root = raw.get("history", raw) if isinstance(raw, dict) else {}
        rows: List[Dict] = []
        for node_key, entries in hist_root.items():
            if not isinstance(entries, dict):
                continue
            for rec in entries.values():
                if not isinstance(rec, dict):
                    continue
                item = dict(rec)
                item.setdefault("node_id", node_key)
                if "light_raw" not in item and "lux" in item:
                    item["light_raw"] = item["lux"]
                rows.append(item)
        if not rows:
            raise ValueError(f"No telemetry records found in JSON: {path}")
        df = pd.DataFrame(rows)
        df["ts_ms"] = pd.to_numeric(df["ts"], errors="coerce")
    else:
        df = pd.read_csv(path)
        if "event_type" in df.columns:
            df = df[df["event_type"].isin(["TELEMETRY", "QUEUE_FLUSH", "AI_LOCAL_ONLY"])].copy()
        ts_col = "gw_rx_ts_ms" if "gw_rx_ts_ms" in df.columns else ("event_ts_ms" if "event_ts_ms" in df.columns else "ts")
        df["ts_ms"] = pd.to_numeric(df[ts_col], errors="coerce")
        if "event_ts_ms" in df.columns:
            df["ts_ms"] = df["ts_ms"].fillna(pd.to_numeric(df["event_ts_ms"], errors="coerce"))

    df = df.dropna(subset=["ts_ms"]).copy()
    df["ts_ms"] = df["ts_ms"].astype(np.int64)
    if "seq" not in df.columns:
        df["seq"] = np.arange(1, len(df) + 1)
    df["seq"] = pd.to_numeric(df["seq"], errors="coerce").fillna(0).astype(int)
    if "node_id" not in df.columns:
        df["node_id"] = "SN01"

    # Ensure standard sensor columns exist (NaN or sentinel if absent in Serial-only capture)
    defaults = {
        "temp": np.nan,
        "hum": np.nan,
        "vib": 0,
        "dist": -1.0,
        "light_raw": -1,
        "pir": -1,
        "rssi": -127,
        "ac": "",
        "light": "",
    }
    for col, val in defaults.items():
        if col not in df.columns:
            df[col] = val

    for num_col in ("temp", "hum", "vib", "dist", "light_raw", "pir", "rssi"):
        df[num_col] = pd.to_numeric(df[num_col], errors="coerce")

    df["dt"] = pd.to_datetime(df["ts_ms"], unit="ms", utc=True).dt.tz_convert(TZ_NAME)
    df = df.sort_values(["node_id", "ts_ms", "seq"]).drop_duplicates(subset=["node_id", "ts_ms", "seq"]).reset_index(drop=True)
    return df


def compute_temporal_features(df: pd.DataFrame) -> pd.DataFrame:
    """Computes causal temporal features per node matching Gateway's ESP32 feature set."""
    out_frames: List[pd.DataFrame] = []

    for _, grp in df.groupby("node_id", sort=True):
        grp = grp.sort_values(["ts_ms", "seq"]).reset_index(drop=True)

        sec_since_pir: List[float] = []
        door_delta_list: List[float] = []
        sec_since_door: List[float] = []
        motion_after_door_list: List[int] = []
        vib_hits_list: List[int] = []
        temp_delta_list: List[float] = []
        light_on_list: List[int] = []

        first_ts: Optional[int] = None
        last_motion_ts: Optional[int] = None
        last_door_ts: Optional[int] = None
        motion_after_door = 1
        door_init: List[float] = []
        door_baseline: Optional[float] = None
        vib_win: deque[int] = deque(maxlen=4)
        temp_hist: deque[tuple[int, float]] = deque()
        light_on = 0

        for _, row in grp.iterrows():
            ts = int(row["ts_ms"])
            if first_ts is None:
                first_ts = ts

            # PIR motion tracking
            pir = int(row["pir"]) if pd.notna(row["pir"]) else -1
            if pir == 1:
                last_motion_ts = ts
                if last_door_ts is None or (ts - last_door_ts) > 15_000:
                    motion_after_door = 1
            ref_motion = last_motion_ts if last_motion_ts is not None else first_ts
            sec_since_pir.append(round(max(0.0, (ts - ref_motion) / 1000.0), 1))

            # Doorway baseline & delta (SHORTER_ONLY, matching AirtomicRuleAI)
            dist = float(row["dist"]) if pd.notna(row["dist"]) else -1.0
            if 2.0 <= dist <= 400.0:
                if door_baseline is None:
                    door_init.append(dist)
                    if len(door_init) >= 3:
                        door_baseline = float(np.median(door_init))
                    delta = 0.0
                else:
                    delta = door_baseline - dist
                    if delta >= 20.0:
                        last_door_ts = ts
                        motion_after_door = 0
                    elif abs(delta) <= 8.0:
                        door_baseline = 0.05 * dist + 0.95 * door_baseline
            else:
                delta = 0.0

            door_delta_list.append(round(delta, 2))
            sec_since_door.append(round((ts - last_door_ts) / 1000.0, 1) if last_door_ts is not None else -1.0)
            motion_after_door_list.append(motion_after_door)

            # KY-002 vibration sliding window (size 4)
            vib = int(row["vib"]) if pd.notna(row["vib"]) else 0
            vib_win.append(1 if vib == 1 else 0)
            vib_hits_list.append(sum(vib_win))

            # 2-minute DHT temperature trend
            temp = float(row["temp"]) if pd.notna(row["temp"]) else np.nan
            if np.isfinite(temp):
                temp_hist.append((ts, temp))
                while len(temp_hist) > 1 and (ts - temp_hist[0][0]) > 120_000:
                    temp_hist.popleft()
                t_delta = temp - temp_hist[0][1] if (ts - temp_hist[0][0]) >= 30_000 else 0.0
            else:
                t_delta = 0.0
            temp_delta_list.append(round(t_delta, 2))

            # Light hysteresis (brightness-normalized LDR ADC >=1500 ON, <=1000 OFF)
            lraw = float(row["light_raw"]) if pd.notna(row["light_raw"]) else -1.0
            if lraw >= 0:
                if light_on == 0 and lraw >= 1500:
                    light_on = 1
                elif light_on == 1 and lraw <= 1000:
                    light_on = 0
            elif str(row.get("light", "")).upper() in ("ON", "OFF"):
                light_on = 1 if str(row.get("light", "")).upper() == "ON" else 0
            light_on_list.append(light_on)

        grp["sec_since_pir_motion"] = sec_since_pir
        grp["door_delta_cm"] = door_delta_list
        grp["sec_since_door_event"] = sec_since_door
        grp["motion_after_door"] = motion_after_door_list
        grp["vib_hits_win4"] = vib_hits_list
        grp["temp_delta_2m"] = temp_delta_list
        grp["light_on_flag"] = light_on_list
        out_frames.append(grp)

    return pd.concat(out_frames, ignore_index=True) if out_frames else df


def attach_interval_labels(df: pd.DataFrame, intervals_path: Path) -> pd.DataFrame:
    if not intervals_path.exists():
        raise FileNotFoundError(
            f"Ground-truth intervals file not found: {intervals_path}\n"
            f"Copy tests/metrics/data/real/ai_ground_truth_intervals.example.csv -> "
            f"{intervals_path} and fill in your start_time,end_time,label rows."
        )
    iv_df = pd.read_csv(intervals_path)
    label_col = "label" if "label" in iv_df.columns else ("true_state" if "true_state" in iv_df.columns else None)
    if label_col is None or not {"start_time", "end_time"}.issubset(iv_df.columns):
        raise ValueError(
            f"Intervals CSV must contain columns `start_time,end_time,label` (got {list(iv_df.columns)})"
        )

    labeled_parts: List[pd.DataFrame] = []
    for idx, iv in iv_df.iterrows():
        lbl = str(iv[label_col]).strip().upper()
        if lbl not in VALID_LABELS:
            raise ValueError(f"Row {idx + 2}: invalid label '{lbl}' (expected one of {sorted(VALID_LABELS)})")
        s_dt = pd.to_datetime(iv["start_time"])
        e_dt = pd.to_datetime(iv["end_time"])
        if s_dt.tzinfo is None:
            s_dt = s_dt.tz_localize(TZ_NAME)
        if e_dt.tzinfo is None:
            e_dt = e_dt.tz_localize(TZ_NAME)

        mask = (df["dt"] >= s_dt) & (df["dt"] <= e_dt)
        if "node_id" in iv_df.columns and pd.notna(iv["node_id"]) and str(iv["node_id"]).strip():
            mask &= df["node_id"] == str(iv["node_id"]).strip()

        sub = df.loc[mask].copy()
        if not sub.empty:
            sub["label"] = lbl
            labeled_parts.append(sub)

    if not labeled_parts:
        raise ValueError(
            "Zero telemetry rows matched the time intervals in "
            f"{intervals_path}. Check timezone (+07:00) and timestamp range."
        )

    out = pd.concat(labeled_parts, ignore_index=True)
    out = out.drop_duplicates(subset=["node_id", "ts_ms", "seq"], keep="last")
    out = out.sort_values(["node_id", "ts_ms", "seq"]).reset_index(drop=True)
    return out


def run_mock_self_test(base: Path) -> int:
    mock_fb = base / "data/mock/mock_firebase_export_24h.json"
    mock_gt = base / "data/mock/mock_ai_ground_truth_24h.csv"
    if not mock_fb.exists() or not mock_gt.exists():
        print(
            "Mock data not found. Generate it first:\n"
            "  python3 tests/metrics/generate_mock_data.py --mock",
            file=sys.stderr,
        )
        return 2

    # Convert mock per-sample ground truth into a temporary interval CSV to test the exact interval pipeline
    gt_df = pd.read_csv(mock_gt)
    sn1_gt = gt_df[gt_df["node_id"] == "SN01"].sort_values("ts_ms").reset_index(drop=True)
    sn1_gt["dt"] = pd.to_datetime(sn1_gt["ts_ms"], unit="ms", utc=True).dt.tz_convert(TZ_NAME)
    sn1_gt["blk"] = (sn1_gt["true_state"] != sn1_gt["true_state"].shift()).cumsum()

    iv_rows = []
    for _, blk in sn1_gt.groupby("blk"):
        iv_rows.append({
            "start_time": blk["dt"].iloc[0].strftime("%Y-%m-%d %H:%M:%S"),
            "end_time": blk["dt"].iloc[-1].strftime("%Y-%m-%d %H:%M:%S"),
            "label": blk["true_state"].iloc[0],
        })

    mock_out_dir = base / "output_mock"
    mock_out_dir.mkdir(parents=True, exist_ok=True)
    tmp_iv = mock_out_dir / "mock_intervals_generated.csv"
    pd.DataFrame(iv_rows).to_csv(tmp_iv, index=False)

    out_csv = mock_out_dir / "mock_ai_training_dataset.csv"
    return build_dataset(mock_fb, tmp_iv, out_csv, node_filter="SN01", is_mock=True)


def build_dataset(input_path: Path, intervals_path: Path, out_path: Path, node_filter: str, is_mock: bool = False) -> int:
    df = load_telemetry(input_path)
    if node_filter.upper() != "ALL":
        df = df[df["node_id"] == node_filter].copy()
        if df.empty:
            raise ValueError(f"No rows found for node_id='{node_filter}' in {input_path}")

    df = compute_temporal_features(df)
    labeled = attach_interval_labels(df, intervals_path)
    labeled["timestamp_bkk"] = labeled["dt"].dt.strftime("%Y-%m-%d %H:%M:%S")

    export_cols = [
        "ts_ms",
        "timestamp_bkk",
        "node_id",
        "seq",
        "temp",
        "hum",
        "vib",
        "dist",
        "light_raw",
        "pir",
        "rssi",
        "sec_since_pir_motion",
        "door_delta_cm",
        "sec_since_door_event",
        "motion_after_door",
        "vib_hits_win4",
        "temp_delta_2m",
        "light_on_flag",
        "label",
    ]
    out_path.parent.mkdir(parents=True, exist_ok=True)
    labeled[export_cols].to_csv(out_path, index=False)

    tag = "[MOCK SELF-TEST — DO NOT TRAIN FINAL MODEL ON THIS]" if is_mock else "[REAL DATASET READY FOR ML TRAINING]"
    counts = labeled["label"].value_counts().to_dict()
    print(f"=== AI Dataset Preparation Complete {tag} ===")
    print(f"  Input telemetry : {input_path}")
    print(f"  Intervals CSV   : {intervals_path}")
    print(f"  Output dataset  : {out_path} ({len(labeled):,} rows, {len(export_cols)} columns)")
    print(f"  Class balance   : {counts}")
    missing_classes = sorted(VALID_LABELS - set(counts.keys()))
    if missing_classes:
        print(f"  WARNING: Missing class(es) in dataset: {missing_classes} — collect all 3 states before training!")
    return 0


def parse_args() -> argparse.Namespace:
    base = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description="Build ML-ready AI training CSV from real logs + ground-truth intervals.")
    parser.add_argument("--mock", action="store_true", help="Self-test script on data/mock/ -> output_mock/")
    parser.add_argument("--input", type=Path, default=base / "data/real/firebase_export_real.json",
                        help="Path to Firebase JSON export or Gateway Serial CSV (default: data/real/firebase_export_real.json)")
    parser.add_argument("--intervals", type=Path, default=base / "data/real/ai_ground_truth_intervals.csv",
                        help="Path to ground-truth intervals CSV (start_time,end_time,label)")
    parser.add_argument("--out", type=Path, default=base / "data/real/ai_training_dataset.csv",
                        help="Output ML dataset CSV (default: data/real/ai_training_dataset.csv)")
    parser.add_argument("--node", type=str, default="SN01", help="Node ID to extract, or ALL (default: SN01)")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    base = Path(__file__).resolve().parent
    if args.mock:
        return run_mock_self_test(base)
    return build_dataset(args.input, args.intervals, args.out, args.node, is_mock=False)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
