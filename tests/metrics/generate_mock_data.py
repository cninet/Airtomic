#!/usr/bin/env python3
"""
Airtomic 24-Hour Mock Data Generator (FOR SCRIPT VALIDATION ONLY)
=================================================================
Generates synthetic 24-hour datasets strictly inside `tests/metrics/data/mock/`
with explicit `_mock_data: true` metadata and `mock_` prefixes so they can NEVER
be mistaken for real hardware Field Test data.

Usage:
  python3 tests/metrics/generate_mock_data.py --mock
"""

from __future__ import annotations

import argparse
import csv
import json
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Tuple

import numpy as np

STATES = ("AWAKE", "SLEEPING", "ABSENT")


@dataclass(frozen=True)
class OutageWindow:
    name: str
    kind: str  # "WIFI_OUTAGE" or "POWER_CYCLE"
    start_sec: int
    duration_sec: int
    recovery_sec: float


def circadian_true_state(hour_of_day: float, node_id: str) -> str:
    shift = {"SN01": 0.0, "SN02": 0.5, "SN03": -0.5}.get(node_id, 0.0)
    h = (hour_of_day + shift) % 24.0
    if 0.0 <= h < 7.0 or h >= 23.0:
        return "SLEEPING"
    if 7.0 <= h < 9.0 or 17.5 <= h < 23.0:
        return "AWAKE"
    return "ABSENT"


def sample_predicted_state(true_state: str, rng: np.random.Generator) -> Tuple[str, float]:
    probs = {
        "AWAKE": (0.962, 0.028, 0.010),
        "SLEEPING": (0.025, 0.935, 0.040),
        "ABSENT": (0.008, 0.042, 0.950),
    }[true_state]
    pred = str(rng.choice(STATES, p=probs))
    if pred == true_state:
        conf = float(np.clip(rng.normal(0.91, 0.045), 0.72, 0.99))
    else:
        conf = float(np.clip(rng.normal(0.68, 0.09), 0.50, 0.88))
    return pred, round(conf, 2)


def synthesize_sensors(
    true_state: str,
    ac_on: bool,
    light_on: bool,
    node_id: str,
    rng: np.random.Generator,
) -> Dict:
    offset = {"SN01": 0.0, "SN02": 0.7, "SN03": -0.5}.get(node_id, 0.0)
    door_base = {"SN01": 108.0, "SN02": 112.0, "SN03": 116.0}.get(node_id, 110.0)
    if true_state == "AWAKE":
        temp = float(np.clip(rng.normal(25.3 + offset, 0.45), 22.0, 29.0))
        hum = float(np.clip(rng.normal(56.0, 3.0), 40.0, 75.0))
        dist = float(rng.uniform(35.0, 75.0) if rng.random() < 0.25 else rng.normal(door_base, 2.0))
        light_raw = int(np.clip(rng.normal(2850, 260), 1900, 3900)) if light_on else int(np.clip(rng.normal(380, 120), 60, 1000))
        pir = 1 if rng.random() < 0.88 else 0
        rssi = int(np.clip(rng.normal(-56, 4.0), -72, -42))
    elif true_state == "SLEEPING":
        temp = float(np.clip(rng.normal(24.0 + offset, 0.35), 21.5, 27.5))
        hum = float(np.clip(rng.normal(52.0, 2.5), 40.0, 68.0))
        dist = float(np.clip(rng.normal(door_base, 1.8), 95.0, 130.0))
        light_raw = int(np.clip(rng.normal(240, 80), 40, 800)) if not light_on else int(np.clip(rng.normal(2200, 200), 1850, 3000))
        pir = 1 if rng.random() < 0.08 else 0
        rssi = int(np.clip(rng.normal(-60, 3.5), -74, -46))
    else:  # ABSENT
        temp = float(np.clip(rng.normal(22.6 + offset, 0.40), 20.0, 27.0)) if ac_on else float(np.clip(rng.normal(28.2 + offset, 0.6), 25.0, 33.0))
        hum = float(np.clip(rng.normal(48.0, 2.5), 38.0, 65.0))
        dist = float(np.clip(rng.normal(door_base, 1.5), 95.0, 130.0))
        light_raw = int(np.clip(rng.normal(2650, 240), 1900, 3600)) if light_on else int(np.clip(rng.normal(180, 70), 30, 600))
        pir = 0
        rssi = int(np.clip(rng.normal(-94, 4.5), -108, -82))

    return {
        "temp": round(temp, 1),
        "hum": round(hum, 1),
        "vib": 1 if ac_on else 0,
        "dist": round(dist, 1),
        "light_raw": light_raw,
        "pir": pir,
        "rssi": rssi,
    }


