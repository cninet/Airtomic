'use client';

import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Activity,
  CalendarRange,
  Clock,
  Download,
  History,
  Radio,
  RefreshCw,
  ScrollText,
  Search,
  Trash2,
} from 'lucide-react';
import { ActivityLogEntry, HistoryEntry, LogLevel, TelemetryData } from '@/interfaces';

type LogTab = 'all' | 'events' | 'history';
type LogMode = 'live' | 'range';
type StateFilter = 'ALL' | 'AWAKE' | 'SLEEPING' | 'ABSENT' | 'WASTING';
type PresetKey = '15m' | '1h' | '6h' | '24h' | 'today';

interface LogPanelProps {
  nodeId: string;
  events: ActivityLogEntry[];
  history: HistoryEntry[];
  historyLoaded: boolean;
  pendingCmd: { ac: boolean; light: boolean };
  onClearEvents: () => void;
  onQueryHistoryRange: (nodeId: string, startMs: number, endMs: number) => Promise<HistoryEntry[]>;
}

interface UnifiedRow {
  id: string;
  ts: number;
  level: LogLevel;
  tag: string;
  message: string;
  state?: TelemetryData['state'];
  wasting?: boolean;
}

interface RangeQueryState {
  nodeId: string;
  startMs: number;
  endMs: number;
  rows: HistoryEntry[];
  loading: boolean;
  error: string;
  queried: boolean;
}

const PAGE_SIZE = 100;

const LEVEL_STYLES: Record<LogLevel, string> = {
  info: 'bg-slate-200 text-slate-700',
  cmd: 'bg-sky-100 text-sky-700',
  ok: 'bg-emerald-100 text-emerald-700',
  state: 'bg-indigo-100 text-indigo-700',
  warn: 'bg-amber-100 text-amber-800',
  error: 'bg-rose-100 text-rose-700',
};

function pad2(n: number): string {
  return String(n).padStart(2, '0');
}

function toDateTimeLocalInput(ms: number): string {
  const d = new Date(ms);
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}T${pad2(d.getHours())}:${pad2(d.getMinutes())}`;
}

function parseDateTimeLocal(value: string, isEnd: boolean): number | null {
  if (!value) return null;
  const parsed = new Date(value).getTime();
  if (!Number.isFinite(parsed)) return null;
  if (!isEnd) return parsed;
  // Minute-precision datetime-local (YYYY-MM-DDTHH:mm) should include the entire end minute.
  return value.length <= 16 ? parsed + 59_999 : parsed + 999;
}

function formatDateTime(ts?: number): string {
  if (!ts) return '-';
  const d = new Date(ts);
  return `${pad2(d.getDate())}/${pad2(d.getMonth() + 1)} ${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`;
}

function formatFullDateTime(ts?: number): string {
  if (!ts) return '-';
  return new Date(ts).toLocaleString('th-TH', {
    year: 'numeric',
    month: '2-digit',
    day: '2-digit',
    hour: '2-digit',
    minute: '2-digit',
    second: '2-digit',
  });
}

function formatFilenameTimestamp(ms: number): string {
  const d = new Date(ms);
  return `${d.getFullYear()}${pad2(d.getMonth() + 1)}${pad2(d.getDate())}_${pad2(d.getHours())}${pad2(d.getMinutes())}`;
}

function formatLightShort(item: TelemetryData): string {
  if (item.lux != null) return item.lux < 0 ? 'N/A' : `${item.lux} Lux`;
  if (item.light_raw != null) return item.light_raw < 0 ? 'N/A' : `ADC ${item.light_raw}`;
  return '-';
}

function isWastingRecord(item: TelemetryData): boolean {
  return item.state === 'ABSENT' && (item.ac === 'ON' || item.light === 'ON');
}

function formatTelemetrySummary(h: HistoryEntry): string {
  const temp = h.temp != null ? `${h.temp.toFixed(1)}°C` : 'N/A';
  const hum = h.hum != null ? `${h.hum.toFixed(0)}%` : 'N/A';
  const pir = h.pir == null ? '-' : h.pir < 0 ? 'warmup' : String(h.pir);
  const dist = h.dist != null && h.dist >= 0 ? `${h.dist.toFixed(1)}cm` : 'N/A';
  const conf = h.conf != null ? `${(h.conf * 100).toFixed(0)}%` : '-';
  return `#${h.seq} | ${h.state ?? '-'} (${conf}) | AC=${h.ac ?? '-'} Light=${h.light ?? '-'} | T=${temp} H=${hum} | PIR=${pir} Dist=${dist} Vib=${h.vib ?? '-'} ${formatLightShort(h)}`;
}

function stateBadgeClass(state?: TelemetryData['state']): string {
  switch (state) {
    case 'AWAKE':
      return 'bg-emerald-100 text-emerald-700';
    case 'SLEEPING':
      return 'bg-blue-100 text-blue-700';
    case 'ABSENT':
      return 'bg-rose-100 text-rose-700';
    default:
      return 'bg-slate-200 text-slate-600';
  }
}

