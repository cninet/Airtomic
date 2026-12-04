#!/usr/bin/env python3
"""
Airtomic Real Hardware Serial Log Collector & Parser
====================================================
Captures live Serial logs (115200 baud) from the ESP32 Gateway (GW01) during
1-hour / 24-hour Field Tests — OR parses an already-saved raw `.log` file —
and exports structured CSV rows for `analyze_metrics.py` & `prepare_ai_dataset.py`.

Regexes verified 100% against `airtomic/src/gateway/main.cpp` and `servo_actuator.cpp`:
  - `AI %s #%lu | state=%s conf=%.2f ac=%s light=%s | LDR=%d PIR=%d dist=%.1f vib=%u[ [WASTING]]`
  - `AI %s ALERT: door open too long (baseline=%.1f cm)`
  - `AI %s ALERT: ABSENT & wasting energy`
  - `AI %s AUTO-OFF (dry-run/deferred): ac=%d light=%d`
  - `Firebase saved %s #%lu (%s %.2f)`
  - `Firebase queue full; reading not accepted`
  - `Discord message sent` / `Discord send failed (%d), attempt %d/%d`
  - `Gateway STA MAC %s` (boot)
  - `Gateway STA MAC %s, Wi-Fi channel %d` (Wi-Fi connected/recovered)
  - `Gateway Wi-Fi disconnected`
  - `Servo %s [%s] %s pressing on GPIO%u (%u deg -> %u deg)`
  - `Servo %s [%s] %s finished (%lu ms, PWM detached)`
  - `Servo %s aborted (emergency=%d, elapsed=%lu ms)`
  - `Servo emergency stop %s`
  - `Remote CMD %s %s=OFF ...`
  - `SIM_LOG,...` (from `tests/sim_nodes/sim_nodes.ino`)

Examples:
  # Live capture from Gateway USB port:
  python3 tests/metrics/collect_serial_log.py --port /dev/cu.usbserial-0001

  # Offline parse of a saved Gateway raw log (+ optional sim_nodes log):
  python3 tests/metrics/collect_serial_log.py \
    --parse-file tests/metrics/data/real/gateway_raw.log \
    --sim-file tests/metrics/data/real/sim_nodes_raw.log
"""

from __future__ import annotations

import argparse
import csv
import re
import sys
import time
from datetime import datetime
from pathlib import Path
from typing import Dict, List, Optional, Tuple

try:
    import serial
except ImportError:
    serial = None  # Only required when reading live from --port

CSV_HEADER = [
    "event_ts_ms",
    "node_id",
    "seq",
    "sent_ts_ms",
    "gw_rx_ts_ms",
    "fb_ack_ts_ms",
    "actuator_ts_ms",
    "attempts",
    "acked",
    "is_duplicate",
    "e2e_latency_ms",
    "espnow_rtt_ms",
    "actuator_latency_ms",
    "gw_online",
    "event_type",
    # Full Gateway telemetry fields captured directly from `AI ...` Serial line
    "state",
    "conf",
    "ac",
    "light",
    "light_raw",
    "pir",
    "dist",
    "vib",
    "wasting",
    "detail",
]

