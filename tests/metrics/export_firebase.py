#!/usr/bin/env python3
"""
Airtomic Real Firebase RTDB Exporter
====================================
Verified against `airtomic/src/gateway/firebase_cloud.cpp` and `firebase/database.rules.json`:
  - Auth endpoint : `https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword`
  - Read paths    : `/nodes` (latest per node_id) and `/history` (`/history/<node_id>/<historyId>`)
  - Telemetry keys: `gw, node_id, seq, temp*, hum*, vib, dist, light_raw*, pir*, rssi, state, conf, ac, light, ts`
                    (*omitted by Gateway when sensor read is NaN or during 60s PIR warmup)

Credentials are loaded strictly from environment variables or `tests/sim_nodes/.env`.

Usage:
  # Export last 1 hour (for initial AI dataset training):
  python3 tests/metrics/export_firebase.py --since-hours 1 --out tests/metrics/data/real/firebase_export_1h.json

  # Export last 24 hours (for full Field Test evaluation):
  python3 tests/metrics/export_firebase.py --since-hours 24 --out tests/metrics/data/real/firebase_export_real.json
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
from datetime import datetime, timezone, timedelta
from pathlib import Path
from typing import Dict, List, Set

import requests

try:
    from dotenv import load_dotenv
except ImportError:
    load_dotenv = None

TZ_BKK = timezone(timedelta(hours=7))
EXPECTED_FIELDS = {"gw", "node_id", "seq", "vib", "dist", "rssi", "state", "conf", "ac", "light", "ts"}
OPTIONAL_FIELDS = {"temp", "hum", "light_raw", "pir", "lux"}


def load_creds(env_file: Path) -> Dict[str, str]:
    if load_dotenv is not None and env_file.exists():
        load_dotenv(env_file)
    return {
        "FB_DB_URL": os.environ.get("FB_DB_URL", "").strip().rstrip("/"),
        "FB_API_KEY": os.environ.get("FB_API_KEY", "").strip(),
        "FB_EMAIL": os.environ.get("FB_EMAIL", "").strip(),
        "FB_PASSWORD": os.environ.get("FB_PASSWORD", "").strip(),
    }


def sign_in(api_key: str, email: str, password: str) -> str:
    url = f"https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key={api_key}"
    resp = requests.post(
        url,
        json={"email": email, "password": password, "returnSecureToken": True},
        timeout=15,
    )
    resp.raise_for_status()
    return resp.json()["idToken"]


def fetch_json(db_url: str, path: str, token: str) -> Dict:
    url = f"{db_url}/{path.lstrip('/')}.json?auth={token}"
    resp = requests.get(url, timeout=60)
    resp.raise_for_status()
    data = resp.json()
    return data if isinstance(data, dict) else {}


def parse_args() -> argparse.Namespace:
    base = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description="Export real Airtomic telemetry from Firebase RTDB.")
    parser.add_argument(
        "--env-file",
        type=Path,
        default=base.parent / "sim_nodes/.env",
        help="Path to .env file with FB_DB_URL, FB_API_KEY, FB_EMAIL, FB_PASSWORD",
    )
    parser.add_argument(
        "--nodes",
        nargs="*",
        default=None,
        help="Optional list of node IDs to keep (e.g. --nodes SN01 SN02). Default: all nodes.",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=base / "data/real/firebase_export_real.json",
        help="Output JSON file path",
    )
    parser.add_argument(
        "--since-hours",
        type=float,
        default=0.0,
        help="Optional filter: keep only history entries within the last N hours (0 = export all)",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    creds = load_creds(args.env_file)
    missing = [k for k, v in creds.items() if not v]
    if missing:
        print(
            f"ERROR: Missing Firebase credentials: {', '.join(missing)}\n"
            f"Copy tests/sim_nodes/.env.example -> {args.env_file} and fill in your credentials.",
            file=sys.stderr,
        )
        return 2

    print("Signing in to Firebase Auth...")
    token = sign_in(creds["FB_API_KEY"], creds["FB_EMAIL"], creds["FB_PASSWORD"])

    print("Downloading /nodes and /history ...")
    nodes = fetch_json(creds["FB_DB_URL"], "nodes", token)
    history = fetch_json(creds["FB_DB_URL"], "history", token)

    allow_nodes: Set[str] = set(args.nodes) if args.nodes else set()
    cutoff_ms = int((time.time() - args.since_hours * 3600.0) * 1000) if args.since_hours > 0 else 0
    filtered_history: Dict[str, Dict] = {}
    filtered_nodes: Dict[str, Dict] = {}
    total_records = 0

    for node_id, rec in nodes.items():
        if allow_nodes and node_id not in allow_nodes:
            continue
        if isinstance(rec, dict):
            filtered_nodes[node_id] = rec

    for node_id, entries in history.items():
        if allow_nodes and node_id not in allow_nodes:
            continue
        if not isinstance(entries, dict):
            continue
        kept = {}
        ts_list: List[int] = []
        seen_fields: Set[str] = set()
        for entry_id, rec in entries.items():
            if not isinstance(rec, dict):
                continue
            ts = rec.get("ts")
            if cutoff_ms and (not isinstance(ts, (int, float)) or ts < cutoff_ms):
                continue
            kept[entry_id] = rec
            seen_fields.update(rec.keys())
            if isinstance(ts, (int, float)):
                ts_list.append(int(ts))
        if kept:
            filtered_history[node_id] = kept
            total_records += len(kept)
            missing_core = sorted(EXPECTED_FIELDS - seen_fields)
            warn = f" [MISSING CORE: {','.join(missing_core)}]" if missing_core else ""
            if ts_list:
                t_min = datetime.fromtimestamp(min(ts_list) / 1000, TZ_BKK).strftime("%Y-%m-%d %H:%M:%S")
                t_max = datetime.fromtimestamp(max(ts_list) / 1000, TZ_BKK).strftime("%Y-%m-%d %H:%M:%S")
                span_h = (max(ts_list) - min(ts_list)) / 3_600_000.0
                print(f"  - {node_id}: {len(kept):,} records ({t_min} -> {t_max}, {span_h:.2f} h) | fields={sorted(seen_fields)}{warn}")
            else:
                print(f"  - {node_id}: {len(kept):,} records | fields={sorted(seen_fields)}{warn}")

    payload = {
        "_exported_at": datetime.now(TZ_BKK).isoformat(),
        "_mock_data": False,
        "nodes": filtered_nodes,
        "history": filtered_history,
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    print(f"Saved {total_records:,} real history records -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