function deriveEventsFromHistory(nodeId: string, rows: HistoryEntry[]): ActivityLogEntry[] {
  if (rows.length === 0) return [];
  const asc = [...rows].sort((a, b) => (a.ts ?? 0) - (b.ts ?? 0) || a.seq - b.seq);
  const derived: ActivityLogEntry[] = [];

  for (let i = 1; i < asc.length; i += 1) {
    const prev = asc[i - 1];
    const curr = asc[i];
    const ts = curr.ts ?? 0;

    if (prev.state !== curr.state) {
      const confText = curr.conf != null ? ` (ความมั่นใจ ${(curr.conf * 100).toFixed(0)}%)` : '';
      derived.push({
        id: `hist-ev-state-${curr.id}`,
        nodeId,
        ts,
        level: curr.state === 'ABSENT' ? 'warn' : 'state',
        tag: 'STATE',
        message: `สถานะห้องเปลี่ยน: ${prev.state ?? '-'} → ${curr.state ?? '-'}${confText}`,
      });
    }
    if (prev.ac !== curr.ac) {
      derived.push({
        id: `hist-ev-ac-${curr.id}`,
        nodeId,
        ts,
        level: curr.ac === 'OFF' ? 'ok' : 'state',
        tag: 'AC',
        message: `เครื่องปรับอากาศ (AC): ${prev.ac ?? '-'} → ${curr.ac ?? '-'}`,
      });
    }
    if (prev.light !== curr.light) {
      derived.push({
        id: `hist-ev-light-${curr.id}`,
        nodeId,
        ts,
        level: curr.light === 'OFF' ? 'ok' : 'state',
        tag: 'LIGHT',
        message: `ไฟส่องสว่าง (Light): ${prev.light ?? '-'} → ${curr.light ?? '-'}`,
      });
    }
    if (!isWastingRecord(prev) && isWastingRecord(curr)) {
      derived.push({
        id: `hist-ev-waste-${curr.id}`,
        nodeId,
        ts,
        level: 'warn',
        tag: 'ALERT',
        message: `ตรวจพบห้องว่างแต่เปิดอุปกรณ์ทิ้งไว้ (AC: ${curr.ac}, Light: ${curr.light})`,
      });
    }
  }

  return derived.reverse();
}