# Exact patterns matching Serial.printf/println in airtomic/src/gateway/main.cpp & servo_actuator.cpp
RE_TS_PREFIX = re.compile(r"^\[(\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2}(?:\.\d+)?)\]\s*(.*)$")
RE_AI_LINE = re.compile(
    r"^AI\s+([A-Za-z0-9_-]+)\s+#(\d+)\s+\|\s+"
    r"state=(AWAKE|SLEEPING|ABSENT)\s+conf=([0-9.]+)\s+ac=(ON|OFF)\s+light=(ON|OFF)\s+\|\s+"
    r"LDR=(-?\d+)\s+PIR=(-?\d+)\s+dist=(-?\d+(?:\.\d+)?|nan|-nan)\s+vib=(\d+)"
    r"(\s+\[WASTING\])?$"
)
RE_AI_ALERT_DOOR = re.compile(
    r"^AI\s+([A-Za-z0-9_-]+)\s+ALERT:\s+door open too long\s+\(baseline=(-?\d+(?:\.\d+)?)\s+cm\)$"
)
RE_AI_ALERT_WASTING = re.compile(
    r"^AI\s+([A-Za-z0-9_-]+)\s+ALERT:\s+ABSENT & wasting energy$"
)
RE_AI_AUTOOFF_DRY = re.compile(
    r"^AI\s+([A-Za-z0-9_-]+)\s+AUTO-OFF\s+\(dry-run/deferred\):\s+ac=(\d+)\s+light=(\d+)$"
)
RE_FB_SAVED = re.compile(
    r"^Firebase saved\s+([A-Za-z0-9_-]+)\s+#(\d+)\s+\((AWAKE|SLEEPING|ABSENT)\s+([0-9.]+)\)$"
)
RE_DISCORD_FAIL = re.compile(r"^Discord send failed\s+\((-?\d+)\),\s+attempt\s+(\d+)/(\d+)$")
RE_WIFI_CONN = re.compile(r"^Gateway STA MAC\s+[0-9A-Fa-f:]+,\s*Wi-Fi channel\s+(\d+)$")
RE_GW_BOOT = re.compile(r"^Gateway STA MAC\s+[0-9A-Fa-f:]+$")
RE_SERVO_PRESS = re.compile(
    r"^Servo\s+([A-Za-z0-9_-]+)\s+\[(AUTO|REMOTE)\]\s+(ac|light)\s+pressing on GPIO(\d+)\s+\((\d+)\s+deg\s+->\s+(\d+)\s+deg\)$"
)
RE_SERVO_DONE = re.compile(
    r"^Servo\s+([A-Za-z0-9_-]+)\s+\[(AUTO|REMOTE)\]\s+(ac|light)\s+finished\s+\((\d+)\s+ms,\s+PWM detached\)$"
)
RE_SERVO_ABORT = re.compile(
    r"^Servo\s+(ac|light)\s+aborted\s+\(emergency=(\d+),\s+elapsed=(\d+)\s+ms\)$"
)
RE_SERVO_ESTOP = re.compile(r"^Servo emergency stop\s+(ENGAGED|CLEARED)$")
RE_REMOTE_CMD = re.compile(r"^Remote CMD\s+([A-Za-z0-9_-]+)\s+(ac|light)=OFF\s+(.*)$")


def parse_timestamp_prefix(line: str, fallback_ms: int) -> Tuple[int, str]:
    m = RE_TS_PREFIX.match(line)
    if not m:
        return fallback_ms, line
    ts_str, rest = m.group(1), m.group(2)
    try:
        dt = datetime.fromisoformat(ts_str.replace(" ", "T"))
        return int(dt.timestamp() * 1000), rest
    except ValueError:
        return fallback_ms, rest