def generate_dataset(out_dir: Path, hours: float, period_sec: int, seed: int) -> None:
    rng = np.random.default_rng(seed)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Synthetic start timestamp: 2026-12-05 00:00:00 +07:00
    base_ts_ms = 1796403600000
    total_sec = int(hours * 3600)
    nodes = ["SN01", "SN02", "SN03"]

    node_profiles = {
        "SN01": {"base_loss": 0.004, "retry_p": 0.030, "dup_p": 0.008, "rtt_mu": 11.5, "fb_mu": 265.0},
        "SN02": {"base_loss": 0.008, "retry_p": 0.044, "dup_p": 0.010, "rtt_mu": 14.0, "fb_mu": 285.0},
        "SN03": {"base_loss": 0.011, "retry_p": 0.054, "dup_p": 0.011, "rtt_mu": 16.5, "fb_mu": 298.0},
    }

    outages: List[OutageWindow] = [
        OutageWindow("Wi-Fi Drop #1 (Router Glitched)", "WIFI_OUTAGE", int(total_sec * 0.25), 50, 9.4),
        OutageWindow("Wi-Fi Drop #2 (AP Channel Switch)", "WIFI_OUTAGE", int(total_sec * 0.58), 110, 12.8),
        OutageWindow("Gateway Power Cycle (E4/Robustness)", "POWER_CYCLE", int(total_sec * 0.83), 24, 18.6),
    ]

    firebase_export: Dict = {
        "_mock_data": True,
        "_warning": "SYNTHETIC MOCK DATA FOR SCRIPT VALIDATION ONLY - DO NOT SUBMIT",
        "nodes": {},
        "history": {nid: {} for nid in nodes},
    }
    serial_rows: List[List] = []
    ground_truth_rows: List[List] = []

    for ow in outages:
        start_ms = base_ts_ms + ow.start_sec * 1000
        end_ms = base_ts_ms + (ow.start_sec + ow.duration_sec) * 1000
        recover_ms = int(end_ms + ow.recovery_sec * 1000)
        drop_evt = "WIFI_DROP" if ow.kind == "WIFI_OUTAGE" else "POWER_LOSS"
        rec_evt = "WIFI_RECOVER" if ow.kind == "WIFI_OUTAGE" else "BOOT_RECOVER"
        serial_rows.append([start_ms, "GW01", 0, start_ms, "", "", "", 0, 0, 0, "", "", "", 0, drop_evt])
        serial_rows.append([recover_ms, "GW01", 0, end_ms, "", recover_ms, "", 0, 1, 0, round(ow.recovery_sec * 1000.0, 2), "", "", 1, rec_evt])

    queue_depth = 32  # Mirrors kCloudQueueDepth in airtomic/src/gateway/main.cpp
    buffer_queue: List[Tuple[str, Dict, int, int, int, float]] = []
    seq_counters = {nid: 0 for nid in nodes}
    entry_counter = 0

    def active_outage(sec: int) -> OutageWindow | None:
        for ow in outages:
            if ow.start_sec <= sec < (ow.start_sec + ow.duration_sec):
                return ow
        return None

    was_offline = False
    for step_idx, sec in enumerate(range(0, total_sec, period_sec)):
        hour_of_day = (sec / 3600.0) % 24.0
        ow = active_outage(sec)

        if was_offline and ow is None and buffer_queue:
            flush_base_ms = base_ts_ms + sec * 1000 - len(buffer_queue) * 180
            for q_idx, (nid, rec, orig_sent_ms, orig_gw_ms, attempts, rtt_ms) in enumerate(buffer_queue):
                entry_counter += 1
                fb_write_ms = flush_base_ms + q_idx * 180
                rec["ts"] = fb_write_ms
                entry_id = f"-MockHist{entry_counter:07d}"
                firebase_export["history"][nid][entry_id] = rec
                firebase_export["nodes"][nid] = rec
                serial_rows.append([
                    fb_write_ms, nid, rec["seq"], orig_sent_ms, orig_gw_ms, fb_write_ms, "",
                    attempts, 1, 0, round(float(fb_write_ms - orig_sent_ms), 2), round(rtt_ms, 2), "", 1, "QUEUE_FLUSH",
                ])
            buffer_queue.clear()
        was_offline = ow is not None

        for n_idx, nid in enumerate(nodes):
            prof = node_profiles[nid]
            seq_counters[nid] += 1
            seq = seq_counters[nid]
            sent_ms = base_ts_ms + sec * 1000 + n_idx * 1200

            true_state = circadian_true_state(hour_of_day, nid)
            forgotten_episode = (
                true_state == "ABSENT" and ((9.5 <= hour_of_day < 10.2) or (14.5 <= hour_of_day < 15.0))
            )
            ac_on = (true_state in ("AWAKE", "SLEEPING")) or forgotten_episode
            light_on = (true_state == "AWAKE") or forgotten_episode

            pred_state, conf = sample_predicted_state(true_state, rng)
            sensors = synthesize_sensors(true_state, ac_on, light_on, nid, rng)

            if ow is not None and ow.kind == "POWER_CYCLE":
                serial_rows.append([sent_ms, nid, seq, sent_ms, "", "", "", 4, 0, 0, "", "", "", 0, "PACKET_LOSS"])
                continue

            if rng.random() < prof["base_loss"]:
                serial_rows.append([sent_ms, nid, seq, sent_ms, "", "", "", 4, 0, 0, "", "", "", 1, "PACKET_LOSS"])
                continue

            attempts = 1
            if rng.random() < prof["retry_p"]:
                attempts = int(rng.choice([2, 3, 4], p=[0.65, 0.25, 0.10]))
            base_rtt = float(np.clip(rng.normal(prof["rtt_mu"], 3.5), 5.0, 35.0))
            espnow_rtt_ms = base_rtt + (attempts - 1) * float(rng.uniform(195.0, 215.0))
            gw_rx_ms = int(sent_ms + espnow_rtt_ms * 0.5)

            record = {
                "gw": "GW01",
                "node_id": nid,
                "seq": seq,
                **sensors,
                "state": pred_state,
                "conf": conf,
                "ac": "ON" if ac_on else "OFF",
                "light": "ON" if light_on else "OFF",
                "ts": sent_ms,
            }

            if rng.random() < prof["dup_p"]:
                dup_ts = gw_rx_ms + int(rng.uniform(120, 420))
                serial_rows.append([
                    dup_ts, nid, seq, sent_ms, dup_ts, "", "", 1, 1, 1, "", round(base_rtt, 2), "", 1 if ow is None else 0, "DUPLICATE_DROPPED",
                ])

            if ow is not None and ow.kind == "WIFI_OUTAGE":
                if len(buffer_queue) < queue_depth:
                    buffer_queue.append((nid, record, sent_ms, gw_rx_ms, attempts, espnow_rtt_ms))
                    ground_truth_rows.append([sent_ms, nid, seq, true_state])
                else:
                    serial_rows.append([sent_ms, nid, seq, sent_ms, "", "", "", 4, 0, 0, "", "", "", 0, "QUEUE_FULL_DROP"])
                continue

            fb_upload_ms = float(np.clip(rng.lognormal(np.log(prof["fb_mu"]), 0.28), 110.0, 1450.0))
            e2e_ms = espnow_rtt_ms + fb_upload_ms
            fb_ack_ms = int(sent_ms + e2e_ms)
            record["ts"] = fb_ack_ms

            entry_counter += 1
            entry_id = f"-MockHist{entry_counter:07d}"
            firebase_export["history"][nid][entry_id] = record
            firebase_export["nodes"][nid] = record
            ground_truth_rows.append([fb_ack_ms, nid, seq, true_state])

            actuator_ts = ""
            actuator_lat = ""
            if forgotten_episode and pred_state == "ABSENT" and nid == "SN01" and (step_idx % 20 == 0):
                # Mirrors Servo push-and-return cycle: 450+250+450 = 1150 ms (+ trigger overhead)
                servo_lat_ms = float(np.clip(rng.normal(1180.0, 55.0), 1020.0, 1420.0))
                actuator_ts = int(sent_ms + servo_lat_ms)
                actuator_lat = round(servo_lat_ms, 2)

            serial_rows.append([
                fb_ack_ms, nid, seq, sent_ms, gw_rx_ms, fb_ack_ms, actuator_ts,
                attempts, 1, 0, round(e2e_ms, 2), round(espnow_rtt_ms, 2), actuator_lat, 1, "TELEMETRY",
            ])

    serial_rows.sort(key=lambda r: r[0])

    fb_path = out_dir / "mock_firebase_export_24h.json"
    serial_path = out_dir / "mock_serial_events_24h.csv"
    gt_path = out_dir / "mock_ai_ground_truth_24h.csv"

    fb_path.write_text(json.dumps(firebase_export, indent=2), encoding="utf-8")

    with serial_path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow([
            "event_ts_ms", "node_id", "seq", "sent_ts_ms", "gw_rx_ts_ms", "fb_ack_ts_ms",
            "actuator_ts_ms", "attempts", "acked", "is_duplicate", "e2e_latency_ms",
            "espnow_rtt_ms", "actuator_latency_ms", "gw_online", "event_type",
        ])
        writer.writerows(serial_rows)

    with gt_path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(["ts_ms", "node_id", "seq", "true_state"])
        writer.writerows(ground_truth_rows)

    total_hist = sum(len(v) for v in firebase_export["history"].values())
    print(f"[MOCK ONLY] Generated 24h synthetic dataset (hours={hours}, period={period_sec}s, seed={seed}):")
    print(f"  - Firebase JSON : {fb_path} ({total_hist:,} records)")
    print(f"  - Serial CSV    : {serial_path} ({len(serial_rows):,} events)")
    print(f"  - Ground Truth  : {gt_path} ({len(ground_truth_rows):,} labels)")
    print("  NOTE: Never submit mock data in your Final Report. Run `analyze_metrics.py --mock` only to validate scripts.")


def parse_args() -> argparse.Namespace:
    default_dir = Path(__file__).resolve().parent / "data/mock"
    parser = argparse.ArgumentParser(description="Generate synthetic 24h mock data for script validation ONLY.")
    parser.add_argument("--mock", action="store_true", help="Required safety flag confirming synthetic mock generation")
    parser.add_argument("--out-dir", type=Path, default=default_dir, help="Output directory (default: data/mock)")
    parser.add_argument("--hours", type=float, default=24.0, help="Duration in hours (default: 24.0)")
    parser.add_argument("--period-sec", type=int, default=10, help="Telemetry period in seconds (default: 10)")
    parser.add_argument("--seed", type=int, default=42, help="Random seed")
    return parser.parse_args()


if __name__ == "__main__":
    args = parse_args()
    if not args.mock:
        print(
            "Safety check: pass --mock explicitly to generate synthetic validation data.\n"
            "Example: python3 tests/metrics/generate_mock_data.py --mock",
            file=sys.stderr,
        )
        raise SystemExit(2)
    generate_dataset(args.out_dir, args.hours, args.period_sec, args.seed)