function csvCell(v: unknown): string {
  if (v == null) return '';
  const str = String(v);
  return /[",\n\r]/.test(str) ? `"${str.replace(/"/g, '""')}"` : str;
}

export default function LogPanel({
  nodeId,
  events,
  history,
  historyLoaded,
  pendingCmd,
  onClearEvents,
  onQueryHistoryRange,
}: LogPanelProps) {
  const [tab, setTab] = useState<LogTab>('all');
  const [mode, setMode] = useState<LogMode>('live');
  const [stateFilter, setStateFilter] = useState<StateFilter>('ALL');
  const [searchText, setSearchText] = useState('');
  const [visibleCount, setVisibleCount] = useState(PAGE_SIZE);

  const [startInput, setStartInput] = useState(() => toDateTimeLocalInput(Date.now() - 60 * 60 * 1000));
  const [endInput, setEndInput] = useState(() => toDateTimeLocalInput(Date.now()));
  const [formError, setFormError] = useState('');

  const [rangeState, setRangeState] = useState<RangeQueryState>({
    nodeId: '',
    startMs: 0,
    endMs: 0,
    rows: [],
    loading: false,
    error: '',
    queried: false,
  });

  const requestIdRef = useRef(0);

  const executeRangeQuery = useCallback(
    async (targetNodeId: string, startMs: number, endMs: number) => {
      if (startMs > endMs) {
        setFormError('เวลาเริ่มต้นต้องน้อยกว่าหรือเท่ากับเวลาสิ้นสุด');
        return;
      }

      const reqId = ++requestIdRef.current;
      setFormError('');
      setMode('range');
      setVisibleCount(PAGE_SIZE);
      setRangeState({
        nodeId: targetNodeId,
        startMs,
        endMs,
        rows: [],
        loading: true,
        error: '',
        queried: true,
      });

      try {
        const rows = await onQueryHistoryRange(targetNodeId, startMs, endMs);
        if (requestIdRef.current !== reqId) return;
        setRangeState({
          nodeId: targetNodeId,
          startMs,
          endMs,
          rows,
          loading: false,
          error: '',
          queried: true,
        });
      } catch (err) {
        if (requestIdRef.current !== reqId) return;
        setRangeState({
          nodeId: targetNodeId,
          startMs,
          endMs,
          rows: [],
          loading: false,
          error: (err as Error).message,
          queried: true,
        });
      }
    },
    [onQueryHistoryRange],
  );

  // If the user switches nodes while viewing a historical range, re-fetch that range for the new node.
  useEffect(() => {
    if (mode !== 'range' || !rangeState.queried || !nodeId || rangeState.nodeId === nodeId) {
      return;
    }
    const { startMs, endMs } = rangeState;
    const reqId = ++requestIdRef.current;
    let cancelled = false;

    onQueryHistoryRange(nodeId, startMs, endMs)
      .then((rows) => {
        if (cancelled || requestIdRef.current !== reqId) return;
        setRangeState({
          nodeId,
          startMs,
          endMs,
          rows,
          loading: false,
          error: '',
          queried: true,
        });
      })
      .catch((err: unknown) => {
        if (cancelled || requestIdRef.current !== reqId) return;
        setRangeState({
          nodeId,
          startMs,
          endMs,
          rows: [],
          loading: false,
          error: (err as Error).message,
          queried: true,
        });
      });

    return () => {
      cancelled = true;
    };
  }, [mode, nodeId, rangeState, onQueryHistoryRange]);

  const handleRangeSubmit = (e: React.FormEvent) => {
    e.preventDefault();
    const startMs = parseDateTimeLocal(startInput, false);
    const endMs = parseDateTimeLocal(endInput, true);
    if (startMs == null || endMs == null) {
      setFormError('กรุณาเลือกวันและเวลาเริ่มต้น–สิ้นสุดให้ครบถ้วน');
      return;
    }
    void executeRangeQuery(nodeId, startMs, endMs);
  };

  const handleQuickPresetClick = (e: React.MouseEvent<HTMLButtonElement>) => {
    const preset = e.currentTarget.dataset.preset as PresetKey | undefined;
    if (!preset) return;
    const now = Date.now();
    let startMs = now - 60 * 60 * 1000;
    if (preset === '15m') startMs = now - 15 * 60 * 1000;
    else if (preset === '1h') startMs = now - 60 * 60 * 1000;
    else if (preset === '6h') startMs = now - 6 * 60 * 60 * 1000;
    else if (preset === '24h') startMs = now - 24 * 60 * 60 * 1000;
    else if (preset === 'today') {
      const startOfDay = new Date(now);
      startOfDay.setHours(0, 0, 0, 0);
      startMs = startOfDay.getTime();
    }

    setStartInput(toDateTimeLocalInput(startMs));
    setEndInput(toDateTimeLocalInput(now));
    void executeRangeQuery(nodeId, startMs, now);
  };

  const handleSwitchToLive = () => {
    ++requestIdRef.current;
    setMode('live');
    setFormError('');
    setVisibleCount(PAGE_SIZE);
  };

  const isSwitchingNode = mode === 'range' && rangeState.queried && rangeState.nodeId !== nodeId;
  const isRangeLoading = rangeState.loading || isSwitchingNode;
  const currentHistory = useMemo(
    () => (mode === 'live' ? history : rangeState.nodeId === nodeId ? rangeState.rows : []),
    [mode, history, rangeState.nodeId, rangeState.rows, nodeId],
  );
  const isCurrentHistoryReady = mode === 'live' ? historyLoaded : rangeState.queried && !isRangeLoading;

  const currentEvents = useMemo<ActivityLogEntry[]>(() => {
    if (mode === 'live') return events;
    const derived = deriveEventsFromHistory(nodeId, currentHistory);
    // Merge any in-session command/ack/error events that fall inside the selected time range.
    const inRangeCmdEvents = events.filter(
      (ev) =>
        (ev.tag === 'CMD' || ev.tag === 'ACK' || ev.tag === 'ERR') &&
        ev.ts >= rangeState.startMs &&
        ev.ts <= rangeState.endMs,
    );
    return [...derived, ...inRangeCmdEvents].sort((a, b) => b.ts - a.ts);
  }, [mode, events, nodeId, currentHistory, rangeState.startMs, rangeState.endMs]);

  const normalizedSearch = searchText.trim().toLowerCase();

  const filteredHistory = useMemo(() => {
    return currentHistory.filter((h) => {
      if (stateFilter === 'WASTING' && !isWastingRecord(h)) return false;
      if (
        (stateFilter === 'AWAKE' || stateFilter === 'SLEEPING' || stateFilter === 'ABSENT') &&
        h.state !== stateFilter
      ) {
        return false;
      }
      if (!normalizedSearch) return true;
      const hay = `${formatDateTime(h.ts)} ${formatTelemetrySummary(h)}`.toLowerCase();
      return hay.includes(normalizedSearch);
    });
  }, [currentHistory, stateFilter, normalizedSearch]);

  const filteredEvents = useMemo(() => {
    return currentEvents.filter((ev) => {
      if (stateFilter === 'WASTING' && ev.tag !== 'ALERT') return false;
      if (
        (stateFilter === 'AWAKE' || stateFilter === 'SLEEPING' || stateFilter === 'ABSENT') &&
        !ev.message.includes(stateFilter)
      ) {
        return false;
      }
      if (!normalizedSearch) return true;
      const hay = `${formatDateTime(ev.ts)} ${ev.tag} ${ev.message}`.toLowerCase();
      return hay.includes(normalizedSearch);
    });
  }, [currentEvents, stateFilter, normalizedSearch]);

  const unifiedRows = useMemo<UnifiedRow[]>(() => {
    const eventRows: UnifiedRow[] = filteredEvents.map((ev) => ({
      id: `ev-${ev.id}`,
      ts: ev.ts,
      level: ev.level,
      tag: ev.tag,
      message: ev.message,
    }));
    const historyRows: UnifiedRow[] = filteredHistory.map((h) => ({
      id: `hist-${h.id}`,
      ts: h.ts ?? 0,
      level: isWastingRecord(h) ? 'warn' : 'info',
      tag: 'DATA',
      message: formatTelemetrySummary(h),
      state: h.state,
      wasting: isWastingRecord(h),
    }));
    return [...eventRows, ...historyRows].sort((a, b) => b.ts - a.ts);
  }, [filteredEvents, filteredHistory]);

  const rangeSummary = useMemo(() => {
    if (currentHistory.length === 0) return null;
    let awake = 0;
    let sleeping = 0;
    let absent = 0;
    let wasting = 0;
    let tempMin = Infinity;
    let tempMax = -Infinity;

    for (const h of currentHistory) {
      if (h.state === 'AWAKE') awake += 1;
      else if (h.state === 'SLEEPING') sleeping += 1;
      else if (h.state === 'ABSENT') absent += 1;
      if (isWastingRecord(h)) wasting += 1;
      if (h.temp != null && Number.isFinite(h.temp)) {
        if (h.temp < tempMin) tempMin = h.temp;
        if (h.temp > tempMax) tempMax = h.temp;
      }
    }

    return {
      total: currentHistory.length,
      awake,
      sleeping,
      absent,
      wasting,
      tempRange: Number.isFinite(tempMin) ? `${tempMin.toFixed(1)}–${tempMax.toFixed(1)}°C` : null,
    };
  }, [currentHistory]);

  const handleExportCsv = () => {
    if (filteredHistory.length === 0) return;
    const asc = [...filteredHistory].sort((a, b) => (a.ts ?? 0) - (b.ts ?? 0) || a.seq - b.seq);
    const headers = [
      'timestamp_local',
      'ts_ms',
      'node_id',
      'seq',
      'state',
      'conf',
      'ac',
      'light',
      'temp',
      'hum',
      'pir',
      'dist',
      'vib',
      'light_raw',
      'lux',
      'rssi',
    ];
    const lines = [headers.join(',')];
    for (const h of asc) {
      lines.push(
        [
          h.ts ? formatFullDateTime(h.ts) : '',
          h.ts ?? '',
          h.node_id,
          h.seq,
          h.state ?? '',
          h.conf ?? '',
          h.ac ?? '',
          h.light ?? '',
          h.temp ?? '',
          h.hum ?? '',
          h.pir ?? '',
          h.dist ?? '',
          h.vib ?? '',
          h.light_raw ?? '',
          h.lux ?? '',
          h.rssi ?? '',
        ]
          .map(csvCell)
          .join(','),
      );
    }

    const blob = new Blob([`\uFEFF${lines.join('\r\n')}`], { type: 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    const rangeTag =
      mode === 'range' && rangeState.startMs && rangeState.endMs
        ? `${formatFilenameTimestamp(rangeState.startMs)}_to_${formatFilenameTimestamp(rangeState.endMs)}`
        : `live_${formatFilenameTimestamp(Date.now())}`;
    a.href = url;
    a.download = `airtomic_${nodeId}_${rangeTag}.csv`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(url);
  };

  const activePendingLabels: string[] = [];
  if (pendingCmd.ac) activePendingLabels.push('AC OFF');
  if (pendingCmd.light) activePendingLabels.push('LIGHT OFF');

  const activeListLength =
    tab === 'history' ? filteredHistory.length : tab === 'events' ? filteredEvents.length : unifiedRows.length;
  const visibleHistory = filteredHistory.slice(0, visibleCount);
  const visibleConsoleRows = (tab === 'all' ? unifiedRows : filteredEvents).slice(0, visibleCount);
  const remainingCount = Math.max(0, activeListLength - visibleCount);

  return (
    <section className="bg-white border border-slate-200 rounded-2xl p-4 sm:p-6 shadow-xs space-y-3.5 sm:space-y-4">
      {/* Header Row */}
      <div className="flex flex-col lg:flex-row lg:items-center justify-between gap-3">
        <div className="space-y-2 min-w-0">
          <div className="flex items-start gap-2.5 min-w-0">
            <div className="p-2 bg-green-100 text-green-700 rounded-lg shrink-0 mt-0.5">
              <ScrollText className="w-4 h-4" />
            </div>
            <div className="min-w-0">
              <h2 className="text-sm sm:text-base font-semibold text-slate-900 flex items-center gap-1.5 sm:gap-2 flex-wrap">
                <span>System &amp; Telemetry Logs</span>
                <span className="text-xs font-mono font-normal px-2 py-0.5 rounded bg-slate-100 text-slate-600 border border-slate-200">
                  {nodeId}
                </span>
                {mode === 'live' ? (
                  <span className="inline-flex items-center gap-1 text-[11px] font-medium px-2 py-0.5 rounded-full bg-emerald-100 text-emerald-700 border border-emerald-200">
                    <Radio className="w-3 h-3 animate-pulse" />
                    Live
                  </span>
                ) : (
                  <span className="inline-flex items-center gap-1 text-[11px] font-medium px-2 py-0.5 rounded-full bg-sky-100 text-sky-700 border border-sky-200">
                    <CalendarRange className="w-3 h-3" />
                    ช่วงเวลา
                  </span>
                )}
              </h2>
              <p className="text-xs text-slate-500 mt-0.5 leading-snug">
                {mode === 'live'
                  ? `แสดงข้อมูลล่าสุดแบบ Real-time จาก Firebase (${history.length} รายการล่าสุด)`
                  : rangeState.queried
                    ? `ช่วง ${formatDateTime(rangeState.startMs)} – ${formatDateTime(rangeState.endMs)} (พบ ${currentHistory.length.toLocaleString()} รายการ)`
                    : 'เลือกช่วงเวลาเริ่มต้น–สิ้นสุดเพื่อดูประวัติย้อนหลัง'}
              </p>
            </div>
          </div>
          {activePendingLabels.length > 0 && (
            <span className="inline-flex items-center gap-1.5 text-xs font-medium px-2.5 py-1 rounded-full bg-amber-100 text-amber-800 border border-amber-200 animate-pulse">
              <Clock className="w-3.5 h-3.5 shrink-0" />
              <span>รอ Gateway รับคำสั่ง: {activePendingLabels.join(', ')}</span>
            </span>
          )}
        </div>

        {/* Mode Switch + Actions */}
        <div className="flex flex-col sm:flex-row sm:items-center gap-2 flex-wrap">
          <div className="grid grid-cols-2 sm:inline-flex rounded-lg bg-slate-100 p-1 border border-slate-200 text-xs font-medium w-full sm:w-auto">
            <button
              type="button"
              onClick={handleSwitchToLive}
              className={`px-3 py-2 sm:py-1.5 rounded-md transition inline-flex items-center justify-center gap-1.5 cursor-pointer ${
                mode === 'live' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
              }`}
            >
              <Radio className="w-3.5 h-3.5 shrink-0" />
              <span>ล่าสุด (Live)</span>
            </button>
            <button
              type="button"
              onClick={() => {
                setMode('range');
                setVisibleCount(PAGE_SIZE);
              }}
              className={`px-3 py-2 sm:py-1.5 rounded-md transition inline-flex items-center justify-center gap-1.5 cursor-pointer ${
                mode === 'range' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
              }`}
            >
              <CalendarRange className="w-3.5 h-3.5 shrink-0" />
              <span>เลือกช่วงเวลา</span>
            </button>
          </div>

          <div className="flex items-center gap-2 w-full sm:w-auto">
            <button
              type="button"
              onClick={handleExportCsv}
              disabled={filteredHistory.length === 0 || isRangeLoading}
              title="ดาวน์โหลดประวัติเซนเซอร์เป็นไฟล์ CSV"
              className="flex-1 sm:flex-initial justify-center px-3 py-2 sm:px-2.5 sm:py-1.5 rounded-lg text-xs font-medium text-slate-700 hover:text-green-700 bg-slate-100 hover:bg-green-50 border border-slate-200 transition inline-flex items-center gap-1.5 cursor-pointer disabled:opacity-40 disabled:pointer-events-none"
            >
              <Download className="w-3.5 h-3.5 shrink-0" />
              <span>Export CSV ({filteredHistory.length.toLocaleString()})</span>
            </button>

            {mode === 'live' && events.length > 0 && tab !== 'history' && (
              <button
                type="button"
                onClick={onClearEvents}
                title="ล้างเหตุการณ์ในเซสชันนี้"
                className="flex-1 sm:flex-initial justify-center px-3 py-2 sm:px-2.5 sm:py-1.5 rounded-lg text-xs font-medium text-slate-600 hover:text-rose-600 bg-slate-100 hover:bg-rose-50 border border-slate-200 transition inline-flex items-center gap-1.5 cursor-pointer"
              >
                <Trash2 className="w-3.5 h-3.5 shrink-0" />
                <span>ล้างเหตุการณ์</span>
              </button>
            )}
          </div>
        </div>
      </div>

      {/* Time Range Selector Bar (collapsible in live mode on mobile to save vertical space) */}
      <form
        onSubmit={handleRangeSubmit}
        className={`${mode === 'range' ? 'block' : 'hidden md:block'} bg-slate-50 border border-slate-200 rounded-xl p-3 sm:p-3.5 space-y-2.5`}
      >
        <div className="flex flex-col xl:flex-row xl:items-end gap-3 justify-between">
          <div className="grid grid-cols-1 sm:grid-cols-2 gap-2.5 flex-1">
            <label className="block space-y-1 min-w-0">
              <span className="text-[11px] font-medium text-slate-600">ตั้งแต่เวลา</span>
              <input
                type="datetime-local"
                value={startInput}
                onChange={(e) => {
                  setStartInput(e.target.value);
                  setFormError('');
                }}
                className="w-full min-w-0 max-w-full bg-white border border-slate-300 rounded-lg px-2.5 py-2 sm:py-1.5 text-base sm:text-xs font-mono text-slate-800 focus:outline-none focus:ring-2 focus:ring-green-500/40 focus:border-green-600"
              />
            </label>
            <label className="block space-y-1 min-w-0">
              <span className="text-[11px] font-medium text-slate-600">ถึงเวลา</span>
              <input
                type="datetime-local"
                value={endInput}
                onChange={(e) => {
                  setEndInput(e.target.value);
                  setFormError('');
                }}
                className="w-full min-w-0 max-w-full bg-white border border-slate-300 rounded-lg px-2.5 py-2 sm:py-1.5 text-base sm:text-xs font-mono text-slate-800 focus:outline-none focus:ring-2 focus:ring-green-500/40 focus:border-green-600"
              />
            </label>
          </div>

          <div className="flex flex-col sm:flex-row sm:items-center gap-2.5 sm:gap-2 flex-wrap">
            <button
              type="submit"
              disabled={isRangeLoading}
              className="w-full sm:w-auto justify-center px-3.5 py-2.5 sm:py-1.5 rounded-lg text-sm sm:text-xs font-medium bg-green-600 hover:bg-green-500 text-white transition inline-flex items-center gap-1.5 cursor-pointer disabled:opacity-60"
            >
              {isRangeLoading ? (
                <RefreshCw className="w-3.5 h-3.5 animate-spin" />
              ) : (
                <Search className="w-3.5 h-3.5" />
              )}
              {isRangeLoading ? 'กำลังค้นหา...' : 'ค้นหาช่วงเวลา'}
            </button>

            <div className="flex items-center gap-1.5 sm:gap-1 flex-wrap text-xs sm:text-[11px]">
              <span className="text-slate-500 mr-0.5">ด่วน:</span>
              {(
                [
                  ['15m', '15 นาที'],
                  ['1h', '1 ชม.'],
                  ['6h', '6 ชม.'],
                  ['24h', '24 ชม.'],
                  ['today', 'วันนี้'],
                ] as readonly [PresetKey, string][]
              ).map(([key, label]) => (
                <button
                  key={key}
                  type="button"
                  data-preset={key}
                  disabled={isRangeLoading}
                  onClick={handleQuickPresetClick}
                  className="px-2.5 py-1.5 sm:px-2 sm:py-1 rounded-md bg-white hover:bg-green-50 text-slate-700 hover:text-green-700 border border-slate-200 transition cursor-pointer disabled:opacity-50"
                >
                  {label}
                </button>
              ))}
            </div>
          </div>
        </div>

        {(formError || (mode === 'range' && rangeState.error)) && (
          <p className="text-xs text-rose-600 font-medium break-words">
            {formError || `โหลดข้อมูลช่วงเวลาไม่สำเร็จ: ${rangeState.error}`}
          </p>
        )}

        {mode === 'range' && rangeSummary && !isRangeLoading && (
          <div className="pt-2 border-t border-slate-200 flex items-center gap-x-4 gap-y-1 flex-wrap text-xs text-slate-600">
            <span>
              รวม <strong className="text-slate-900">{rangeSummary.total.toLocaleString()}</strong> แถว
            </span>
            <span className="text-emerald-700">
              AWAKE: <strong>{rangeSummary.awake.toLocaleString()}</strong>
            </span>
            <span className="text-blue-700">
              SLEEPING: <strong>{rangeSummary.sleeping.toLocaleString()}</strong>
            </span>
            <span className="text-rose-700">
              ABSENT: <strong>{rangeSummary.absent.toLocaleString()}</strong>
            </span>
            <span className="text-amber-700">
              เปิดทิ้งไว้: <strong>{rangeSummary.wasting.toLocaleString()}</strong>
            </span>
            {rangeSummary.tempRange && (
              <span>
                อุณหภูมิ: <strong className="text-slate-800">{rangeSummary.tempRange}</strong>
              </span>
            )}
          </div>
        )}
      </form>

      {/* Tabs & Filters */}
      <div className="flex flex-col md:flex-row md:items-center justify-between gap-2.5">
        <div className="grid grid-cols-3 md:inline-flex rounded-lg bg-slate-100 p-1 border border-slate-200 text-xs font-medium w-full md:w-auto">
          <button
            type="button"
            onClick={() => {
              setTab('all');
              setVisibleCount(PAGE_SIZE);
            }}
            className={`px-2 md:px-3 py-2 md:py-1.5 rounded-md transition inline-flex items-center justify-center gap-1 cursor-pointer min-w-0 ${
              tab === 'all' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
            }`}
          >
            <span className="truncate">ทั้งหมด ({unifiedRows.length.toLocaleString()})</span>
          </button>
          <button
            type="button"
            onClick={() => {
              setTab('events');
              setVisibleCount(PAGE_SIZE);
            }}
            className={`px-2 md:px-3 py-2 md:py-1.5 rounded-md transition inline-flex items-center justify-center gap-1 cursor-pointer min-w-0 ${
              tab === 'events' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
            }`}
          >
            <Activity className="w-3.5 h-3.5 shrink-0 hidden sm:inline" />
            <span className="truncate">
              เหตุการณ์<span className="hidden sm:inline"> &amp; คำสั่ง</span> ({filteredEvents.length.toLocaleString()})
            </span>
          </button>
          <button
            type="button"
            onClick={() => {
              setTab('history');
              setVisibleCount(PAGE_SIZE);
            }}
            className={`px-2 md:px-3 py-2 md:py-1.5 rounded-md transition inline-flex items-center justify-center gap-1 cursor-pointer min-w-0 ${
              tab === 'history' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
            }`}
          >
            <History className="w-3.5 h-3.5 shrink-0 hidden sm:inline" />
            <span className="truncate">
              ประวัติ<span className="hidden sm:inline">เซนเซอร์</span> ({filteredHistory.length.toLocaleString()})
            </span>
          </button>
        </div>

        <div className="flex flex-col sm:flex-row sm:items-center gap-2 w-full md:w-auto">
          <select
            aria-label="กรองตามสถานะ"
            value={stateFilter}
            onChange={(e) => {
              setStateFilter(e.target.value as StateFilter);
              setVisibleCount(PAGE_SIZE);
            }}
            className="w-full sm:w-auto bg-white border border-slate-300 rounded-lg px-2.5 py-2 sm:py-1.5 text-base sm:text-xs text-slate-700 focus:outline-none focus:ring-2 focus:ring-green-500/40 focus:border-green-600"
          >
            <option value="ALL">ทุกสถานะ</option>
            <option value="AWAKE">AWAKE</option>
            <option value="SLEEPING">SLEEPING</option>
            <option value="ABSENT">ABSENT</option>
            <option value="WASTING">ห้องว่าง + เปิดอุปกรณ์ทิ้งไว้</option>
          </select>

          <div className="relative w-full sm:w-56">
            <Search className="w-4 h-4 sm:w-3.5 sm:h-3.5 text-slate-400 absolute left-2.5 top-1/2 -translate-y-1/2 pointer-events-none" />
            <input
              type="text"
              value={searchText}
              onChange={(e) => {
                setSearchText(e.target.value);
                setVisibleCount(PAGE_SIZE);
              }}
              placeholder="ค้นหา #seq, แท็ก, ข้อความ..."
              className="w-full bg-white border border-slate-300 rounded-lg pl-8 pr-2.5 py-2 sm:py-1.5 text-base sm:text-xs text-slate-700 placeholder:text-slate-400 focus:outline-none focus:ring-2 focus:ring-green-500/40 focus:border-green-600"
            />
          </div>
        </div>
      </div>

      {/* Log Content */}
      {tab === 'history' ? (
        <>
          {/* Mobile Card List (< md) */}
          <div className="md:hidden max-h-[28rem] overflow-y-auto rounded-xl border border-slate-200 divide-y divide-slate-200 bg-white">
            {!isCurrentHistoryReady ? (
              <p className="py-8 px-4 text-center text-xs text-slate-400">
                {mode === 'range' && !rangeState.queried
                  ? 'เลือกวัน-เวลาแล้วกด "ค้นหาช่วงเวลา" หรือกดปุ่มด่วนด้านบน'
                  : 'กำลังโหลดประวัติจาก Firebase...'}
              </p>
            ) : visibleHistory.length === 0 ? (
              <p className="py-8 px-4 text-center text-xs text-slate-400">
                {mode === 'range'
                  ? `ไม่พบข้อมูลของ ${nodeId} ในช่วงเวลาที่เลือก`
                  : `ยังไม่มีประวัติข้อมูลสำหรับ ${nodeId}`}
              </p>
            ) : (
              visibleHistory.map((h) => (
                <div
                  key={h.id}
                  className={`p-3 space-y-2 ${isWastingRecord(h) ? 'bg-rose-50/50' : ''}`}
                >
                  <div className="flex items-center justify-between gap-2">
                    <div className="flex items-center gap-1.5 flex-wrap min-w-0">
                      <span className={`px-2 py-0.5 rounded-full text-[11px] font-medium ${stateBadgeClass(h.state)}`}>
                        {h.state ?? '-'} {h.conf != null ? `${(h.conf * 100).toFixed(0)}%` : ''}
                      </span>
                      <span className="text-[11px] font-mono text-slate-500">#{h.seq}</span>
                    </div>
                    <span className="text-[11px] font-mono text-slate-500 shrink-0" title={formatFullDateTime(h.ts)}>
                      {formatDateTime(h.ts)}
                    </span>
                  </div>

                  <div className="flex items-center justify-between gap-2 flex-wrap text-xs">
                    <div className="flex items-center gap-1.5 font-mono">
                      <span
                        className={`px-2 py-0.5 rounded-md font-semibold border ${
                          h.ac === 'ON'
                            ? 'bg-amber-50 text-amber-700 border-amber-200'
                            : 'bg-slate-50 text-slate-500 border-slate-200'
                        }`}
                      >
                        AC: {h.ac ?? '-'}
                      </span>
                      <span
                        className={`px-2 py-0.5 rounded-md font-semibold border ${
                          h.light === 'ON'
                            ? 'bg-amber-50 text-amber-700 border-amber-200'
                            : 'bg-slate-50 text-slate-500 border-slate-200'
                        }`}
                      >
                        Light: {h.light ?? '-'}
                      </span>
                    </div>
                    <span className="font-mono text-slate-700">
                      {h.temp != null ? `${h.temp.toFixed(1)}°C` : '-'} · {h.hum != null ? `${h.hum.toFixed(0)}%` : '-'}
                    </span>
                  </div>

                  <div className="grid grid-cols-2 gap-x-3 gap-y-1 bg-slate-50 rounded-lg px-2.5 py-1.5 text-[11px] font-mono text-slate-600">
                    <span>
                      PIR: <strong className="text-slate-800">{h.pir == null ? '-' : h.pir < 0 ? 'warmup' : h.pir}</strong>
                    </span>
                    <span>
                      Dist: <strong className="text-slate-800">{h.dist != null && h.dist >= 0 ? `${h.dist.toFixed(1)} cm` : '-'}</strong>
                    </span>
                    <span>
                      Vib: <strong className="text-slate-800">{h.vib ?? '-'}</strong>
                    </span>
                    <span className="truncate">
                      แสง: <strong className="text-slate-800">{formatLightShort(h)}</strong>
                    </span>
                  </div>
                </div>
              ))
            )}
          </div>

          {/* Desktop / Tablet Table (>= md) */}
          <div className="hidden md:block overflow-x-auto max-h-96 overflow-y-auto rounded-xl border border-slate-200">
            <table className="w-full text-xs text-left border-collapse">
              <thead className="bg-slate-100 text-slate-600 sticky top-0 z-10 border-b border-slate-200">
                <tr>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">วัน-เวลา</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">#SEQ</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">สถานะ AI</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">AC</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">Light</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">Temp</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">Hum</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">PIR</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">Dist</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">Vib</th>
                  <th className="py-2.5 px-3 font-semibold whitespace-nowrap">แสง</th>
                </tr>
              </thead>
              <tbody className="divide-y divide-slate-100 font-mono">
                {!isCurrentHistoryReady ? (
                  <tr>
                    <td colSpan={11} className="py-8 text-center text-slate-400 font-sans">
                      {mode === 'range' && !rangeState.queried
                        ? 'เลือกวัน-เวลาแล้วกด "ค้นหาช่วงเวลา" หรือกดปุ่มด่วนด้านบน'
                        : 'กำลังโหลดประวัติจาก Firebase...'}
                    </td>
                  </tr>
                ) : visibleHistory.length === 0 ? (
                  <tr>
                    <td colSpan={11} className="py-8 text-center text-slate-400 font-sans">
                      {mode === 'range'
                        ? `ไม่พบข้อมูลของ ${nodeId} ในช่วงเวลาที่เลือก`
                        : `ยังไม่มีประวัติข้อมูลสำหรับ ${nodeId}`}
                    </td>
                  </tr>
                ) : (
                  visibleHistory.map((h) => (
                    <tr key={h.id} className="hover:bg-slate-50">
                      <td
                        className="py-2 px-3 text-slate-600 whitespace-nowrap"
                        title={formatFullDateTime(h.ts)}
                      >
                        {formatDateTime(h.ts)}
                      </td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">#{h.seq}</td>
                      <td className="py-2 px-3 whitespace-nowrap">
                        <span className={`px-2 py-0.5 rounded-full font-sans font-medium ${stateBadgeClass(h.state)}`}>
                          {h.state ?? '-'} {h.conf != null ? `${(h.conf * 100).toFixed(0)}%` : ''}
                        </span>
                      </td>
                      <td className={`py-2 px-3 font-semibold whitespace-nowrap ${h.ac === 'ON' ? 'text-amber-600' : 'text-slate-400'}`}>
                        {h.ac ?? '-'}
                      </td>
                      <td className={`py-2 px-3 font-semibold whitespace-nowrap ${h.light === 'ON' ? 'text-amber-600' : 'text-slate-400'}`}>
                        {h.light ?? '-'}
                      </td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">{h.temp != null ? `${h.temp.toFixed(1)}°C` : '-'}</td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">{h.hum != null ? `${h.hum.toFixed(0)}%` : '-'}</td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">
                        {h.pir == null ? '-' : h.pir < 0 ? 'warmup' : h.pir}
                      </td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">
                        {h.dist != null && h.dist >= 0 ? `${h.dist.toFixed(1)} cm` : '-'}
                      </td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">{h.vib ?? '-'}</td>
                      <td className="py-2 px-3 text-slate-700 whitespace-nowrap">{formatLightShort(h)}</td>
                    </tr>
                  ))
                )}
              </tbody>
            </table>
          </div>
        </>
      ) : (
        <div className="bg-slate-900 text-slate-100 rounded-xl p-2.5 sm:p-3.5 max-h-[28rem] sm:max-h-96 overflow-y-auto font-mono text-xs divide-y divide-slate-800/70 sm:divide-y-0 sm:space-y-1.5">
          {visibleConsoleRows.length === 0 ? (
            <p className="text-slate-400 py-6 px-2 text-center font-sans">
              {!isCurrentHistoryReady
                ? mode === 'range' && !rangeState.queried
                  ? 'เลือกวัน-เวลาแล้วกด "ค้นหาช่วงเวลา" หรือกดปุ่มด่วนด้านบน'
                  : 'กำลังโหลดข้อมูลจาก Firebase...'
                : tab === 'events'
                  ? mode === 'range'
                    ? 'ไม่พบการเปลี่ยนสถานะหรือเหตุการณ์ในช่วงเวลาที่เลือก'
                    : 'ยังไม่มีเหตุการณ์หรือคำสั่งในเซสชันนี้ (ลองกดปุ่มสั่งปิด หรือรอการเปลี่ยนสถานะ)'
                  : 'ไม่พบข้อมูล log ที่ตรงกับเงื่อนไข'}
            </p>
          ) : (
            visibleConsoleRows.map((row) => (
              <div
                key={row.id}
                className="flex flex-col sm:flex-row sm:items-start gap-1 sm:gap-2.5 py-2 sm:py-1 px-2 rounded hover:bg-slate-800/80 transition"
              >
                <div className="flex items-center gap-2 shrink-0">
                  <span className="text-[11px] sm:text-xs text-slate-400" title={formatFullDateTime(row.ts)}>
                    {formatDateTime(row.ts)}
                  </span>
                  <span
                    className={`px-1.5 py-0.5 rounded text-[10px] font-semibold uppercase tracking-wide shrink-0 ${LEVEL_STYLES[row.level]}`}
                  >
                    {row.tag}
                  </span>
                </div>
                <span className="text-slate-100 leading-relaxed sm:leading-normal break-words [overflow-wrap:anywhere]">{row.message}</span>
              </div>
            ))
          )}
        </div>
      )}

      {/* Pagination Footer */}
      {activeListLength > 0 && (
        <div className="flex flex-col sm:flex-row sm:items-center justify-between gap-2.5 text-xs text-slate-500">
          <span>
            กำลังแสดง <strong className="text-slate-700">{Math.min(visibleCount, activeListLength).toLocaleString()}</strong> จาก{' '}
            <strong className="text-slate-700">{activeListLength.toLocaleString()}</strong> รายการ
          </span>
          {remainingCount > 0 && (
            <div className="flex items-center gap-2 w-full sm:w-auto">
              <button
                type="button"
                onClick={() => setVisibleCount((prev) => prev + PAGE_SIZE)}
                className="flex-1 sm:flex-initial px-3 py-2 sm:py-1.5 rounded-lg bg-slate-100 hover:bg-slate-200 text-slate-700 font-medium border border-slate-200 transition cursor-pointer"
              >
                แสดงเพิ่ม +{Math.min(PAGE_SIZE, remainingCount)}
              </button>
              {remainingCount > PAGE_SIZE && (
                <button
                  type="button"
                  onClick={() => setVisibleCount((prev) => prev + 500)}
                  className="flex-1 sm:flex-initial px-3 py-2 sm:py-1.5 rounded-lg bg-slate-100 hover:bg-slate-200 text-slate-700 font-medium border border-slate-200 transition cursor-pointer"
                >
                  แสดงเพิ่ม +{Math.min(500, remainingCount)}
                </button>
              )}
            </div>
          )}
        </div>
      )}
    </section>
  );
}