class GatewayLogParser:
    """Stateful parser tracking telemetry, cloudQueue flushes, outages, alerts, and Servo cycles."""

    def __init__(self, writer: csv.writer) -> None:
        self.writer = writer
        self.wifi_online: bool = True
        self.boot_seen: bool = False
        self.pending_boot_recover: bool = False
        self.outage_started_ms: Optional[int] = None
        # Pending (node_id, seq) -> dict with gw_rx_ms, queued_offline, telemetry fields
        self.pending: Dict[Tuple[str, int], Dict] = {}
        self.last_ai_ts_by_node: Dict[str, Tuple[int, int]] = {}
        self.event_count: int = 0

    def _emit(
        self,
        event_ts_ms: int,
        node_id: str,
        seq: int,
        event_type: str,
        *,
        sent_ts_ms="",
        gw_rx_ts_ms="",
        fb_ack_ts_ms="",
        actuator_ts_ms="",
        attempts="",
        acked="",
        is_duplicate=0,
        e2e_latency_ms="",
        espnow_rtt_ms="",
        actuator_latency_ms="",
        gw_online: Optional[int] = None,
        state="",
        conf="",
        ac="",
        light="",
        light_raw="",
        pir="",
        dist="",
        vib="",
        wasting="",
        detail="",
    ) -> None:
        online_flag = (1 if self.wifi_online else 0) if gw_online is None else gw_online
        self.writer.writerow([
            event_ts_ms, node_id, seq, sent_ts_ms, gw_rx_ts_ms, fb_ack_ts_ms,
            actuator_ts_ms, attempts, acked, is_duplicate, e2e_latency_ms,
            espnow_rtt_ms, actuator_latency_ms, online_flag, event_type,
            state, conf, ac, light, light_raw, pir, dist, vib, wasting, detail,
        ])
        self.event_count += 1

    def flush_unuploaded_ai(self) -> None:
        """Emit any AI packets still pending (e.g. when Gateway runs offline or Firebase disabled)."""
        for (node_id, seq), info in list(self.pending.items()):
            self._emit(
                info["gw_rx_ms"], node_id, seq, "AI_LOCAL_ONLY",
                sent_ts_ms=info["gw_rx_ms"], gw_rx_ts_ms=info["gw_rx_ms"],
                attempts=1, acked=1, gw_online=0 if info["queued_offline"] else 1,
                state=info["state"], conf=info["conf"], ac=info["ac"], light=info["light"],
                light_raw=info["light_raw"], pir=info["pir"], dist=info["dist"],
                vib=info["vib"], wasting=info["wasting"],
            )
        self.pending.clear()

    def feed_line(self, raw_line: str, now_ms: Optional[int] = None) -> None:
        line = raw_line.strip()
        if not line:
            return
        ts_ms = now_ms if now_ms is not None else int(time.time() * 1000)
        ts_ms, text = parse_timestamp_prefix(line, ts_ms)

        # 1) Gateway Wi-Fi connected / recovered (main.cpp:711)
        m_wc = RE_WIFI_CONN.match(text)
        if m_wc:
            ch = m_wc.group(1)
            was_offline = not self.wifi_online
            self.wifi_online = True
            if self.outage_started_ms is not None and (was_offline or self.pending_boot_recover):
                rec_ms = max(0, ts_ms - self.outage_started_ms)
                evt = "BOOT_RECOVER" if self.pending_boot_recover else "WIFI_RECOVER"
                self._emit(
                    ts_ms, "GW01", 0, evt,
                    sent_ts_ms=self.outage_started_ms, fb_ack_ts_ms=ts_ms,
                    attempts=0, acked=1, e2e_latency_ms=round(float(rec_ms), 2),
                    gw_online=1, detail=f"ch={ch}",
                )
                self.outage_started_ms = None
                self.pending_boot_recover = False
            return

        # 2) Gateway boot banner (main.cpp:665)
        if RE_GW_BOOT.match(text):
            if self.boot_seen:
                self._emit(
                    ts_ms, "GW01", 0, "POWER_LOSS",
                    sent_ts_ms=ts_ms, attempts=0, acked=0, gw_online=0, detail="reboot_detected",
                )
                self.outage_started_ms = ts_ms
                self.pending_boot_recover = True
                self.pending.clear()
            else:
                self.boot_seen = True
            self.wifi_online = False
            return

        # 3) Gateway Wi-Fi disconnected (main.cpp:713)
        if text == "Gateway Wi-Fi disconnected":
            if self.wifi_online:
                self.wifi_online = False
                self.outage_started_ms = ts_ms
                self.pending_boot_recover = False
                self._emit(ts_ms, "GW01", 0, "WIFI_DROP", sent_ts_ms=ts_ms, attempts=0, acked=0, gw_online=0)
            return

        # 4) Cloud queue full (main.cpp:495)
        if text == "Firebase queue full; reading not accepted":
            self._emit(ts_ms, "GW01", 0, "QUEUE_FULL_DROP", sent_ts_ms=ts_ms, attempts=4, acked=0)
            return

        # 5) Gateway AI telemetry line (main.cpp:549-561)
        m_ai = RE_AI_LINE.match(text)
        if m_ai:
            node_id = m_ai.group(1)
            seq = int(m_ai.group(2))
            dist_raw = m_ai.group(9)
            info = {
                "gw_rx_ms": ts_ms,
                "queued_offline": not self.wifi_online,
                "state": m_ai.group(3),
                "conf": float(m_ai.group(4)),
                "ac": m_ai.group(5),
                "light": m_ai.group(6),
                "light_raw": int(m_ai.group(7)),
                "pir": int(m_ai.group(8)),
                "dist": "" if "nan" in dist_raw.lower() else float(dist_raw),
                "vib": int(m_ai.group(10)),
                "wasting": 1 if m_ai.group(11) else 0,
            }
            self.pending[(node_id, seq)] = info
            self.last_ai_ts_by_node[node_id] = (seq, ts_ms)
            if len(self.pending) > 128:
                old_k = next(iter(self.pending))
                old_info = self.pending.pop(old_k)
                self._emit(
                    old_info["gw_rx_ms"], old_k[0], old_k[1], "AI_LOCAL_ONLY",
                    sent_ts_ms=old_info["gw_rx_ms"], gw_rx_ts_ms=old_info["gw_rx_ms"],
                    attempts=1, acked=1, gw_online=0 if old_info["queued_offline"] else 1,
                    state=old_info["state"], conf=old_info["conf"], ac=old_info["ac"], light=old_info["light"],
                    light_raw=old_info["light_raw"], pir=old_info["pir"], dist=old_info["dist"],
                    vib=old_info["vib"], wasting=old_info["wasting"],
                )
            return

        # 6) Firebase saved confirmation (main.cpp:608)
        m_fb = RE_FB_SAVED.match(text)
        if m_fb:
            node_id = m_fb.group(1)
            seq = int(m_fb.group(2))
            fb_state = m_fb.group(3)
            fb_conf = float(m_fb.group(4))
            info = self.pending.pop((node_id, seq), None)
            if info is not None:
                gw_rx_ms = info["gw_rx_ms"]
                upload_lat = max(0.0, float(ts_ms - gw_rx_ms))
                evt_type = "QUEUE_FLUSH" if (info["queued_offline"] or upload_lat > 5000.0) else "TELEMETRY"
                self._emit(
                    ts_ms, node_id, seq, evt_type,
                    sent_ts_ms=gw_rx_ms, gw_rx_ts_ms=gw_rx_ms, fb_ack_ts_ms=ts_ms,
                    attempts=1, acked=1, e2e_latency_ms=round(upload_lat, 2), gw_online=1,
                    state=info["state"], conf=info["conf"], ac=info["ac"], light=info["light"],
                    light_raw=info["light_raw"], pir=info["pir"], dist=info["dist"],
                    vib=info["vib"], wasting=info["wasting"],
                )
            else:
                self._emit(
                    ts_ms, node_id, seq, "TELEMETRY",
                    fb_ack_ts_ms=ts_ms, attempts=1, acked=1, gw_online=1,
                    state=fb_state, conf=fb_conf,
                )
            return

        # 7) AI Alerts & dry-run auto-off (main.cpp:563, 567, 582)
        m_door = RE_AI_ALERT_DOOR.match(text)
        if m_door:
            self._emit(ts_ms, m_door.group(1), 0, "ALERT_DOOR_OPEN", detail=f"baseline={m_door.group(2)}cm")
            return
        m_waste = RE_AI_ALERT_WASTING.match(text)
        if m_waste:
            self._emit(ts_ms, m_waste.group(1), 0, "ALERT_WASTING", detail="ABSENT_WASTING")
            return
        m_dry = RE_AI_AUTOOFF_DRY.match(text)
        if m_dry:
            self._emit(ts_ms, m_dry.group(1), 0, "AUTO_OFF_DEFERRED", detail=f"ac={m_dry.group(2)},light={m_dry.group(3)}")
            return

        # 8) Discord alerts (main.cpp:641, 644)
        if text == "Discord message sent":
            self._emit(ts_ms, "GW01", 0, "DISCORD_SENT", acked=1)
            return
        m_df = RE_DISCORD_FAIL.match(text)
        if m_df:
            self._emit(ts_ms, "GW01", 0, "DISCORD_FAIL", acked=0, detail=f"status={m_df.group(1)},attempt={m_df.group(2)}/{m_df.group(3)}")
            return

        # 9) Servo events (servo_actuator.cpp:127, 144, 156, 254)
        m_srv_done = RE_SERVO_DONE.match(text)
        if m_srv_done:
            node_id, source, target, dur_str = m_srv_done.groups()
            duration_ms = float(dur_str)
            seq, last_ai_ms = self.last_ai_ts_by_node.get(node_id, (0, ts_ms - int(duration_ms)))
            total_lat = float(ts_ms - last_ai_ms) if (source == "AUTO" and 0 < (ts_ms - last_ai_ms) <= 4000) else duration_ms
            self._emit(
                ts_ms, node_id, seq, "SERVO_ACTUATION",
                sent_ts_ms=last_ai_ms, gw_rx_ts_ms=last_ai_ms, actuator_ts_ms=ts_ms,
                attempts=1, acked=1, actuator_latency_ms=round(total_lat, 2),
                detail=f"{source}:{target}:{int(duration_ms)}ms",
            )
            return
        m_srv_abort = RE_SERVO_ABORT.match(text)
        if m_srv_abort:
            self._emit(ts_ms, "GW01", 0, "SERVO_ABORTED", detail=f"target={m_srv_abort.group(1)},emergency={m_srv_abort.group(2)},elapsed={m_srv_abort.group(3)}ms")
            return
        m_estop = RE_SERVO_ESTOP.match(text)
        if m_estop:
            self._emit(ts_ms, "GW01", 0, "EMERGENCY_STOP", detail=m_estop.group(1))
            return
        m_rcmd = RE_REMOTE_CMD.match(text)
        if m_rcmd:
            self._emit(ts_ms, m_rcmd.group(1), 0, "REMOTE_CMD_STATUS", detail=f"{m_rcmd.group(2)}={m_rcmd.group(3)}")
            return

        # 10) SIM_LOG CSV lines from tests/sim_nodes/sim_nodes.ino
        if text.startswith("SIM_LOG,"):
            self._parse_sim_log_line(text, ts_ms)

    def _parse_sim_log_line(self, text: str, ts_ms: int) -> None:
        parts = text.split(",")
        if len(parts) < 13:
            return
        try:
            node_id = parts[2]
            seq = int(parts[3])
            attempts = int(parts[5])
            acked = int(parts[6])
            rtt_ms = float(parts[7])
            fault_mode = parts[8]
            vib = int(parts[11])
            dist = float(parts[12])
        except ValueError:
            return

        if fault_mode == "DUPLICATE_SEQ":
            evt, is_dup = "DUPLICATE_DROPPED", 1
        elif acked == 0:
            evt, is_dup = "PACKET_LOSS", 0
        else:
            evt, is_dup = "ESPNOW_TX", 0
        self._emit(
            ts_ms, node_id, seq, evt,
            sent_ts_ms=ts_ms, gw_rx_ts_ms=ts_ms, attempts=attempts, acked=acked,
            is_duplicate=is_dup, espnow_rtt_ms=round(rtt_ms, 2), gw_online=1,
            dist=dist, vib=vib, detail=fault_mode,
        )


