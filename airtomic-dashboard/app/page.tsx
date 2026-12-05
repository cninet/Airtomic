'use client';

import React, { useCallback, useEffect, useRef, useState } from 'react';
import {
  Thermometer, Droplets, Sun, Bluetooth,
  Power, AlertTriangle, CheckCircle2, Radio, LogOut, Wrench
} from 'lucide-react';
import { onAuthStateChanged, signInWithEmailAndPassword, signOut, type User } from 'firebase/auth';
import { endAt, get, limitToLast, onValue, orderByChild, query, ref, set, startAt } from 'firebase/database';
import { auth, db } from '@/firebase';
import { ActivityLogEntry, HistoryEntry, LogLevel, TelemetryData } from '@/interfaces';
import LogPanel from '@/app/components/LogPanel';

const HISTORY_LIMIT = 50;
const MAX_SESSION_EVENTS = 200;
// Matches kActuatorNodeId in airtomic/src/gateway/main.cpp (physical servos act only for SN01).
const ACTUATOR_NODE_ID = 'SN01';
// Matches servo cycle (~1.15s) + minGapMs (3s) in airtomic/src/gateway/servo_actuator.cpp.
const SERVO_COOLDOWN_MS = 4000;

export default function AirtomicDashboard() {
  const [user, setUser] = useState<User | null | undefined>(undefined); // undefined = still checking login
  const [nodes, setNodes] = useState<Record<string, TelemetryData>>({});
  const [selected, setSelected] = useState('');
  const [error, setError] = useState('');
  const [isSending, setIsSending] = useState(false);
  const [isServoTestMode, setIsServoTestMode] = useState(false);
  const [cooldownUntil, setCooldownUntil] = useState<{ ac: number; light: number }>({ ac: 0, light: 0 });
  const [nowMs, setNowMs] = useState(0);
  const [historyByNode, setHistoryByNode] = useState<Record<string, HistoryEntry[]>>({});
  const [historyLoadedByNode, setHistoryLoadedByNode] = useState<Record<string, boolean>>({});
  const [eventsByNode, setEventsByNode] = useState<Record<string, ActivityLogEntry[]>>({});
  const [pendingCmdByNode, setPendingCmdByNode] = useState<Record<string, { ac: boolean; light: boolean }>>({});

  const logSeqRef = useRef(0);
  const prevNodesRef = useRef<Record<string, TelemetryData>>({});
  const prevCmdRef = useRef<{ nodeId: string; ac: boolean; light: boolean }>({
    nodeId: '',
    ac: false,
    light: false,
  });
  const lastCmdWasTestRef = useRef<{ ac: boolean; light: boolean }>({ ac: false, light: false });

  const appendEvent = useCallback(
    (nodeId: string, level: LogLevel, tag: string, message: string, ts = Date.now()) => {
      const id = `${ts}-${++logSeqRef.current}`;
      setEventsByNode((prev) => {
        const current = prev[nodeId] ?? [];
        const next: ActivityLogEntry[] = [
          { id, nodeId, ts, level, tag, message },
          ...current,
        ].slice(0, MAX_SESSION_EVENTS);
        return { ...prev, [nodeId]: next };
      });
    },
    [],
  );

  useEffect(() => onAuthStateChanged(auth, setUser), []);

  // Live data: the gateway writes nodes/<node_id>; onValue fires on every change.
  useEffect(() => {
    if (!user) return;
    prevNodesRef.current = {};
    return onValue(
      ref(db, 'nodes'),
      (snap) => {
        const nextNodes = (snap.val() ?? {}) as Record<string, TelemetryData>;
        const prevNodes = prevNodesRef.current;

        for (const [id, curr] of Object.entries(nextNodes)) {
          const prev = prevNodes[id];
          if (!prev) {
            appendEvent(
              id,
              'info',
              'SYNC',
              `เชื่อมต่อข้อมูลล่าสุด #${curr.seq} (${curr.state ?? '-'}, AC: ${curr.ac ?? '-'}, Light: ${curr.light ?? '-'})`,
            );
            continue;
          }
          if (prev.state !== curr.state) {
            const confText = curr.conf != null ? ` (ความมั่นใจ ${(curr.conf * 100).toFixed(0)}%)` : '';
            appendEvent(
              id,
              curr.state === 'ABSENT' ? 'warn' : 'state',
              'STATE',
              `สถานะห้องเปลี่ยน: ${prev.state ?? '-'} → ${curr.state ?? '-'}${confText}`,
            );
          }
          if (prev.ac !== curr.ac) {
            appendEvent(
              id,
              curr.ac === 'OFF' ? 'ok' : 'state',
              'AC',
              `เครื่องปรับอากาศ (AC): ${prev.ac ?? '-'} → ${curr.ac ?? '-'}`,
            );
          }
          if (prev.light !== curr.light) {
            appendEvent(
              id,
              curr.light === 'OFF' ? 'ok' : 'state',
              'LIGHT',
              `ไฟส่องสว่าง (Light): ${prev.light ?? '-'} → ${curr.light ?? '-'}`,
            );
          }
          const wasWasting = prev.state === 'ABSENT' && (prev.ac === 'ON' || prev.light === 'ON');
          const nowWasting = curr.state === 'ABSENT' && (curr.ac === 'ON' || curr.light === 'ON');
          if (!wasWasting && nowWasting) {
            appendEvent(
              id,
              'warn',
              'ALERT',
              `ตรวจพบห้องว่างแต่เปิดอุปกรณ์ทิ้งไว้ (AC: ${curr.ac}, Light: ${curr.light})`,
            );
          }
        }

        prevNodesRef.current = nextNodes;
        setNodes(nextNodes);
        setError('');
      },
      (err) => setError(err.message),
    );
  }, [user, appendEvent]);

  const nodeIds = Object.keys(nodes);
  const data = nodes[selected] ?? nodes[nodeIds[0]];
  const activeNodeId = data?.node_id ?? '';

  // Telemetry history: last N records from history/<node_id> ordered by server timestamp.
  useEffect(() => {
    if (!user || !activeNodeId) return;
    const historyQuery = query(
      ref(db, `history/${activeNodeId}`),
      orderByChild('ts'),
      limitToLast(HISTORY_LIMIT),
    );
    return onValue(
      historyQuery,
      (snap) => {
        const rows: HistoryEntry[] = [];
        snap.forEach((child) => {
          const val = child.val() as TelemetryData | null;
          if (val) rows.push({ id: child.key ?? `${val.seq}`, ...val });
        });
        rows.reverse();
        setHistoryByNode((prev) => ({ ...prev, [activeNodeId]: rows }));
        setHistoryLoadedByNode((prev) => ({ ...prev, [activeNodeId]: true }));
      },
      (err) => {
        appendEvent(activeNodeId, 'error', 'ERR', `โหลดประวัติไม่สำเร็จ: ${err.message}`);
        setHistoryLoadedByNode((prev) => ({ ...prev, [activeNodeId]: true }));
      },
    );
  }, [user, activeNodeId, appendEvent]);

  const handleQueryHistoryRange = useCallback(
    async (nodeId: string, startMs: number, endMs: number): Promise<HistoryEntry[]> => {
      const rangeQuery = query(
        ref(db, `history/${nodeId}`),
        orderByChild('ts'),
        startAt(startMs),
        endAt(endMs),
      );
      const snap = await get(rangeQuery);
      const rows: HistoryEntry[] = [];
      snap.forEach((child) => {
        const val = child.val() as TelemetryData | null;
        if (val) rows.push({ id: child.key ?? `${val.seq}`, ...val });
      });
      rows.sort((a, b) => (b.ts ?? 0) - (a.ts ?? 0) || b.seq - a.seq);
      return rows;
    },
    [],
  );

  // Remote command watch: tracks cmd/<node_id> while waiting for Gateway to consume it.
  useEffect(() => {
    if (!user || !activeNodeId) return;
    return onValue(
      ref(db, `cmd/${activeNodeId}`),
      (snap) => {
        const val = snap.val() as { ac?: string; light?: string } | null;
        const acPending = val?.ac === 'OFF';
        const lightPending = val?.light === 'OFF';
        const prev = prevCmdRef.current;

        if (prev.nodeId === activeNodeId) {
          const acAcked = prev.ac && !acPending;
          const lightAcked = prev.light && !lightPending;
          if (acAcked) {
            const wasTest = lastCmdWasTestRef.current.ac;
            lastCmdWasTestRef.current.ac = false;
            appendEvent(
              activeNodeId,
              'ok',
              'ACK',
              wasTest
                ? '[TEST] Gateway รับคำสั่งทดสอบ Servo AC และลบคำสั่งแล้ว'
                : 'Gateway รับคำสั่งปิด AC และลบคำสั่งแล้ว',
            );
          }
          if (lightAcked) {
            const wasTest = lastCmdWasTestRef.current.light;
            lastCmdWasTestRef.current.light = false;
            appendEvent(
              activeNodeId,
              'ok',
              'ACK',
              wasTest
                ? '[TEST] Gateway รับคำสั่งทดสอบ Servo Light และลบคำสั่งแล้ว'
                : 'Gateway รับคำสั่งปิด Light และลบคำสั่งแล้ว',
            );
          }
          if (acAcked || lightAcked) {
            const ackTime = Date.now();
            setNowMs(ackTime);
            setCooldownUntil((prevCooldown) => ({
              ac: acAcked ? ackTime + SERVO_COOLDOWN_MS : prevCooldown.ac,
              light: lightAcked ? ackTime + SERVO_COOLDOWN_MS : prevCooldown.light,
            }));
          }
        }

        prevCmdRef.current = { nodeId: activeNodeId, ac: acPending, light: lightPending };
        setPendingCmdByNode((prevMap) => ({
          ...prevMap,
          [activeNodeId]: { ac: acPending, light: lightPending },
        }));
      },
      (err) => appendEvent(activeNodeId, 'error', 'ERR', `อ่านสถานะคำสั่งไม่สำเร็จ: ${err.message}`),
    );
  }, [user, activeNodeId, appendEvent]);

  const hasActiveCooldown = cooldownUntil.ac > nowMs || cooldownUntil.light > nowMs;
  useEffect(() => {
    if (!hasActiveCooldown) return;
    const timer = window.setInterval(() => {
      setNowMs(Date.now());
    }, 250);
    return () => window.clearInterval(timer);
  }, [hasActiveCooldown]);

  if (user === undefined) return <Centered>กำลังโหลด...</Centered>;
  if (!user) return <Login />;

  if (!data) {
    return (
      <Centered>
        {error ? (
          <div className="text-center space-y-3 max-w-md w-full bg-white border border-slate-200 rounded-2xl p-5 shadow-xs">
            <p className="text-rose-600 font-medium break-words">อ่านข้อมูลไม่ได้: {error}</p>
            <p className="text-sm text-slate-600 break-words">
              ถ้าเป็น permission denied: เพิ่ม <code className="break-all bg-slate-100 px-1 py-0.5 rounded">operators/{user.uid}</code> = <code className="bg-slate-100 px-1 py-0.5 rounded">true</code> ใน Firebase
            </p>
            <button
              type="button"
              onClick={() => signOut(auth)}
              className="inline-flex items-center justify-center px-4 py-2 rounded-lg text-sm font-medium bg-slate-100 hover:bg-slate-200 text-slate-700 transition"
            >
              ออกจากระบบ
            </button>
          </div>
        ) : (
          'รอข้อมูลจาก Gateway...'
        )}
      </Centered>
    );
  }

  const pendingCmd = pendingCmdByNode[data.node_id] ?? { ac: false, light: false };
  const isActuatorNode = data.node_id === ACTUATOR_NODE_ID;
  const acCooldownSec = Math.max(0, Math.ceil((cooldownUntil.ac - nowMs) / 1000));
  const lightCooldownSec = Math.max(0, Math.ceil((cooldownUntil.light - nowMs) / 1000));
  const activeHistory = historyByNode[data.node_id] ?? [];
  const activeHistoryLoaded = historyLoadedByNode[data.node_id] ?? false;
  const activeEvents = eventsByNode[data.node_id] ?? [];

  // The gateway polls cmd/<node_id>, acts on it, deletes the command, then reports the new state.
  const handleTurnOff = async (target: 'AC' | 'LIGHT', isTest = false) => {
    if (isTest && !isActuatorNode) return;
    const key = target === 'AC' ? 'ac' : 'light';
    setIsSending(true);
    try {
      lastCmdWasTestRef.current[key] = isTest;
      await set(ref(db, `cmd/${data.node_id}/${key}`), 'OFF');
      appendEvent(
        data.node_id,
        'cmd',
        'CMD',
        isTest
          ? `[TEST] ทดสอบขยับ Servo ${target === 'AC' ? 'AC' : 'Light'} → cmd/${data.node_id}/${key} = "OFF"`
          : `ส่งคำสั่งปิด ${target === 'AC' ? 'AC' : 'Light'} → cmd/${data.node_id}/${key} = "OFF"`,
      );
    } catch (e) {
      lastCmdWasTestRef.current[key] = false;
      const msg = (e as Error).message;
      setError(msg);
      appendEvent(
        data.node_id,
        'error',
        'ERR',
        isTest
          ? `[TEST] ส่งคำสั่งทดสอบ Servo ${target} ไม่สำเร็จ: ${msg}`
          : `ส่งคำสั่งปิด ${target} ไม่สำเร็จ: ${msg}`,
      );
    } finally {
      setIsSending(false);
    }
  };

  const handleClearEvents = () => {
    setEventsByNode((prev) => ({ ...prev, [data.node_id]: [] }));
  };

  const lightText =
    data.lux != null
      ? (data.lux < 0 ? 'ไม่พบเซนเซอร์' : `${data.lux} Lux`)
      : data.light_raw != null
        ? (data.light_raw < 0 ? 'ไม่พบเซนเซอร์' : `ADC ${data.light_raw}`)
        : '-';

  const isWastingEnergy = data.state === 'ABSENT' && (data.ac === 'ON' || data.light === 'ON');

  const getStateBadge = (state: TelemetryData['state']) => {
    switch (state) {
      case 'AWAKE':
        return { label: 'มีคน - ตื่นอยู่', color: 'bg-emerald-100 text-emerald-700 border-emerald-300' };
      case 'SLEEPING':
        return { label: 'มีคน - นอนหลับ/นั่งนิ่ง', color: 'bg-blue-100 text-blue-700 border-blue-300' };
      case 'ABSENT':
        return { label: 'ไม่มีคนในห้อง (ABSENT)', color: 'bg-rose-100 text-rose-700 border-rose-300' };
      default: // gateway didn't send a state (e.g. AI not running yet)
        return { label: 'ยังไม่มีผล AI', color: 'bg-slate-200 text-slate-600 border-slate-300' };
    }
  };

  const badge = getStateBadge(data.state);

  return (
    <div className="min-h-dvh bg-slate-50 text-slate-900 px-3 py-4 sm:p-6 md:p-10 pb-[max(1.5rem,env(safe-area-inset-bottom))]">
      <div className="max-w-6xl mx-auto space-y-4 sm:space-y-6">
        
        {/* Header (พื้นหลังสีเขียว bg-green-600 คุมโทนเดียวกับการ์ด) */}
        <header className="flex flex-col lg:flex-row lg:items-center justify-between gap-3 sm:gap-4 bg-green-600 text-white p-4 sm:p-6 rounded-2xl shadow-xs">
          <div className="flex items-start justify-between gap-3 min-w-0">
            <div className="min-w-0">
              <h1 className="text-xl sm:text-2xl font-bold tracking-tight text-white">Airtomic Dashboard</h1>
              <p className="text-xs sm:text-sm text-green-100 mt-0.5">ระบบตรวจจับและป้องกันการลืมปิดไฟ-ปิดแอร์อัจฉริยะ</p>
            </div>
            <button
              type="button"
              onClick={() => signOut(auth)}
              title="ออกจากระบบ"
              aria-label="ออกจากระบบ"
              className="lg:hidden shrink-0 inline-flex items-center justify-center p-2.5 rounded-xl bg-green-700/80 hover:bg-green-800 active:bg-green-800 border border-green-500 text-white transition cursor-pointer"
            >
              <LogOut className="w-4 h-4" />
            </button>
          </div>
          <div className="flex flex-wrap items-center gap-x-2.5 gap-y-1.5 text-xs font-mono bg-green-700/80 text-white px-3 py-2 sm:px-4 rounded-xl border border-green-500">
            <span className="inline-flex items-center gap-1.5">
              <Radio className="w-3.5 h-3.5 sm:w-4 sm:h-4 text-emerald-300 animate-pulse shrink-0" />
              <span>GW: {data.gw}</span>
            </span>
            <span className="text-green-400" aria-hidden="true">|</span>
            <span>NODE: {data.node_id}</span>
            <span className="text-green-400" aria-hidden="true">|</span>
            <span>SEQ: #{data.seq}</span>
            <span className="text-green-400 hidden sm:inline" aria-hidden="true">|</span>
            <span className="w-full sm:w-auto pt-1.5 sm:pt-0 border-t border-green-600/70 sm:border-0 flex items-center justify-between sm:justify-start gap-2.5 text-green-100 sm:text-white">
              <span>อัปเดต {data.ts ? new Date(data.ts).toLocaleTimeString('th-TH') : '-'}</span>
              {nodeIds.length > 1 && (
                <select
                  aria-label="เลือก Node"
                  value={data.node_id}
                  onChange={(e) => setSelected(e.target.value)}
                  className="bg-green-800 text-white rounded-md px-2 py-1 text-xs border border-green-500/80 min-h-8 sm:min-h-0"
                >
                  {nodeIds.map((id) => (
                    <option key={id} value={id}>{id}</option>
                  ))}
                </select>
              )}
            </span>
            <button
              type="button"
              onClick={() => signOut(auth)}
              title="ออกจากระบบ"
              aria-label="ออกจากระบบ"
              className="hidden lg:inline-flex items-center justify-center p-1 -mr-1 rounded-md hover:bg-green-800/80 transition cursor-pointer"
            >
              <LogOut className="w-4 h-4" />
            </button>
          </div>
        </header>

        {error && (
          <div className="bg-amber-100 border border-amber-200 text-amber-800 rounded-xl p-3 text-xs sm:text-sm break-words">{error}</div>
        )}

        {/* Alert Banner */}
        {isWastingEnergy && (
          <div className="bg-rose-100 border border-rose-200 rounded-xl p-3.5 sm:p-4 flex items-center justify-between">
            <div className="flex items-start gap-2.5 sm:gap-3">
              <AlertTriangle className="w-5 h-5 sm:w-6 sm:h-6 text-rose-600 shrink-0 mt-0.5" />
              <div className="min-w-0">
                <h3 className="text-sm sm:text-base font-semibold text-rose-900">ตรวจพบการเปิดอุปกรณ์ทิ้งไว้โดยไม่มีคนอยู่!</h3>
                <p className="text-xs sm:text-sm text-rose-700 mt-0.5">AI ประเมินว่าไม่มีคนในห้อง (ความมั่นใจ {(data.conf * 100).toFixed(0)}%) กรุณาสั่งปิดอุปกรณ์</p>
              </div>
            </div>
          </div>
        )}

        {/* Top Section */}
        <div className="grid grid-cols-1 lg:grid-cols-3 gap-4 sm:gap-6">
          {/* AI Status Card */}
          <div className="lg:col-span-2 bg-slate-100 border border-slate-200 rounded-2xl p-4 sm:p-6 flex flex-col justify-between">
            <div className="flex flex-col sm:flex-row sm:items-start justify-between gap-3">
              <div className="min-w-0">
                <span className="text-xs uppercase tracking-wider text-slate-500 font-semibold">AI Room Classification</span>
                <div className="mt-2 flex flex-wrap items-center gap-2 sm:gap-3">
                  <span className={`px-3 py-1 rounded-full text-xs sm:text-sm font-medium border ${badge.color}`}>
                    {badge.label}
                  </span>
                  <span className="text-xs sm:text-sm text-slate-600">
                    Confidence: <strong className="text-slate-900">{(data.conf * 100).toFixed(1)}%</strong>
                  </span>
                </div>
              </div>
              <div className="flex items-center justify-between sm:block sm:text-right bg-white/80 sm:bg-transparent px-3 py-2 sm:p-0 rounded-xl border border-slate-200/80 sm:border-0 shrink-0">
                <span className="text-xs text-slate-500 flex items-center sm:justify-end gap-1">
                  <Bluetooth className="w-3.5 h-3.5 text-sky-600" /> BLE RSSI
                </span>
                <p className="text-base sm:text-lg font-mono font-semibold text-sky-600 whitespace-nowrap">{data.rssi} dBm</p>
              </div>
            </div>

            <div className="mt-4 sm:mt-6 pt-4 border-t border-slate-200 grid grid-cols-1 sm:grid-cols-3 gap-2 sm:gap-4 text-sm">
              <div className="flex items-center justify-between gap-2 sm:block bg-white/75 sm:bg-transparent px-3 py-2 sm:p-0 rounded-xl sm:rounded-none border border-slate-200/75 sm:border-0">
                <p className="text-xs sm:text-sm text-slate-500">PIR Motion</p>
                <p className="font-semibold text-slate-800 sm:mt-0.5 text-right sm:text-left shrink-0">{data.pir === 1 ? 'เคลื่อนไหว' : 'นิ่ง (0)'}</p>
              </div>
              <div className="flex items-center justify-between gap-2 sm:block bg-white/75 sm:bg-transparent px-3 py-2 sm:p-0 rounded-xl sm:rounded-none border border-slate-200/75 sm:border-0">
                <p className="text-xs sm:text-sm text-slate-500">ระยะหน้าประตู (HC-SR04)</p>
                <p className="font-semibold text-slate-800 sm:mt-0.5 text-right sm:text-left shrink-0">{data.dist} cm</p>
              </div>
              <div className="flex items-center justify-between gap-2 sm:block bg-white/75 sm:bg-transparent px-3 py-2 sm:p-0 rounded-xl sm:rounded-none border border-slate-200/75 sm:border-0">
                <p className="text-xs sm:text-sm text-slate-500">แรงสั่นแอร์ (SW-420)</p>
                <p className="font-semibold text-slate-800 sm:mt-0.5 text-right sm:text-left shrink-0">{data.vib === 1 ? 'กำลังทำงาน (1)' : 'หยุดนิ่ง (0)'}</p>
              </div>
            </div>
          </div>

          {/* Servo Control Card */}
          <div className="bg-green-600 border border-slate-200 rounded-2xl p-4 sm:p-6 flex flex-col justify-between space-y-3 sm:space-y-4">
            <div className="flex flex-wrap items-center justify-between gap-2">
              <span className="text-xs uppercase tracking-wider text-slate-50 font-semibold">Servo Actuator Control</span>
              <button
                type="button"
                role="switch"
                aria-checked={isServoTestMode}
                aria-label="เปิด-ปิดโหมดทดสอบ Servo"
                onClick={() => setIsServoTestMode((prev) => !prev)}
                className={`inline-flex items-center gap-2 px-3 py-1.5 sm:px-2.5 sm:py-1 rounded-full text-xs font-medium border transition cursor-pointer ${
                  isServoTestMode
                    ? 'bg-amber-300 text-slate-950 border-amber-200 shadow-xs'
                    : 'bg-green-700/80 text-green-50 border-green-500 hover:bg-green-700'
                }`}
              >
                <Wrench className="w-3.5 h-3.5" />
                <span>Test Servo</span>
                <span
                  aria-hidden="true"
                  className={`relative inline-flex h-4 w-7 items-center rounded-full transition-colors ${
                    isServoTestMode ? 'bg-slate-900' : 'bg-green-900/70'
                  }`}
                >
                  <span
                    className={`inline-block h-3 w-3 rounded-full bg-white transition-transform ${
                      isServoTestMode ? 'translate-x-3.5' : 'translate-x-0.5'
                    }`}
                  />
                </span>
              </button>
            </div>

            {isServoTestMode && (
              <div
                className={`rounded-xl px-3 py-2 text-xs leading-relaxed border ${
                  isActuatorNode
                    ? 'bg-amber-50 text-amber-900 border-amber-200'
                    : 'bg-rose-50 text-rose-800 border-rose-200'
                }`}
              >
                {isActuatorNode
                  ? 'โหมดทดสอบเปิดอยู่: กดปุ่มเพื่อสั่ง Servo ขยับ (0° → 90° → 0°) ได้แม้สถานะเป็น OFF'
                  : `โหนด ${data.node_id} ไม่มี Servo กายภาพ (Gateway สั่ง Servo เฉพาะ ${ACTUATOR_NODE_ID})`}
              </div>
            )}

            {/* กล่องควบคุมแอร์ */}
            <div className="flex items-center justify-between gap-3 bg-slate-100 p-3 sm:p-3.5 rounded-xl border border-slate-200 shadow-xs">
              <div className="min-w-0 flex-1">
                <p className="text-sm sm:text-base font-medium text-slate-900">เครื่องปรับอากาศ (AC)</p>
                <p className={`text-xs mt-0.5 leading-snug ${pendingCmd.ac ? 'text-sky-700 font-medium' : acCooldownSec > 0 ? 'text-amber-700 font-medium' : data.ac === 'ON' ? 'text-amber-600 font-medium' : 'text-slate-500'}`}>
                  {pendingCmd.ac
                    ? (isServoTestMode ? 'กำลังรอ Gateway ทดสอบ Servo...' : 'กำลังรอ Gateway รับคำสั่งปิด...')
                    : acCooldownSec > 0
                      ? `Servo กำลังพัก (รออีก ${acCooldownSec} วิ)`
                      : `สถานะ: ${data.ac === 'ON' ? 'เปิดอยู่ (ยืนยันจากแรงสั่น)' : 'ปิดแล้ว'}`}
                </p>
              </div>
              <button
                type="button"
                onClick={() => handleTurnOff('AC', isServoTestMode)}
                disabled={
                  isServoTestMode
                    ? !isActuatorNode || isSending || pendingCmd.ac || acCooldownSec > 0
                    : data.ac === 'OFF' || isSending || pendingCmd.ac || acCooldownSec > 0
                }
                className={`min-h-10 px-3.5 sm:px-4 py-2 rounded-lg text-sm font-medium text-white flex items-center justify-center gap-1.5 shrink-0 transition cursor-pointer active:scale-[0.98] disabled:cursor-not-allowed disabled:bg-slate-300 disabled:text-slate-500 ${
                  isServoTestMode
                    ? 'bg-amber-600 hover:bg-amber-500'
                    : 'bg-rose-600 hover:bg-rose-500'
                }`}
              >
                {isServoTestMode ? <Wrench className="w-4 h-4" /> : <Power className="w-4 h-4" />}
                {pendingCmd.ac
                  ? 'รอรับคำสั่ง'
                  : acCooldownSec > 0
                    ? `รอ ${acCooldownSec}s`
                    : isServoTestMode
                      ? 'ทดสอบ'
                      : 'สั่งปิด'}
              </button>
            </div>

            {/* กล่องควบคุมไฟ */}
            <div className="flex items-center justify-between gap-3 bg-slate-100 p-3 sm:p-3.5 rounded-xl border border-slate-200 shadow-xs">
              <div className="min-w-0 flex-1">
                <p className="text-sm sm:text-base font-medium text-slate-900">ไฟส่องสว่าง (Light)</p>
                <p className={`text-xs mt-0.5 leading-snug ${pendingCmd.light ? 'text-sky-700 font-medium' : lightCooldownSec > 0 ? 'text-amber-700 font-medium' : data.light === 'ON' ? 'text-amber-600 font-medium' : 'text-slate-500'}`}>
                  {pendingCmd.light
                    ? (isServoTestMode ? 'กำลังรอ Gateway ทดสอบ Servo...' : 'กำลังรอ Gateway รับคำสั่งปิด...')
                    : lightCooldownSec > 0
                      ? `Servo กำลังพัก (รออีก ${lightCooldownSec} วิ)`
                      : `สถานะ: ${data.light === 'ON' ? `เปิดอยู่ (${lightText})` : 'ปิดแล้ว'}`}
                </p>
              </div>
              <button
                type="button"
                onClick={() => handleTurnOff('LIGHT', isServoTestMode)}
                disabled={
                  isServoTestMode
                    ? !isActuatorNode || isSending || pendingCmd.light || lightCooldownSec > 0
                    : data.light === 'OFF' || isSending || pendingCmd.light || lightCooldownSec > 0
                }
                className={`min-h-10 px-3.5 sm:px-4 py-2 rounded-lg text-sm font-medium text-white flex items-center justify-center gap-1.5 shrink-0 transition cursor-pointer active:scale-[0.98] disabled:cursor-not-allowed disabled:bg-slate-300 disabled:text-slate-500 ${
                  isServoTestMode
                    ? 'bg-amber-600 hover:bg-amber-500'
                    : 'bg-rose-600 hover:bg-rose-500'
                }`}
              >
                {isServoTestMode ? <Wrench className="w-4 h-4" /> : <Power className="w-4 h-4" />}
                {pendingCmd.light
                  ? 'รอรับคำสั่ง'
                  : lightCooldownSec > 0
                    ? `รอ ${lightCooldownSec}s`
                    : isServoTestMode
                      ? 'ทดสอบ'
                      : 'สั่งปิด'}
              </button>
            </div>
          </div>
        </div>

        {/* Bottom Section: Environment Sensors */}
        <div className="grid grid-cols-2 lg:grid-cols-4 gap-3 sm:gap-4">
          <SensorCard icon={<Thermometer className="w-5 h-5 sm:w-6 sm:h-6 text-orange-500" />} title="อุณหภูมิหน้าแอร์" value={data.temp != null ? `${data.temp} °C` : '-'} sub={`DHT (${data.node_id})`} />
          <SensorCard icon={<Droplets className="w-5 h-5 sm:w-6 sm:h-6 text-cyan-600" />} title="ความชื้นสัมพัทธ์" value={data.hum != null ? `${data.hum} %` : '-'} sub={`DHT (${data.node_id})`} />
          <SensorCard icon={<Sun className="w-5 h-5 sm:w-6 sm:h-6 text-amber-500" />} title="ความสว่างในห้อง" value={lightText} sub={data.lux != null ? `BH1750 (${data.gw})` : `LDR (${data.gw})`} />
          <SensorCard icon={<CheckCircle2 className="w-5 h-5 sm:w-6 sm:h-6 text-emerald-600" />} title="ความปลอดภัยระบบ" value="Privacy-First" sub="No Camera / Non-Invasive" />
        </div>

        {/* System & Telemetry Logs */}
        <LogPanel
          nodeId={data.node_id}
          events={activeEvents}
          history={activeHistory}
          historyLoaded={activeHistoryLoaded}
          pendingCmd={pendingCmd}
          onClearEvents={handleClearEvents}
          onQueryHistoryRange={handleQueryHistoryRange}
        />

      </div>
    </div>
  );
}

