#!/usr/bin/env python3
"""
Airtomic Quantitative Metrics Analyzer & Report Generator (Section IV)
======================================================================
Strictly separates REAL Field Test evaluation (default) from `--mock` script
validation so synthetic mock data can NEVER accidentally end up in the Final Report.

Computes & plots the 4 core rubric metrics with full repeatability statistics
(`n`, `mean`, `std`, `min`, `median`, `p95`, `max`):
  1. End-to-End Latency (Sensor->Gateway->Firebase/Dashboard & Sensor->Servo)
  2. Packet Delivery Rate (PDR %) & E4 Reliability (Retry count/rate, Store-and-Forward
     recovery rate after Wi-Fi outage, and Duplicate Deduplication accuracy)
  3. AI Classification Accuracy (Accuracy, Precision, Recall, Macro F1, False-Absent
     while SLEEPING, and 3x3 Confusion Matrix on Ground Truth data)
  4. System Uptime & Auto-Recovery Time (24h continuous run + Wi-Fi/power cut recovery)

Outputs:
  - 4 publication-ready 300 DPI PNG figures
  - `summary_metrics.csv`
  - `summary_metrics.md` (includes Section 5 Analysis & Comparison tables ready to
    copy-paste directly into the 10-page Final Report)

Usage:
  # REAL HARDWARE DATA (default mode; refuses mock datasets):
  python3 tests/metrics/analyze_metrics.py \
    --firebase tests/metrics/data/real/firebase_export_real.json \
    --serial tests/metrics/data/real/serial_events_real.csv \
    --ground-truth tests/metrics/data/real/ai_ground_truth_real.csv \
    --output tests/metrics/output_real

  # MOCK VALIDATION ONLY (explicit --mock flag required; stamps watermark on outputs):
  python3 tests/metrics/analyze_metrics.py --mock
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import matplotlib
matplotlib.use("Agg")
import matplotlib.dates as mdates
import matplotlib.pyplot as plt
import numpy as np
import pandas as pd
from sklearn.metrics import accuracy_score, confusion_matrix, precision_recall_fscore_support

CLASSES = ["AWAKE", "SLEEPING", "ABSENT"]

plt.rcParams.update({
    "figure.dpi": 300,
    "savefig.dpi": 300,
    "font.size": 10,
    "axes.titlesize": 11.5,
    "axes.titleweight": "bold",
    "axes.labelsize": 9.8,
    "axes.grid": True,
    "grid.alpha": 0.3,
    "grid.linestyle": "--",
    "axes.spines.top": False,
    "axes.spines.right": False,
})

NODE_COLORS = {
    "SN01": "#1b7837",  # Physical node (green)
    "SN02": "#2166ac",  # Simulated / 2nd node (blue)
    "SN03": "#d95f02",  # Simulated node (orange)
}


def describe_series(values: pd.Series) -> Dict[str, float]:
    clean = pd.to_numeric(values, errors="coerce").dropna()
    if clean.empty:
        return {"count": 0, "mean": np.nan, "median": np.nan, "std": np.nan, "min": np.nan, "max": np.nan, "p95": np.nan}
    return {
        "count": int(clean.count()),
        "mean": float(clean.mean()),
        "median": float(clean.median()),
        "std": float(clean.std(ddof=1)) if len(clean) > 1 else 0.0,
        "min": float(clean.min()),
        "max": float(clean.max()),
        "p95": float(np.percentile(clean, 95)),
    }


def detect_mock_dataset(raw_json: Dict, fb_path: Path) -> bool:
    if isinstance(raw_json, dict) and raw_json.get("_mock_data") is True:
        return True
    if "mock" in [p.lower() for p in fb_path.parts] or fb_path.name.lower().startswith("mock_"):
        return True
    hist_root = raw_json.get("history", raw_json) if isinstance(raw_json, dict) else {}
    if isinstance(hist_root, dict):
        for entries in hist_root.values():
            if isinstance(entries, dict):
                for entry_id in list(entries.keys())[:10]:
                    if str(entry_id).startswith("-MockHist"):
                        return True
    return False


def load_firebase_history(path: Path, allow_mock: bool) -> Tuple[pd.DataFrame, bool]:
    if not path.exists():
        raise FileNotFoundError(
            f"Firebase export not found: {path}\n"
            f"Collect real data with `python3 tests/metrics/export_firebase.py` "
            f"or run script validation with `--mock`."
        )
    raw = json.loads(path.read_text(encoding="utf-8"))
    is_mock = detect_mock_dataset(raw, path)
    if is_mock and not allow_mock:
        raise RuntimeError(
            f"SAFETY BLOCK: Detected synthetic MOCK DATA in {path} while running in REAL mode!\n"
            f"Refusing to generate report tables from mock data. Provide a real Firebase export "
            f"(e.g. tests/metrics/data/real/firebase_export_real.json), or pass `--mock` solely to validate scripts."
        )

    hist_root = raw.get("history", raw) if isinstance(raw, dict) else {}
    rows: List[Dict] = []
    for node_key, entries in hist_root.items():
        if not isinstance(entries, dict):
            continue
        for entry_id, rec in entries.items():
            if not isinstance(rec, dict):
                continue
            item = dict(rec)
            item.setdefault("node_id", node_key)
            item["_entry_id"] = entry_id
            # Unify LDR `light_raw` and BH1750 `lux` for plotting
            if "light_val" not in item:
                if "light_raw" in item:
                    item["light_val"] = item["light_raw"]
                    item["_light_unit"] = "ADC (0-4095)"
                elif "lux" in item:
                    item["light_val"] = item["lux"]
                    item["_light_unit"] = "Lux"
            rows.append(item)

    if not rows:
        raise ValueError(f"No history records found in {path}")
    df = pd.DataFrame(rows)
    df["seq"] = pd.to_numeric(df["seq"], errors="coerce")
    df["ts"] = pd.to_numeric(df["ts"], errors="coerce")
    df = df.dropna(subset=["seq", "ts"]).copy()
    df["seq"] = df["seq"].astype(int)
    df["ts"] = df["ts"].astype(np.int64)
    df["dt"] = pd.to_datetime(df["ts"], unit="ms", utc=True).dt.tz_convert("Asia/Bangkok")
    df = df.sort_values(["node_id", "ts", "seq"]).reset_index(drop=True)
    return df, is_mock


def load_serial_log(path: Optional[Path]) -> Optional[pd.DataFrame]:
    if path is None or not path.exists():
        return None
    lines = path.read_text(encoding="utf-8", errors="ignore").splitlines()
    if not lines:
        return None
    if lines[0].startswith("SIM_LOG,") or any(l.startswith("SIM_LOG,") for l in lines[:5]):
        parsed = []
        for line in lines:
            if not line.startswith("SIM_LOG,"):
                continue
            parts = line.strip().split(",")
            if len(parts) < 13:
                continue
            parsed.append({
                "event_ts_ms": int(parts[1]),
                "node_id": parts[2],
                "seq": int(parts[3]),
                "attempts": int(parts[5]),
                "acked": int(parts[6]),
                "espnow_rtt_ms": float(parts[7]),
                "is_duplicate": 1 if parts[8] == "DUPLICATE_SEQ" else 0,
                "e2e_latency_ms": np.nan,
                "actuator_latency_ms": np.nan,
                "gw_online": 1,
                "event_type": "DUPLICATE_DROPPED" if parts[8] == "DUPLICATE_SEQ" else ("PACKET_LOSS" if int(parts[6]) == 0 else "ESPNOW_TX"),
            })
        return pd.DataFrame(parsed) if parsed else None
    return pd.read_csv(path)


def compute_pdr_metrics(fb_df: pd.DataFrame, serial_df: Optional[pd.DataFrame]) -> Tuple[pd.DataFrame, pd.DataFrame, Dict]:
    """Compute per-node & overall PDR (%), retry count/rate, Store-and-Forward recovery, and Dedup accuracy."""
    summary_rows = []
    hourly_rows = []
    total_retries_all = 0
    total_flushed_all = 0
    total_qfull_all = 0

    for node_id, grp in fb_df.groupby("node_id"):
        grp = grp.sort_values("ts")
        unique_seqs = grp["seq"].drop_duplicates()
        received_unique = int(len(unique_seqs))
        duplicates_in_db = int(len(grp) - received_unique)

        seq_vals = grp["seq"].to_numpy()
        segments: List[List[int]] = [[int(seq_vals[0])]]
        seg_max = int(seq_vals[0])
        for raw_s in seq_vals[1:]:
            s = int(raw_s)
            if (seg_max - s) > 50 and s <= 25:
                segments.append([s])
                seg_max = s
            else:
                segments[-1].append(s)
                if s > seg_max:
                    seg_max = s
        expected = max(sum((max(seg) - min(seg) + 1) for seg in segments), received_unique)
        missing = max(0, expected - received_unique)
        pdr_pct = (100.0 * received_unique / expected) if expected > 0 else np.nan

        retry_count = 0
        retry_rate = np.nan
        dup_dropped = 0
        dedup_acc = np.nan
        flushed = 0
        qfull_drops = 0

        if serial_df is not None and not serial_df.empty:
            s_node = serial_df[serial_df["node_id"] == node_id]
            tx_events = s_node[s_node["event_type"].isin(["TELEMETRY", "ESPNOW_TX", "QUEUE_FLUSH", "PACKET_LOSS", "QUEUE_FULL_DROP"])]
            if not tx_events.empty and "attempts" in tx_events.columns:
                att = pd.to_numeric(tx_events["attempts"], errors="coerce").fillna(1)
                retried_pkts = int((att > 1).sum())
                retry_count = int((att - 1).clip(lower=0).sum())
                retry_rate = 100.0 * float(retried_pkts) / len(tx_events)
            dup_dropped = int((s_node["event_type"] == "DUPLICATE_DROPPED").sum())
            total_dups = dup_dropped + duplicates_in_db
            if total_dups > 0:
                dedup_acc = 100.0 * dup_dropped / total_dups
            flushed = int((s_node["event_type"] == "QUEUE_FLUSH").sum())
            qfull_drops = int((s_node["event_type"] == "QUEUE_FULL_DROP").sum())

        total_retries_all += retry_count
        total_flushed_all += flushed
        total_qfull_all += qfull_drops

        grp = grp.copy()
        grp["hour_bin"] = ((grp["ts"] - fb_df["ts"].min()) // 3600_000).astype(int)
        for h_bin, h_grp in grp.groupby("hour_bin"):
            h_seqs = h_grp["seq"].drop_duplicates()
            if len(h_seqs) < 2:
                continue
            h_exp = int(h_seqs.max() - h_seqs.min() + 1)
            if h_exp <= 0 or h_exp > len(h_seqs) * 5:
                continue
            hourly_rows.append({
                "node_id": node_id,
                "hour_bin": int(h_bin),
                "pdr_pct": min(100.0, 100.0 * len(h_seqs) / h_exp),
            })

        summary_rows.append({
            "node_id": node_id,
            "expected_packets": int(expected),
            "received_unique": received_unique,
            "missing_packets": int(missing),
            "pdr_pct": pdr_pct,
            "retry_count": retry_count,
            "retry_rate_pct": retry_rate,
            "flushed_after_outage": flushed,
            "dup_dropped_by_gw": dup_dropped,
            "dup_leaked_to_db": duplicates_in_db,
            "dedup_accuracy_pct": dedup_acc,
        })

    # Include gateway-level QUEUE_FULL_DROP events logged under node_id == "GW01"
    if serial_df is not None and not serial_df.empty:
        gw_qfull = int(((serial_df["node_id"] == "GW01") & (serial_df["event_type"] == "QUEUE_FULL_DROP")).sum())
        total_qfull_all += gw_qfull

    pdr_df = pd.DataFrame(summary_rows)
    hourly_df = pd.DataFrame(hourly_rows)

    tot_exp = int(pdr_df["expected_packets"].sum())
    tot_rx = int(pdr_df["received_unique"].sum())
    tot_miss = int(pdr_df["missing_packets"].sum())
    tot_dup_drop = int(pdr_df["dup_dropped_by_gw"].sum())
    tot_dup_leak = int(pdr_df["dup_leaked_to_db"].sum())
    overall = {
        "node_id": "OVERALL",
        "expected_packets": tot_exp,
        "received_unique": tot_rx,
        "missing_packets": tot_miss,
        "pdr_pct": 100.0 * tot_rx / tot_exp if tot_exp > 0 else np.nan,
        "retry_count": total_retries_all,
        "retry_rate_pct": float(pdr_df["retry_rate_pct"].mean(skipna=True)),
        "flushed_after_outage": total_flushed_all,
        "dup_dropped_by_gw": tot_dup_drop,
        "dup_leaked_to_db": tot_dup_leak,
        "dedup_accuracy_pct": (100.0 * tot_dup_drop / (tot_dup_drop + tot_dup_leak)) if (tot_dup_drop + tot_dup_leak) > 0 else np.nan,
    }
    pdr_df = pd.concat([pdr_df, pd.DataFrame([overall])], ignore_index=True)

    sf_total = total_flushed_all + total_qfull_all
    e4_summary = {
        "total_retries": total_retries_all,
        "store_forward_flushed": total_flushed_all,
        "store_forward_overflow_drops": total_qfull_all,
        "store_forward_recovery_pct": (100.0 * total_flushed_all / sf_total) if sf_total > 0 else np.nan,
    }
    return pdr_df, hourly_df, e4_summary


def compute_uptime_and_recovery(
    fb_df: pd.DataFrame, serial_df: Optional[pd.DataFrame], period_sec: float
) -> Tuple[Dict, pd.DataFrame]:
    t_start_ms = int(fb_df["ts"].min())
    t_end_ms = int(fb_df["ts"].max())
    total_sec = max(1.0, (t_end_ms - t_start_ms) / 1000.0)

    outages: List[Dict] = []
    buffered_flushed = 0

    if serial_df is not None and not serial_df.empty and "event_type" in serial_df.columns:
        buffered_flushed = int((serial_df["event_type"] == "QUEUE_FLUSH").sum())
        drops = serial_df[serial_df["event_type"].isin(["WIFI_DROP", "POWER_LOSS"])].sort_values("event_ts_ms")
        recovers = serial_df[serial_df["event_type"].isin(["WIFI_RECOVER", "BOOT_RECOVER"])].sort_values("event_ts_ms")

        rec_iter = list(recovers.to_dict("records"))
        used_rec = set()
        for _, drow in drops.iterrows():
            d_ts = int(drow["event_ts_ms"])
            matched = None
            for idx, rrow in enumerate(rec_iter):
                if idx in used_rec:
                    continue
                if int(rrow["event_ts_ms"]) > d_ts:
                    matched = (idx, rrow)
                    break
            if matched is not None:
                idx, rrow = matched
                used_rec.add(idx)
                r_ts = int(rrow["event_ts_ms"])
                downtime_s = (r_ts - d_ts) / 1000.0
                rec_lat_ms = pd.to_numeric(rrow.get("e2e_latency_ms", np.nan), errors="coerce")
                rec_time_s = float(rec_lat_ms) / 1000.0 if pd.notna(rec_lat_ms) else downtime_s
                outages.append({
                    "event_kind": str(drow["event_type"]),
                    "start_ts_ms": d_ts,
                    "end_ts_ms": r_ts,
                    "downtime_sec": downtime_s,
                    "recovery_sec": rec_time_s,
                })

    if not outages:
        all_ts = np.sort(fb_df["ts"].unique())
        gap_threshold_ms = max(35_000, int(period_sec * 3500))
        diffs = np.diff(all_ts)
        for idx in np.where(diffs > gap_threshold_ms)[0]:
            d_ts = int(all_ts[idx])
            r_ts = int(all_ts[idx + 1])
            dt_s = (r_ts - d_ts) / 1000.0
            outages.append({
                "event_kind": "INFERRED_GAP",
                "start_ts_ms": d_ts,
                "end_ts_ms": r_ts,
                "downtime_sec": dt_s,
                "recovery_sec": dt_s,
            })

    outage_df = pd.DataFrame(outages)
    total_downtime_sec = float(outage_df["downtime_sec"].sum()) if not outage_df.empty else 0.0
    uptime_pct = max(0.0, 100.0 * (1.0 - total_downtime_sec / total_sec))
    rec_stats = describe_series(outage_df["recovery_sec"]) if not outage_df.empty else describe_series(pd.Series(dtype=float))

    summary = {
        "duration_hours": total_sec / 3600.0,
        "uptime_pct": uptime_pct,
        "total_downtime_sec": total_downtime_sec,
        "outage_count": len(outage_df),
        "buffered_flushed_packets": buffered_flushed,
        "recovery_stats": rec_stats,
    }
    return summary, outage_df


def compute_ai_metrics(fb_df: pd.DataFrame, gt_path: Optional[Path]) -> Optional[Dict]:
    """
    Supports two Ground Truth CSV formats:
      Format A (per-sample):  node_id,seq,true_state
      Format B (time-window): start_time,end_time,node_id,true_state
        (ISO timestamps in local +07:00 or UTC, e.g. '2026-12-05 08:00:00')
    """
    if gt_path is None or not gt_path.exists() or "state" not in fb_df.columns:
        return None
    gt_df = pd.read_csv(gt_path)

    if {"node_id", "seq", "true_state"}.issubset(gt_df.columns):
        merged = pd.merge(
            fb_df[["node_id", "seq", "state"]].drop_duplicates(subset=["node_id", "seq"]),
            gt_df[["node_id", "seq", "true_state"]].drop_duplicates(subset=["node_id", "seq"]),
            on=["node_id", "seq"],
            how="inner",
        )
    elif {"start_time", "end_time"}.issubset(gt_df.columns) and (
        "true_state" in gt_df.columns or "label" in gt_df.columns
    ):
        lbl_col = "true_state" if "true_state" in gt_df.columns else "label"
        rows = []
        for _, iv in gt_df.iterrows():
            s_dt = pd.to_datetime(iv["start_time"])
            e_dt = pd.to_datetime(iv["end_time"])
            if s_dt.tzinfo is None:
                s_dt = s_dt.tz_localize("Asia/Bangkok")
            if e_dt.tzinfo is None:
                e_dt = e_dt.tz_localize("Asia/Bangkok")
            mask = (fb_df["dt"] >= s_dt) & (fb_df["dt"] <= e_dt)
            if "node_id" in gt_df.columns and pd.notna(iv["node_id"]) and str(iv["node_id"]).strip():
                mask &= fb_df["node_id"] == str(iv["node_id"]).strip()
            else:
                # Default to physical room node SN01 when node_id column is omitted
                mask &= fb_df["node_id"] == "SN01"
            sub = fb_df[mask]
            if not sub.empty:
                tmp = sub[["node_id", "seq", "state"]].copy()
                tmp["true_state"] = str(iv[lbl_col]).strip().upper()
                rows.append(tmp)
        merged = pd.concat(rows, ignore_index=True) if rows else pd.DataFrame()
    else:
        return None

    if merged.empty:
        return None
    merged = merged[merged["state"].isin(CLASSES) & merged["true_state"].isin(CLASSES)]
    if merged.empty:
        return None

    y_true = merged["true_state"].to_numpy()
    y_pred = merged["state"].to_numpy()

    acc = float(accuracy_score(y_true, y_pred))
    prec, rec, f1, sup = precision_recall_fscore_support(y_true, y_pred, labels=CLASSES, zero_division=0)
    macro_p, macro_r, macro_f1, _ = precision_recall_fscore_support(y_true, y_pred, average="macro", zero_division=0)
    cm = confusion_matrix(y_true, y_pred, labels=CLASSES)

    sleeping_mask = y_true == "SLEEPING"
    false_absent_while_sleeping = (
        float(np.mean(y_pred[sleeping_mask] == "ABSENT")) if np.any(sleeping_mask) else np.nan
    )

    per_class = pd.DataFrame({
        "class": CLASSES,
        "precision": prec,
        "recall": rec,
        "f1_score": f1,
        "support": sup,
    })

    return {
        "n_samples": len(merged),
        "accuracy": acc,
        "macro_precision": float(macro_p),
        "macro_recall": float(macro_r),
        "macro_f1": float(macro_f1),
        "false_absent_while_sleeping_pct": false_absent_while_sleeping * 100.0,
        "per_class": per_class,
        "confusion_matrix": cm,
    }


def apply_mock_watermark(fig: plt.Figure, is_mock: bool) -> None:
    if is_mock:
        fig.suptitle(
            "[MOCK DATA — FOR SCRIPT VALIDATION ONLY, DO NOT SUBMIT IN REPORT]",
            color="#b91c1c",
            fontsize=10.5,
            fontweight="bold",
            y=1.02,
        )


def plot_latency(serial_df: Optional[pd.DataFrame], out_dir: Path, is_mock: bool) -> None:
    if serial_df is None or serial_df.empty:
        return
    online = serial_df[serial_df["event_type"] == "TELEMETRY"].copy()
    online["e2e_latency_ms"] = pd.to_numeric(online.get("e2e_latency_ms"), errors="coerce")
    e2e_df = online.dropna(subset=["e2e_latency_ms"])

    act_vals = pd.to_numeric(serial_df.get("actuator_latency_ms"), errors="coerce").dropna()
    if e2e_df.empty and act_vals.empty:
        return

    ncols = 3 if not act_vals.empty else 2
    fig, axes = plt.subplots(1, ncols, figsize=(5.2 * ncols, 4.4))
    if ncols == 2:
        axes = [axes[0], axes[1]]

    if not e2e_df.empty:
        vals = e2e_df["e2e_latency_ms"]
        axes[0].hist(vals, bins=40, color="#2b8cbe", edgecolor="white", alpha=0.85)
        mean_v, med_v, p95_v = vals.mean(), vals.median(), np.percentile(vals, 95)
        axes[0].axvline(mean_v, color="#e31a1c", linestyle="-", linewidth=1.7, label=f"Mean: {mean_v:.1f} ms")
        axes[0].axvline(med_v, color="#1b7837", linestyle="--", linewidth=1.5, label=f"Median: {med_v:.1f} ms")
        axes[0].axvline(p95_v, color="#ff7f00", linestyle=":", linewidth=1.8, label=f"P95: {p95_v:.1f} ms")
        axes[0].set_title(f"End-to-End Latency (n={len(vals):,})")
        axes[0].set_xlabel("Latency (ms)")
        axes[0].set_ylabel("Packet Count")
        axes[0].legend(frameon=True, fontsize=8.2)

        nodes = sorted(e2e_df["node_id"].dropna().unique())
        data_per_node = [e2e_df.loc[e2e_df["node_id"] == n, "e2e_latency_ms"].to_numpy() for n in nodes]
        bp = axes[1].boxplot(data_per_node, tick_labels=nodes, patch_artist=True, showfliers=False,
                             medianprops={"color": "#111111", "linewidth": 1.6})
        for patch, nid in zip(bp["boxes"], nodes):
            patch.set_facecolor(NODE_COLORS.get(nid, "#66c2a5"))
            patch.set_alpha(0.75)
        axes[1].axhline(1000.0, color="#cb181d", linestyle="--", linewidth=1.2, label="Target (< 1000 ms)")
        axes[1].set_title("E2E Latency by Node")
        axes[1].set_xlabel("Sensor Node ID")
        axes[1].set_ylabel("Latency (ms)")
        axes[1].legend(frameon=True, fontsize=8.2)

    if ncols == 3 and not act_vals.empty:
        axes[2].hist(act_vals, bins=min(20, max(6, len(act_vals) // 2)), color="#756bb1", edgecolor="white", alpha=0.88)
        axes[2].axvline(act_vals.mean(), color="#e31a1c", linewidth=1.6, label=f"Mean: {act_vals.mean():.1f} ms")
        axes[2].axvline(2000.0, color="#1b7837", linestyle="--", linewidth=1.3, label="Target (< 2000 ms)")
        axes[2].set_title(f"Sensor -> Servo Latency (n={len(act_vals):,})")
        axes[2].set_xlabel("Actuator Latency (ms)")
        axes[2].set_ylabel("Event Count")
        axes[2].legend(frameon=True, fontsize=8.2)

    apply_mock_watermark(fig, is_mock)
    fig.tight_layout()
    fig.savefig(out_dir / "01_latency_analysis.png", bbox_inches="tight")
    plt.close(fig)


def plot_pdr(pdr_df: pd.DataFrame, hourly_df: pd.DataFrame, e4_summary: Dict, out_dir: Path, is_mock: bool) -> None:
    node_rows = pdr_df[pdr_df["node_id"] != "OVERALL"].copy()
    if node_rows.empty:
        return

    fig, axes = plt.subplots(1, 2, figsize=(12.2, 4.6))
    nodes = node_rows["node_id"].tolist()
    colors = [NODE_COLORS.get(n, "#4daf4a") for n in nodes]

    means = node_rows["pdr_pct"].to_numpy()
    stds = []
    for n in nodes:
        h_vals = hourly_df.loc[hourly_df["node_id"] == n, "pdr_pct"] if not hourly_df.empty else pd.Series(dtype=float)
        stds.append(float(h_vals.std(ddof=1)) if len(h_vals) > 1 else 0.0)

    bars = axes[0].bar(nodes, means, yerr=stds, capsize=5, color=colors, alpha=0.88, edgecolor="#222222", linewidth=0.7)
    axes[0].axhline(95.0, color="#cb181d", linestyle="--", linewidth=1.2, label="Target (>= 95%)")
    axes[0].set_ylim(max(0, min(means) - 5), 102.2)
    axes[0].set_title("Packet Delivery Rate (PDR) per Node (+/- 1 Hourly SD)")
    axes[0].set_xlabel("Sensor Node ID")
    axes[0].set_ylabel("PDR (%)")
    for bar, val, sd in zip(bars, means, stds):
        axes[0].text(bar.get_x() + bar.get_width() / 2, val + sd + 0.15, f"{val:.2f}%", ha="center", va="bottom", fontweight="bold", fontsize=9)
    axes[0].legend(loc="lower right", frameon=True, fontsize=8.5)

    x = np.arange(len(nodes))
    w = 0.28
    retries = node_rows["retry_rate_pct"].fillna(0).to_numpy()
    flushed = node_rows["flushed_after_outage"].fillna(0).to_numpy()
    dups = node_rows["dup_dropped_by_gw"].fillna(0).to_numpy()

    ax2 = axes[1].twinx()
    b1 = axes[1].bar(x - w, retries, width=w, color="#fdae6b", edgecolor="#333333", linewidth=0.7, label="Retry Rate (%)")
    b2 = ax2.bar(x, flushed, width=w, color="#31a354", edgecolor="#333333", linewidth=0.7, label="Store-and-Forward Flushed")
    b3 = ax2.bar(x + w, dups, width=w, color="#756bb1", edgecolor="#333333", linewidth=0.7, label="Duplicates Deduplicated")
    axes[1].set_xticks(x)
    axes[1].set_xticklabels(nodes)
    sf_pct = e4_summary["store_forward_recovery_pct"]
    sf_label = f" | S&F Rec: {sf_pct:.1f}%" if pd.notna(sf_pct) else ""
    axes[1].set_title(f"E4 Reliability: Retries, Buffer Flush & Dedup{sf_label}")
    axes[1].set_xlabel("Sensor Node ID")
    axes[1].set_ylabel("Retry Rate (%)", color="#a63603")
    ax2.set_ylabel("Packet Count", color="#252525")
    ax2.grid(False)
    lines = [b1, b2, b3]
    axes[1].legend(lines, [l.get_label() for l in lines], loc="upper left", frameon=True, fontsize=8)

    apply_mock_watermark(fig, is_mock)
    fig.tight_layout()
    fig.savefig(out_dir / "02_pdr_and_e4_reliability.png", bbox_inches="tight")
    plt.close(fig)


def plot_ai_confusion(ai_res: Optional[Dict], out_dir: Path, is_mock: bool) -> None:
    if ai_res is None:
        return
    cm = ai_res["confusion_matrix"]
    row_sums = cm.sum(axis=1, keepdims=True)
    cm_pct = np.divide(cm, row_sums, out=np.zeros_like(cm, dtype=float), where=row_sums != 0) * 100.0

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(11.5, 4.6), gridspec_kw={"width_ratios": [1.25, 1.0]})

    im = ax1.imshow(cm_pct, cmap="Greens", vmin=0, vmax=100)
    ax1.set_xticks(np.arange(len(CLASSES)))
    ax1.set_yticks(np.arange(len(CLASSES)))
    ax1.set_xticklabels(CLASSES)
    ax1.set_yticklabels(CLASSES)
    ax1.set_xlabel("Predicted Room State")
    ax1.set_ylabel("Ground Truth Room State")
    ax1.set_title(f"AI Confusion Matrix (Acc = {ai_res['accuracy']*100:.2f}%, n={ai_res['n_samples']:,})")
    ax1.grid(False)

    for i in range(len(CLASSES)):
        for j in range(len(CLASSES)):
            txt_color = "white" if cm_pct[i, j] > 55 else "#111111"
            ax1.text(j, i, f"{cm[i, j]:,}\n({cm_pct[i, j]:.1f}%)", ha="center", va="center", color=txt_color, fontsize=9, fontweight="bold")
    fig.colorbar(im, ax=ax1, fraction=0.046, pad=0.04, label="Row Recall (%)")

    pc = ai_res["per_class"]
    x = np.arange(len(CLASSES))
    w = 0.25
    ax2.bar(x - w, pc["precision"] * 100, width=w, label="Precision", color="#2166ac")
    ax2.bar(x, pc["recall"] * 100, width=w, label="Recall", color="#1b7837")
    ax2.bar(x + w, pc["f1_score"] * 100, width=w, label="F1-Score", color="#d95f02")
    ax2.set_xticks(x)
    ax2.set_xticklabels(CLASSES)
    ax2.set_ylim(0, 108)
    ax2.set_ylabel("Score (%)")
    ax2.set_title(f"Per-Class AI Performance (Macro F1 = {ai_res['macro_f1']*100:.2f}%)")
    ax2.legend(loc="lower right", frameon=True, fontsize=8.5)

    apply_mock_watermark(fig, is_mock)
    fig.tight_layout()
    fig.savefig(out_dir / "03_ai_confusion_matrix.png", bbox_inches="tight")
    plt.close(fig)


def plot_uptime_and_recovery(fb_df: pd.DataFrame, outage_df: pd.DataFrame, uptime_summary: Dict, out_dir: Path, is_mock: bool) -> None:
    sn1 = fb_df[fb_df["node_id"] == "SN01"].copy()
    if sn1.empty:
        sn1 = fb_df[fb_df["node_id"] == fb_df["node_id"].iloc[0]].copy()
    sn1 = sn1.set_index("dt").sort_index()

    has_temp = "temp" in sn1.columns and pd.to_numeric(sn1["temp"], errors="coerce").notna().any()
    has_light = "light_val" in sn1.columns and pd.to_numeric(sn1["light_val"], errors="coerce").notna().any()
    light_unit = str(sn1["_light_unit"].dropna().iloc[0]) if "_light_unit" in sn1.columns and sn1["_light_unit"].notna().any() else "ADC/Lux"

    fig = plt.figure(figsize=(13.0, 5.8))
    gs = fig.add_gridspec(2, 2, width_ratios=[1.85, 1.0], hspace=0.28, wspace=0.28)
    ax1 = fig.add_subplot(gs[0, 0])
    ax2 = fig.add_subplot(gs[1, 0], sharex=ax1)
    ax_rec = fig.add_subplot(gs[:, 1])

    pkt_counts = fb_df.set_index("dt").resample("5min")["seq"].count()
    if has_temp:
        res_t = pd.to_numeric(sn1["temp"], errors="coerce").resample("5min").mean()
        ax1.plot(res_t.index, res_t.values, color="#d95f02", linewidth=1.5, label="Temp (SN01, °C)")
        ax1.set_ylabel("Temp (°C)")
    else:
        ax1.plot(pkt_counts.index, pkt_counts.values, color="#1b7837", linewidth=1.5, label="Packets / 5 min")
        ax1.set_ylabel("Packets / 5 min")
    ax1.set_title(f"24h Field Test Timeline (Uptime = {uptime_summary['uptime_pct']:.3f}%)")

    if has_light:
        res_l = pd.to_numeric(sn1["light_val"], errors="coerce").resample("5min").mean()
        ax2.plot(res_l.index, res_l.values, color="#2166ac", linewidth=1.4, label=f"Light ({light_unit})")
        ax2.set_ylabel(f"Light ({light_unit})", color="#2166ac")
        ax2_r = ax2.twinx()
        ax2_r.fill_between(pkt_counts.index, pkt_counts.values, color="#74c476", alpha=0.28, label="All-Node Pkts / 5 min")
        ax2_r.set_ylabel("Pkts / 5 min", color="#1b7837")
        ax2_r.grid(False)
    else:
        ax2.fill_between(pkt_counts.index, pkt_counts.values, color="#74c476", alpha=0.45, label="All-Node Pkts / 5 min")
        ax2.set_ylabel("Pkts / 5 min")
        ax2_r = None

    if not outage_df.empty:
        for _, row in outage_df.iterrows():
            s_dt = pd.to_datetime(row["start_ts_ms"], unit="ms", utc=True).tz_convert("Asia/Bangkok")
            e_dt = pd.to_datetime(row["end_ts_ms"], unit="ms", utc=True).tz_convert("Asia/Bangkok")
            color = "#e31a1c" if "POWER" in str(row["event_kind"]) else "#ff7f00"
            for ax in (ax1, ax2):
                ax.axvspan(s_dt, e_dt, color=color, alpha=0.22)

    ax1.legend(loc="lower left", frameon=True, fontsize=8)
    h2, l2 = ax2.get_legend_handles_labels()
    if ax2_r is not None:
        h2r, l2r = ax2_r.get_legend_handles_labels()
        ax2.legend(h2 + h2r, l2 + l2r, loc="lower left", frameon=True, fontsize=8)
    else:
        ax2.legend(loc="lower left", frameon=True, fontsize=8)
    ax2.set_xlabel("Local Time (Asia/Bangkok)")
    ax2.xaxis.set_major_formatter(mdates.DateFormatter("%H:%M", tz=sn1.index.tz))

    # Right panel: Auto-Recovery Time comparison
    if not outage_df.empty:
        labels = [f"#{i+1}\n{k}" for i, k in enumerate(outage_df["event_kind"])]
        vals = outage_df["recovery_sec"].to_numpy()
        bar_colors = ["#cb181d" if "POWER" in str(k) else "#fe9929" for k in outage_df["event_kind"]]
        bars = ax_rec.bar(labels, vals, color=bar_colors, edgecolor="#222222", linewidth=0.7, width=0.52)
        ax_rec.axhline(30.0, color="#1b7837", linestyle="--", linewidth=1.3, label="Target (< 30 s)")
        for bar, v in zip(bars, vals):
            ax_rec.text(bar.get_x() + bar.get_width() / 2, v + 0.4, f"{v:.1f}s", ha="center", va="bottom", fontweight="bold", fontsize=8.8)
        ax_rec.set_ylim(0, max(34.0, float(vals.max()) * 1.25))
        ax_rec.legend(frameon=True, fontsize=8.2)
    else:
        ax_rec.text(0.5, 0.5, "No Outages Recorded\n(100% Continuous)", ha="center", va="center", transform=ax_rec.transAxes, fontsize=10, color="#1b7837", fontweight="bold")
    ax_rec.set_title("Auto-Recovery Time per Fault")
    ax_rec.set_ylabel("Recovery Time (s)")

    apply_mock_watermark(fig, is_mock)
    fig.savefig(out_dir / "04_uptime_and_recovery.png", bbox_inches="tight")
    plt.close(fig)


def fmt(val: float, digits: int = 2) -> str:
    if val is None or (isinstance(val, float) and np.isnan(val)):
        return "N/A"
    return f"{val:.{digits}f}"


def pass_fail(val: float, op: str, target: float) -> str:
    if val is None or (isinstance(val, float) and np.isnan(val)):
        return "Pending"
    ok = (val < target) if op == "<" else (val <= target) if op == "<=" else (val >= target)
    return "Pass" if ok else "Fail"


def export_tables(
    latency_rows: List[Dict],
    pdr_df: pd.DataFrame,
    hourly_pdr_stats: Dict[str, float],
    e4_summary: Dict,
    uptime_summary: Dict,
    outage_df: pd.DataFrame,
    ai_res: Optional[Dict],
    out_dir: Path,
    is_mock: bool,
) -> None:
    # 1. Flat CSV
    csv_rows: List[Dict] = []
    for r in latency_rows:
        csv_rows.append({"category": "Latency", **r})
    for _, r in pdr_df.iterrows():
        csv_rows.append({
            "category": "PDR_E4",
            "metric": f"PDR_{r['node_id']}",
            "unit": "%",
            "count": int(r["expected_packets"]),
            "mean": round(float(r["pdr_pct"]), 4) if pd.notna(r["pdr_pct"]) else np.nan,
            "median": np.nan, "std": np.nan, "min": np.nan, "max": np.nan, "p95": np.nan,
        })
    csv_rows.append({"category": "PDR_E4", "metric": "Hourly_PDR_Variation", "unit": "%", **hourly_pdr_stats})
    csv_rows.append({
        "category": "PDR_E4", "metric": "Store_Forward_Recovery_Rate", "unit": "%",
        "count": e4_summary["store_forward_flushed"] + e4_summary["store_forward_overflow_drops"],
        "mean": e4_summary["store_forward_recovery_pct"],
        "median": np.nan, "std": np.nan, "min": np.nan, "max": np.nan, "p95": np.nan,
    })
    csv_rows.append({
        "category": "Uptime", "metric": "System_Uptime_24h", "unit": "%",
        "count": uptime_summary["outage_count"], "mean": uptime_summary["uptime_pct"],
        "median": np.nan, "std": np.nan, "min": np.nan, "max": np.nan, "p95": np.nan,
    })
    csv_rows.append({"category": "Uptime", "metric": "Auto_Recovery_Time", "unit": "s", **uptime_summary["recovery_stats"]})
    if ai_res is not None:
        for mname, mval in [
            ("Overall_Accuracy", ai_res["accuracy"] * 100.0),
            ("Macro_Precision", ai_res["macro_precision"] * 100.0),
            ("Macro_Recall", ai_res["macro_recall"] * 100.0),
            ("Macro_F1_Score", ai_res["macro_f1"] * 100.0),
            ("False_Absent_While_Sleeping", ai_res["false_absent_while_sleeping_pct"]),
        ]:
            csv_rows.append({
                "category": "AI_Model", "metric": mname, "unit": "%",
                "count": ai_res["n_samples"], "mean": mval,
                "median": np.nan, "std": np.nan, "min": np.nan, "max": np.nan, "p95": np.nan,
            })
    pd.DataFrame(csv_rows).to_csv(out_dir / "summary_metrics.csv", index=False)

    # Helper lookups for Section 5 comparison table
    lat_map = {r["metric"]: r for r in latency_rows}
    e2e_all = lat_map.get("E2E Latency (Sensor -> Firebase, All)") or lat_map.get("Gateway -> Firebase Upload (All)")
    servo_lat = lat_map.get("Actuator Response (Sensor -> Servo)")
    overall_pdr_row = pdr_df[pdr_df["node_id"] == "OVERALL"].iloc[0]

    # 2. Report-ready Markdown
    md: List[str] = []
    if is_mock:
        md += [
            "> **[!WARNING] MOCK DATA ONLY — FOR SCRIPT VALIDATION!**",
            "> ตัวเลขด้านล่างสร้างจากข้อมูลจำลอง (`--mock`) **ห้ามนำไปใส่ในเล่มรายงานส่งอาจารย์** กรุณารันใหม่ด้วยข้อมูลจริงจากฮาร์ดแวร์ 24 ชม.",
            "",
        ]

    md += [
        "# Airtomic Quantitative Evaluation & Analysis Summary (Section IV)",
        "",
        "## 1. End-to-End & Actuator Latency (ms)",
        "",
        "| Metric | Unit | n | Mean | Std | Min | Median | P95 | Max |",
        "| --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for r in latency_rows:
        md.append(
            f"| {r['metric']} | {r['unit']} | {r['count']:,} | {fmt(r['mean'])} | {fmt(r['std'])} | "
            f"{fmt(r['min'])} | {fmt(r['median'])} | {fmt(r['p95'])} | {fmt(r['max'])} |"
        )

    md += [
        "",
        "## 2. Packet Delivery Rate (PDR) & E4 Reliability",
        "",
        "| Node ID | Expected | Received (Unique) | Missing | PDR (%) | Retries (count) | Retry Rate (%) | S&F Flushed | Dup Dropped (GW) | Dup Leaked (DB) | Dedup Acc (%) |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for _, r in pdr_df.iterrows():
        md.append(
            f"| **{r['node_id']}** | {int(r['expected_packets']):,} | {int(r['received_unique']):,} | "
            f"{int(r['missing_packets']):,} | {fmt(r['pdr_pct'])}% | {int(r['retry_count']):,} | "
            f"{fmt(r['retry_rate_pct'])}% | {int(r['flushed_after_outage']):,} | "
            f"{int(r['dup_dropped_by_gw']):,} | {int(r['dup_leaked_to_db']):,} | {fmt(r['dedup_accuracy_pct'])}% |"
        )

    md += [
        "",
        f"- **Hourly PDR Variation (`n={hourly_pdr_stats['count']}` node-hours):** "
        f"Mean = {fmt(hourly_pdr_stats['mean'])}%, Std = {fmt(hourly_pdr_stats['std'])}%, "
        f"Min = {fmt(hourly_pdr_stats['min'])}%, P95 = {fmt(hourly_pdr_stats['p95'])}%, Max = {fmt(hourly_pdr_stats['max'])}%",
        f"- **E4 Store-and-Forward Recovery Rate (after Wi-Fi outage):** "
        f"**{fmt(e4_summary['store_forward_recovery_pct'])}%** "
        f"(Flushed = {e4_summary['store_forward_flushed']:,}, Queue-Full Drops = {e4_summary['store_forward_overflow_drops']:,})",
        "",
        "## 3. AI Classification Accuracy (Ground Truth Evaluation)",
        "",
    ]
    if ai_res is None:
        md.append("> *ยังไม่ได้ระบุไฟล์ `--ground-truth` หรือยังไม่มีคอลัมน์ `state` ที่ตรงกับ Ground Truth*")
    else:
        cm = ai_res["confusion_matrix"]
        md += [
            f"- **Evaluated Samples (`n`):** {ai_res['n_samples']:,}",
            f"- **Overall Accuracy:** **{ai_res['accuracy']*100:.2f}%**",
            f"- **Macro Precision / Recall / F1:** {ai_res['macro_precision']*100:.2f}% / {ai_res['macro_recall']*100:.2f}% / **{ai_res['macro_f1']*100:.2f}%**",
            f"- **False-Absent Rate while SLEEPING (Safety KPI):** **{ai_res['false_absent_while_sleeping_pct']:.2f}%**",
            "",
            "| Room Class | Precision (%) | Recall (%) | F1-Score (%) | Support (n) |",
            "| --- | ---: | ---: | ---: | ---: |",
        ]
        for _, r in ai_res["per_class"].iterrows():
            md.append(f"| `{r['class']}` | {r['precision']*100:.2f}% | {r['recall']*100:.2f}% | {r['f1_score']*100:.2f}% | {int(r['support']):,} |")
        md += [
            "",
            "**Confusion Matrix (Rows = Ground Truth, Cols = Predicted):**",
            "",
            "| Ground Truth \\ Predicted | `AWAKE` | `SLEEPING` | `ABSENT` |",
            "| --- | ---: | ---: | ---: |",
        ]
        for i, cls in enumerate(CLASSES):
            md.append(f"| **`{cls}`** | {cm[i, 0]:,} | {cm[i, 1]:,} | {cm[i, 2]:,} |")

    rec_s = uptime_summary["recovery_stats"]
    md += [
        "",
        "## 4. System Uptime & Auto-Recovery Time (24-Hour Field Test)",
        "",
        "| Metric | Value |",
        "| --- | ---: |",
        f"| Observation Window | {uptime_summary['duration_hours']:.2f} hours |",
        f"| Effective System Uptime | **{uptime_summary['uptime_pct']:.3f}%** |",
        f"| Total Recorded Downtime | {uptime_summary['total_downtime_sec']:.1f} s |",
        f"| Fault / Outage Events (`n`) | {uptime_summary['outage_count']} |",
        f"| Auto-Recovery Time (Mean ± Std) | {fmt(rec_s['mean'])} ± {fmt(rec_s['std'])} s |",
        f"| Auto-Recovery Time (Min / Median / P95 / Max) | {fmt(rec_s['min'])} / {fmt(rec_s['median'])} / {fmt(rec_s['p95'])} / {fmt(rec_s['max'])} s |",
        "",
    ]
    if not outage_df.empty:
        md += [
            "| # | Fault Type | Downtime (s) | Auto-Recovery Time (s) |",
            "| :---: | --- | ---: | ---: |",
        ]
        for idx, row in outage_df.iterrows():
            md.append(f"| {idx + 1} | {row['event_kind']} | {row['downtime_sec']:.1f} | {row['recovery_sec']:.1f} |")
        md.append("")

    # Section 5: Report-ready Analysis & Comparison Tables (Section IV: 3/3 points)
    e2e_str = f"{fmt(e2e_all['mean'])} ± {fmt(e2e_all['std'])} ms (P95={fmt(e2e_all['p95'])}, n={e2e_all['count']:,})" if e2e_all else "Pending"
    e2e_pf = pass_fail(e2e_all["mean"], "<", 1000.0) if e2e_all else "Pending"
    srv_str = f"{fmt(servo_lat['mean'])} ± {fmt(servo_lat['std'])} ms (Max={fmt(servo_lat['max'])}, n={servo_lat['count']:,})" if servo_lat else "Pending"
    srv_pf = pass_fail(servo_lat["mean"], "<", 2000.0) if servo_lat else "Pending"
    pdr_val = float(overall_pdr_row["pdr_pct"])
    pdr_str = f"{pdr_val:.2f}% (Hourly SD={fmt(hourly_pdr_stats['std'])}%, n={int(overall_pdr_row['expected_packets']):,})"
    pdr_pf = pass_fail(pdr_val, ">=", 95.0)
    ai_acc_str = f"Acc={ai_res['accuracy']*100:.2f}%, Macro-F1={ai_res['macro_f1']*100:.2f}%, False-Absent={ai_res['false_absent_while_sleeping_pct']:.2f}% (n={ai_res['n_samples']:,})" if ai_res else "Pending"
    ai_pf = pass_fail(ai_res["accuracy"] * 100.0, ">=", 85.0) if ai_res else "Pending"
    up_str = f"{uptime_summary['uptime_pct']:.3f}% ({uptime_summary['duration_hours']:.1f} h)"
    up_pf = pass_fail(uptime_summary["uptime_pct"], ">=", 99.0)
    rec_str = f"{fmt(rec_s['mean'])} ± {fmt(rec_s['std'])} s (Max={fmt(rec_s['max'])} s, n={rec_s['count']})" if rec_s["count"] > 0 else "No outages"
    rec_pf = pass_fail(rec_s["max"], "<", 30.0) if rec_s["count"] > 0 else "Pass"

    md += [
        "## 5. Analysis & Comparison (พร้อมยกไปใส่ในรายงาน Final Report)",
        "",
        "### ตาราง 5.1: เปรียบเทียบค่าที่วัดได้จริงกับเป้าหมายโปรเจกต์ (Measured vs. Target)",
        "",
        "| ตัวชี้วัดหลัก | เป้าหมาย (Target) | ค่าที่วัดได้จริง (Mean ± Std, P95, n) | ผลประเมิน |",
        "| --- | :---: | --- | :---: |",
        f"| 1. End-to-End Latency (Sensor → Dashboard/Firebase) | `< 1,000 ms` | {e2e_str} | **{e2e_pf}** |",
        f"| 2. Actuator Response Latency (Sensor → Servo) | `< 2,000 ms` | {srv_str} | **{srv_pf}** |",
        f"| 3. Packet Delivery Rate (PDR, E4 Reliable Comms) | `>= 95.0%` | {pdr_str} | **{pdr_pf}** |",
        f"| 4. AI Occupancy Classification (3-Class) | `Acc >= 85%`, `False-Absent < 5%` | {ai_acc_str} | **{ai_pf}** |",
        f"| 5. 24-Hour Continuous System Uptime | `>= 99.0%` | {up_str} | **{up_pf}** |",
        f"| 6. Auto-Recovery Time (Wi-Fi / Power Cut) | `< 30 s` | {rec_str} | **{rec_pf}** |",
        "",
        "### ตาราง 5.2: เปรียบเทียบ Airtomic กับระบบเดิมในท้องตลาด (Baseline Comparison)",
        "",
        "| เกณฑ์เปรียบเทียบ | สวิตช์ PIR ทั่วไป (PIR-Only) | SwitchBot Bot | Smart IR Blaster | **Airtomic (ระบบของเรา)** |",
        "| --- | --- | --- | --- | --- |",
        "| **ต้นทุนโดยประมาณ/ห้อง** | ~250–500 ฿ | ~900–1,400 ฿ (+Hub ~1,200 ฿) | ~350–700 ฿ | **~700–950 ฿** (ESP32 ×2 + เซนเซอร์ + Servo ×2) |",
        "| **แยกคนนอนหลับ/นั่งนิ่ง** | ไม่ได้ (ตัดไฟผิดเมื่อนิ่ง) | ไม่มีเซนเซอร์จับคนในตัว | ไม่มีเซนเซอร์จับคนในตัว | **ทำได้ด้วย Multi-sensor Fusion + Edge AI** (3 สถานะ) |",
        "| **ยืนยันผลว่าปิดจริง (Closed-Loop)** | ไม่มี | ไม่มี (Open-loop กดแล้วไม่รู้ผล) | ไม่มี (ยิง IR แล้วไม่รู้ว่าแอร์ดับจริงไหม) | **มี Verification Loop** (ตรวจ `SW-420` + `LDR` ยืนยันปิดจริง) |",
        "| **ติดตั้งแบบไม่เจาะ/ไม่แก้สายไฟ** | ต้องเดินสายไฟใหม่ | ติดตั้งได้เลย (Non-invasive) | วางตั้งโต๊ะได้เลย (คุมไฟผนังไม่ได้) | **Non-invasive 100%** (Servo กดสวิตช์ไฟ+รีโมตแอร์เดิม) |",
        "| **ทำงานเมื่อ Wi-Fi หลุด (Offline)** | ทำงานออฟไลน์ได้ | ควบคุมระยะไกล/Automation Cloud ไม่ได้ | ควบคุมผ่านแอปไม่ได้ | **Edge AI + Store-and-Forward 32 ช่อง** ทำงานและส่งย้อนหลังได้ |",
        "| **ความเป็นส่วนตัว & Multi-node** | สูง (ไม่มีกล้อง) / Standalone | สูง / ผูกแอปค่ายเดียว | สูง / ผูกแอปค่ายเดียว | **Privacy-First (ไร้กล้อง)** + **Dashboard & Discord Alert รองรับหลายห้อง** |",
    ]

    (out_dir / "summary_metrics.md").write_text("\n".join(md) + "\n", encoding="utf-8")


def parse_args() -> argparse.Namespace:
    base = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description="Analyze Airtomic telemetry & generate Section IV charts/tables.")
    parser.add_argument("--mock", action="store_true",
                        help="Validate scripts using synthetic mock data in data/mock/ -> output_mock/ (NEVER submit!)")
    parser.add_argument("--firebase", type=Path, default=None, help="Path to Firebase RTDB JSON export")
    parser.add_argument("--serial", type=Path, default=None, help="Optional path to Serial event CSV log")
    parser.add_argument("--ground-truth", type=Path, default=None, help="Optional path to AI ground-truth CSV")
    parser.add_argument("--output", type=Path, default=None, help="Output directory for PNG charts & summary tables")
    parser.add_argument("--period-sec", type=float, default=5.0, help="Expected telemetry period in seconds (default: 5.0)")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    base = Path(__file__).resolve().parent

    if args.mock:
        fb_path = args.firebase or (base / "data/mock/mock_firebase_export_24h.json")
        serial_path = args.serial or (base / "data/mock/mock_serial_events_24h.csv")
        gt_path = args.ground_truth or (base / "data/mock/mock_ai_ground_truth_24h.csv")
        out_dir = args.output or (base / "output_mock")
    else:
        fb_path = args.firebase or (base / "data/real/firebase_export_real.json")
        serial_path = args.serial or (base / "data/real/serial_events_real.csv")
        gt_path = args.ground_truth or (base / "data/real/ai_ground_truth_real.csv")
        out_dir = args.output or (base / "output_real")

    out_dir.mkdir(parents=True, exist_ok=True)
    fb_df, is_mock = load_firebase_history(fb_path, allow_mock=args.mock)
    serial_df = load_serial_log(serial_path)

    # Metric 1: End-to-End & Actuator Latency
    latency_rows: List[Dict] = []
    if serial_df is not None and not serial_df.empty:
        telem = serial_df[serial_df["event_type"].isin(["TELEMETRY", "ESPNOW_TX"])]
        if "espnow_rtt_ms" in telem.columns:
            st = describe_series(telem["espnow_rtt_ms"])
            if st["count"] > 0:
                latency_rows.append({"metric": "ESP-NOW RTT (Sensor -> Gateway, All)", "unit": "ms", **st})
        telem_fb = serial_df[serial_df["event_type"] == "TELEMETRY"]
        if "e2e_latency_ms" in telem_fb.columns:
            st = describe_series(telem_fb["e2e_latency_ms"])
            if st["count"] > 0:
                latency_rows.append({"metric": "E2E Latency (Sensor -> Firebase, All)", "unit": "ms", **st})
                for nid in sorted(telem_fb["node_id"].dropna().unique()):
                    sub = telem_fb[telem_fb["node_id"] == nid]
                    sub_st = describe_series(sub["e2e_latency_ms"])
                    if sub_st["count"] > 0:
                        latency_rows.append({"metric": f"E2E Latency ({nid} -> Firebase)", "unit": "ms", **sub_st})
        if "actuator_latency_ms" in serial_df.columns:
            act_st = describe_series(serial_df["actuator_latency_ms"])
            if act_st["count"] > 0:
                latency_rows.append({"metric": "Actuator Response (Sensor -> Servo)", "unit": "ms", **act_st})
    if not latency_rows:
        for nid, grp in fb_df.groupby("node_id"):
            deltas = grp["ts"].diff().dropna()
            deltas = deltas[(deltas > 0) & (deltas < args.period_sec * 3000)]
            latency_rows.append({"metric": f"Firebase Inter-Arrival ({nid})", "unit": "ms", **describe_series(deltas)})

    # Metric 2: PDR & E4 Reliability
    pdr_df, hourly_df, e4_summary = compute_pdr_metrics(fb_df, serial_df)
    hourly_pdr_stats = describe_series(hourly_df["pdr_pct"]) if not hourly_df.empty else describe_series(pd.Series(dtype=float))

    # Metric 3: AI Classification Accuracy
    ai_res = compute_ai_metrics(fb_df, gt_path)

    # Metric 4: System Uptime & Auto-Recovery
    uptime_summary, outage_df = compute_uptime_and_recovery(fb_df, serial_df, args.period_sec)

    # Generate 4 core 300 DPI plots
    plot_latency(serial_df, out_dir, is_mock)
    plot_pdr(pdr_df, hourly_df, e4_summary, out_dir, is_mock)
    plot_ai_confusion(ai_res, out_dir, is_mock)
    plot_uptime_and_recovery(fb_df, outage_df, uptime_summary, out_dir, is_mock)

    # Export CSV & Markdown (with Section 5 Analysis & Comparison)
    export_tables(latency_rows, pdr_df, hourly_pdr_stats, e4_summary, uptime_summary, outage_df, ai_res, out_dir, is_mock)

    mode_tag = "MOCK VALIDATION (DO NOT SUBMIT)" if is_mock else "REAL FIELD TEST DATA"
    print(f"=== Airtomic Metrics Analysis Complete [{mode_tag}] ===")
    print(f"  Firebase records : {len(fb_df):,} across {sorted(fb_df['node_id'].unique())}")
    print(f"  Overall PDR      : {pdr_df.loc[pdr_df['node_id'] == 'OVERALL', 'pdr_pct'].iloc[0]:.2f}%")
    print(f"  System Uptime    : {uptime_summary['uptime_pct']:.3f}% ({uptime_summary['outage_count']} outage(s))")
    if ai_res is not None:
        print(f"  AI Accuracy / F1 : {ai_res['accuracy']*100:.2f}% / {ai_res['macro_f1']*100:.2f}% (n={ai_res['n_samples']:,})")
    print(f"  Outputs written  : {out_dir}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
