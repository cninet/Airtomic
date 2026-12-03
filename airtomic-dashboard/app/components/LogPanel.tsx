'use client';

import React, { useMemo, useState } from 'react';
import { ScrollText, Trash2, Clock, Activity, History } from 'lucide-react';
import { ActivityLogEntry, HistoryEntry, LogLevel, TelemetryData } from '@/interfaces';

type LogTab = 'all' | 'events' | 'history';

interface LogPanelProps {
  nodeId: string;
  events: ActivityLogEntry[];
  history: HistoryEntry[];
  historyLoaded: boolean;
  pendingCmd: { ac: boolean; light: boolean };
  onClearEvents: () => void;
}

interface UnifiedRow {
  id: string;
  ts: number;
  level: LogLevel;
  tag: string;
  message: string;
}

const LEVEL_STYLES: Record<LogLevel, string> = {
  info: 'bg-slate-200 text-slate-700',
  cmd: 'bg-sky-100 text-sky-700',
  ok: 'bg-emerald-100 text-emerald-700',
  state: 'bg-indigo-100 text-indigo-700',
  warn: 'bg-amber-100 text-amber-800',
  error: 'bg-rose-100 text-rose-700',
};

function formatTime(ts?: number): string {
  if (!ts) return '-';
  return new Date(ts).toLocaleTimeString('th-TH', {
    hour: '2-digit',
    minute: '2-digit',
    second: '2-digit',
  });
}

function formatLightShort(item: TelemetryData): string {
  if (item.lux != null) return item.lux < 0 ? 'N/A' : `${item.lux} Lux`;
  if (item.light_raw != null) return item.light_raw < 0 ? 'N/A' : `ADC ${item.light_raw}`;
  return '-';
}