def capture_live_serial(port: str, baud: int, out_csv: Path, raw_log: Path, duration_sec: float) -> int:
    if serial is None:
        print("ERROR: pyserial is not installed. Run: pip install pyserial", file=sys.stderr)
        return 2

    out_csv.parent.mkdir(parents=True, exist_ok=True)
    raw_log.parent.mkdir(parents=True, exist_ok=True)
    print(f"Listening on {port} @ {baud} baud...")
    print(f"  Structured CSV : {out_csv}")
    print(f"  Raw Serial Log : {raw_log}")
    print("Press Ctrl+C to stop.")

    start_wall = time.time()
    with (
        serial.Serial(port, baud, timeout=1.0) as ser,
        out_csv.open("w", newline="", encoding="utf-8") as csv_f,
        raw_log.open("a", encoding="utf-8") as raw_f,
    ):
        writer = csv.writer(csv_f)
        writer.writerow(CSV_HEADER)
        parser = GatewayLogParser(writer)
        try:
            while duration_sec <= 0 or (time.time() - start_wall) < duration_sec:
                raw_bytes = ser.readline()
                if not raw_bytes:
                    continue
                line = raw_bytes.decode("utf-8", errors="replace").strip()
                if not line:
                    continue
                now_dt = datetime.now().isoformat(timespec="milliseconds")
                now_ms = int(time.time() * 1000)
                stamped = f"[{now_dt}] {line}"
                print(stamped)
                raw_f.write(stamped + "\n")
                raw_f.flush()
                parser.feed_line(line, now_ms=now_ms)
                csv_f.flush()
        except KeyboardInterrupt:
            print("\nCapture stopped by user.")
        finally:
            parser.flush_unuploaded_ai()
            csv_f.flush()
    print(f"Done. Wrote {parser.event_count:,} structured events to {out_csv}")
    return 0