function Login() {
  const [email, setEmail] = useState('');
  const [password, setPassword] = useState('');
  const [error, setError] = useState('');

  const submit = async (e: React.FormEvent) => {
    e.preventDefault();
    setError('');
    try {
      await signInWithEmailAndPassword(auth, email, password);
    } catch (err) {
      setError((err as Error).message);
    }
  };

  return (
    <Centered>
      <form onSubmit={submit} className="bg-white border border-slate-200 rounded-2xl p-5 sm:p-6 w-full max-w-sm space-y-3.5 shadow-xs">
        <div>
          <h1 className="text-xl font-bold text-green-700">Airtomic Dashboard</h1>
          <p className="text-xs text-slate-500 mt-0.5">เข้าสู่ระบบเพื่อดูข้อมูลและควบคุมอุปกรณ์</p>
        </div>
        <input
          type="email"
          required
          aria-label="อีเมล"
          placeholder="อีเมล"
          autoComplete="username"
          value={email}
          onChange={(e) => setEmail(e.target.value)}
          className="w-full border border-slate-300 rounded-lg px-3 py-2.5 text-base sm:text-sm text-slate-900 focus:outline-none focus:ring-2 focus:ring-green-500/40 focus:border-green-600"
        />
        <input
          type="password"
          required
          aria-label="รหัสผ่าน"
          placeholder="รหัสผ่าน"
          autoComplete="current-password"
          value={password}
          onChange={(e) => setPassword(e.target.value)}
          className="w-full border border-slate-300 rounded-lg px-3 py-2.5 text-base sm:text-sm text-slate-900 focus:outline-none focus:ring-2 focus:ring-green-500/40 focus:border-green-600"
        />
        {error && <p className="text-sm text-rose-600 break-words">{error}</p>}
        <button
          type="submit"
          className="w-full min-h-11 bg-green-600 hover:bg-green-500 active:bg-green-700 text-white rounded-lg py-2.5 text-base sm:text-sm font-medium transition cursor-pointer"
        >
          เข้าสู่ระบบ
        </button>
      </form>
    </Centered>
  );
}

function Centered({ children }: { children: React.ReactNode }) {
  return <div className="min-h-dvh bg-slate-50 text-slate-700 flex items-center justify-center p-4 sm:p-6">{children}</div>;
}

function SensorCard({ icon, title, value, sub }: { icon: React.ReactNode; title: string; value: string; sub: string }) {
  return (
    <div className="bg-green-600 border border-slate-200 rounded-xl p-3.5 sm:p-5 flex flex-col sm:flex-row items-start sm:items-center gap-2.5 sm:gap-4">
      <div className="p-2 sm:p-3 bg-white rounded-lg border border-slate-200 shadow-xs shrink-0">{icon}</div>
      <div className="min-w-0 w-full">
        <p className="text-xs text-green-100 leading-tight">{title}</p>
        <p className="text-lg sm:text-xl font-bold text-white mt-0.5 leading-tight break-words">{value}</p>
        <p className="text-[11px] text-green-100/90 mt-0.5 leading-snug break-words">{sub}</p>
      </div>
    </div>
  );
}