function formatTelemetrySummary(h: HistoryEntry): string {
  const temp = h.temp != null ? `${h.temp.toFixed(1)}°C` : 'N/A';
  const hum = h.hum != null ? `${h.hum.toFixed(0)}%` : 'N/A';
  const pir = h.pir == null ? '-' : h.pir < 0 ? 'warmup' : String(h.pir);
  const dist = h.dist >= 0 ? `${h.dist.toFixed(1)}cm` : 'N/A';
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

export default function LogPanel({
  nodeId,
  events,
  history,
  historyLoaded,
  pendingCmd,
  onClearEvents,
}: LogPanelProps) {
  const [tab, setTab] = useState<LogTab>('all');

  const unifiedRows = useMemo<UnifiedRow[]>(() => {
    const eventRows: UnifiedRow[] = events.map((ev) => ({
      id: `ev-${ev.id}`,
      ts: ev.ts,
      level: ev.level,
      tag: ev.tag,
      message: ev.message,
    }));
    const historyRows: UnifiedRow[] = history.map((h) => ({
      id: `hist-${h.id}`,
      ts: h.ts ?? 0,
      level: h.state === 'ABSENT' && (h.ac === 'ON' || h.light === 'ON') ? 'warn' : 'info',
      tag: 'DATA',
      message: formatTelemetrySummary(h),
    }));
    return [...eventRows, ...historyRows].sort((a, b) => b.ts - a.ts).slice(0, 80);
  }, [events, history]);

  const activePendingLabels: string[] = [];
  if (pendingCmd.ac) activePendingLabels.push('AC OFF');
  if (pendingCmd.light) activePendingLabels.push('LIGHT OFF');

  return (
    <section className="bg-white border border-slate-200 rounded-2xl p-6 shadow-xs space-y-4">
      <div className="flex flex-col sm:flex-row sm:items-center justify-between gap-3">
        <div className="flex items-center gap-2.5 flex-wrap">
          <div className="p-2 bg-green-100 text-green-700 rounded-lg">
            <ScrollText className="w-4 h-4" />
          </div>
          <div>
            <h2 className="text-base font-semibold text-slate-900">
              System &amp; Telemetry Logs
              <span className="ml-2 text-xs font-mono font-normal px-2 py-0.5 rounded bg-slate-100 text-slate-600 border border-slate-200">
                {nodeId}
              </span>
            </h2>
            <p className="text-xs text-slate-500">
              บันทึกคำสั่ง Servo, การเปลี่ยนสถานะ AI และประวัติค่าเซนเซอร์จาก Firebase (ล่าสุด {history.length} รายการ)
            </p>
          </div>
          {activePendingLabels.length > 0 && (
            <span className="inline-flex items-center gap-1.5 text-xs font-medium px-2.5 py-1 rounded-full bg-amber-100 text-amber-800 border border-amber-200 animate-pulse">
              <Clock className="w-3.5 h-3.5" />
              รอ Gateway รับคำสั่ง: {activePendingLabels.join(', ')}
            </span>
          )}
        </div>

        <div className="flex items-center gap-2 flex-wrap">
          <div className="inline-flex rounded-lg bg-slate-100 p-1 border border-slate-200 text-xs font-medium">
            <button
              type="button"
              onClick={() => setTab('all')}
              className={`px-3 py-1.5 rounded-md transition ${
                tab === 'all' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
              }`}
            >
              ทั้งหมด ({unifiedRows.length})
            </button>
            <button
              type="button"
              onClick={() => setTab('events')}
              className={`px-3 py-1.5 rounded-md transition inline-flex items-center gap-1 ${
                tab === 'events' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
              }`}
            >
              <Activity className="w-3.5 h-3.5" />
              เหตุการณ์ &amp; คำสั่ง ({events.length})
            </button>
            <button
              type="button"
              onClick={() => setTab('history')}
              className={`px-3 py-1.5 rounded-md transition inline-flex items-center gap-1 ${
                tab === 'history' ? 'bg-green-600 text-white shadow-xs' : 'text-slate-600 hover:text-slate-900'
              }`}
            >
              <History className="w-3.5 h-3.5" />
              ประวัติเซนเซอร์ ({history.length})
            </button>
          </div>

          {events.length > 0 && tab !== 'history' && (
            <button
              type="button"
              onClick={onClearEvents}
              title="ล้างเหตุการณ์ในเซสชันนี้"
              className="px-2.5 py-1.5 rounded-lg text-xs font-medium text-slate-600 hover:text-rose-600 bg-slate-100 hover:bg-rose-50 border border-slate-200 transition inline-flex items-center gap-1"
            >
              <Trash2 className="w-3.5 h-3.5" />
              ล้างเหตุการณ์
            </button>
          )}
        </div>
      </div>

      {tab === 'history' ? (
        <div className="overflow-x-auto max-h-80 overflow-y-auto rounded-xl border border-slate-200">
          <table className="w-full text-xs text-left border-collapse">
            <thead className="bg-slate-100 text-slate-600 sticky top-0 z-10 border-b border-slate-200">
              <tr>
                <th className="py-2.5 px-3 font-semibold">เวลา</th>
                <th className="py-2.5 px-3 font-semibold">#SEQ</th>
                <th className="py-2.5 px-3 font-semibold">สถานะ AI</th>
                <th className="py-2.5 px-3 font-semibold">AC</th>
                <th className="py-2.5 px-3 font-semibold">Light</th>
                <th className="py-2.5 px-3 font-semibold">Temp</th>
                <th className="py-2.5 px-3 font-semibold">Hum</th>
                <th className="py-2.5 px-3 font-semibold">PIR</th>
                <th className="py-2.5 px-3 font-semibold">Dist</th>
                <th className="py-2.5 px-3 font-semibold">Vib</th>
                <th className="py-2.5 px-3 font-semibold">แสง</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-100 font-mono">
              {!historyLoaded ? (
                <tr>
                  <td colSpan={11} className="py-8 text-center text-slate-400 font-sans">
                    กำลังโหลดประวัติจาก Firebase...
                  </td>
                </tr>
              ) : history.length === 0 ? (
                <tr>
                  <td colSpan={11} className="py-8 text-center text-slate-400 font-sans">
                    ยังไม่มีประวัติข้อมูลสำหรับ {nodeId}
                  </td>
                </tr>
              ) : (
                history.map((h) => (
                  <tr key={h.id} className="hover:bg-slate-50">
                    <td className="py-2 px-3 text-slate-600 whitespace-nowrap">{formatTime(h.ts)}</td>
                    <td className="py-2 px-3 text-slate-700">#{h.seq}</td>
                    <td className="py-2 px-3 whitespace-nowrap">
                      <span className={`px-2 py-0.5 rounded-full font-sans font-medium ${stateBadgeClass(h.state)}`}>
                        {h.state ?? '-'} {h.conf != null ? `${(h.conf * 100).toFixed(0)}%` : ''}
                      </span>
                    </td>
                    <td className={`py-2 px-3 font-semibold ${h.ac === 'ON' ? 'text-amber-600' : 'text-slate-400'}`}>
                      {h.ac ?? '-'}
                    </td>
                    <td className={`py-2 px-3 font-semibold ${h.light === 'ON' ? 'text-amber-600' : 'text-slate-400'}`}>
                      {h.light ?? '-'}
                    </td>
                    <td className="py-2 px-3 text-slate-700">{h.temp != null ? `${h.temp.toFixed(1)}°C` : '-'}</td>
                    <td className="py-2 px-3 text-slate-700">{h.hum != null ? `${h.hum.toFixed(0)}%` : '-'}</td>
                    <td className="py-2 px-3 text-slate-700">
                      {h.pir == null ? '-' : h.pir < 0 ? 'warmup' : h.pir}
                    </td>
                    <td className="py-2 px-3 text-slate-700">{h.dist >= 0 ? `${h.dist.toFixed(1)} cm` : '-'}</td>
                    <td className="py-2 px-3 text-slate-700">{h.vib ?? '-'}</td>
                    <td className="py-2 px-3 text-slate-700 whitespace-nowrap">{formatLightShort(h)}</td>
                  </tr>
                ))
              )}
            </tbody>
          </table>
        </div>
      ) : (
        <div className="bg-slate-900 text-slate-100 rounded-xl p-3.5 max-h-80 overflow-y-auto font-mono text-xs space-y-1.5">
          {(tab === 'all' ? unifiedRows : events).length === 0 ? (
            <p className="text-slate-400 py-6 text-center font-sans">
              {tab === 'events'
                ? 'ยังไม่มีเหตุการณ์หรือคำสั่งในเซสชันนี้ (ลองกดปุ่มสั่งปิด หรือรอการเปลี่ยนสถานะ)'
                : historyLoaded
                  ? 'ยังไม่มีข้อมูล log'
                  : 'กำลังโหลดข้อมูลจาก Firebase...'}
            </p>
          ) : (
            (tab === 'all' ? unifiedRows : events).map((row) => (
              <div
                key={row.id}
                className="flex items-start gap-2.5 py-1 px-2 rounded hover:bg-slate-800/80 transition"
              >
                <span className="text-slate-400 shrink-0">{formatTime(row.ts)}</span>
                <span
                  className={`px-1.5 py-0.5 rounded text-[10px] font-semibold uppercase tracking-wide shrink-0 ${LEVEL_STYLES[row.level]}`}
                >
                  {row.tag}
                </span>
                <span className="text-slate-100 break-all">{row.message}</span>
              </div>
            ))
          )}
        </div>
      )}
    </section>
  );
}
