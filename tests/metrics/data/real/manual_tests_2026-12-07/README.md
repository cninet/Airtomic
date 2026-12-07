# Manual test evidence — 7 Dec 2026 (report table 4-1)

Each `rec_*.jsonl` is a live recording of Firebase `nodes/SN01` (readings) and `cmd/SN01` (dashboard commands), one JSON event per line, laptop time in `clock`. Discord messages were checked on the phone.

| Test | Result | Evidence |
|---|---|---|
| TC-F03 Unplug DHT11 | PASS | `rec_dht.jsonl`: temp/hum absent 16:27:29–16:27:54 (6 readings), vib/light/pir kept arriving, seq 5221–5242 continuous, recovered 16:27:59. SW-420 fallback: ML AC state held 30 s after the last valid DHT (16:27:24, `dhtNanHoldTimeoutMs`), then at 16:27:54 the AC state switched to the SW-420 reading (vib=0 → OFF); back to DHT/ML (ON) at 16:27:59 |
| TC-E03 PIR warm-up 60 s | PASS | After the 15:48 reboot, `pir` absent while `up_ms` < 60 s, first seen at `up_ms` = 62 s. No servo during warm-up: `rec_retry.jsonl` after the 17:12:52 reboot (demoFast, 30 s ABSENT confirm) — up 10–57 s: pir absent, state forced AWAKE, conf 0, AC/light ON, no auto-off; first press only at 17:17:58 (`RULE_PIR_WARMUP` guard, AirtomicRuleAI.cpp:655) |
| TC-E02 Door left open | PASS | `rec_door_round3.jsonl`: door open (≤ 75 cm vs 105 cm baseline) from 17:00:05, 🚪 alert event 17:02:02 (delivered late 124 s). Rounds 1–2: round 1 door not open enough (~78 cm); round 2 detected but alert lost → fixed in `7f8c391` |
| TC-E05 BOOT E-Stop | PASS | `rec_estop.jsonl`: E-Stop on → 17:07:20 command blocked, Discord ⛔; after release → 17:10:34 command, light OFF at 17:10:41. Cutting PWM mid-press is by code only (servoTask polls E-Stop every 50 ms and detaches PWM); Serial STOP/RESUME not run (board mounted, no USB) |
| TC-E04 Blocked servo, retry ≤ 2 | PASS | `rec_retry.jsonl` (demoFast AI): ABSENT 17:17:34, presses 17:17:58 and 17:18:38, then no more presses through 17:26:49 (`maxAutoOffRetries = 2` counts every press) |
| Firebase rules (E5) | PASS 15/15 | `rules_test_2026-12-07.txt` (run on SN99) |

Known issues found: Discord sends often fail several times (alerts arrive 15–124 s late, now requeued instead of dropped); BOOT toggle sometimes misses a press; AC can be pressed again before vibration confirms it is off.