def parse_offline_files(gw_file: Path, sim_file: Optional[Path], out_csv: Path) -> int:
    if not gw_file.exists():
        print(f"ERROR: Log file not found: {gw_file}", file=sys.stderr)
        return 2

    out_csv.parent.mkdir(parents=True, exist_ok=True)
    with out_csv.open("w", newline="", encoding="utf-8") as csv_f:
        writer = csv.writer(csv_f)
        writer.writerow(CSV_HEADER)
        parser = GatewayLogParser(writer)
        base_ms = int(time.time() * 1000)
        for idx, line in enumerate(gw_file.read_text(encoding="utf-8", errors="replace").splitlines()):
            parser.feed_line(line, now_ms=base_ms + idx * 100)
        parser.flush_unuploaded_ai()
        if sim_file is not None and sim_file.exists():
            for idx, line in enumerate(sim_file.read_text(encoding="utf-8", errors="replace").splitlines()):
                parser.feed_line(line, now_ms=base_ms + idx * 100)

    print(f"Parsed {parser.event_count:,} events -> {out_csv}")
    return 0


def parse_args() -> argparse.Namespace:
    base = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description="Capture or parse real Airtomic Gateway Serial logs.")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--port", type=str, help="Serial port (e.g. /dev/cu.usbserial-0001 or COM6)")
    mode.add_argument("--parse-file", type=Path, help="Parse an existing raw Gateway serial log file")
    parser.add_argument("--sim-file", type=Path, default=None, help="Optional raw SIM_LOG file to merge")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--duration-hours", type=float, default=0.0, help="Auto-stop after N hours (0 = manual Ctrl+C)")
    parser.add_argument("--out", type=Path, default=base / "data/real/serial_events_real.csv", help="Output structured CSV")
    parser.add_argument("--raw-log", type=Path, default=base / "data/real/gateway_raw.log", help="Output raw timestamped log")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if args.port:
        return capture_live_serial(args.port, args.baud, args.out, args.raw_log, args.duration_hours * 3600.0)
    return parse_offline_files(args.parse_file, args.sim_file, args.out)


if __name__ == "__main__":
    raise SystemExit(main())
