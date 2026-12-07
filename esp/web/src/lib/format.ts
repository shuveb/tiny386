/** Human-readable size in binary units (1 KB = 1024 bytes). */
export function formatSize(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes < 0) return "?";
  if (bytes < 1024) return `${bytes} B`;
  const units = ["KB", "MB", "GB", "TB"];
  let v = bytes;
  let u = -1;
  do {
    v /= 1024;
    u++;
  } while (v >= 1024 && u < units.length - 1);
  // 1.44 MB, 11.8 MB, 504 MB
  const digits = v >= 100 ? 0 : v >= 10 ? 1 : 2;
  return `${Number(v.toFixed(digits))} ${units[u]}`;
}

/** "2026-12-03T09:11:00" -> "2026-12-03 09:11" */
export function formatTime(iso: string): string {
  const m = /^(\d{4}-\d{2}-\d{2})T(\d{2}:\d{2})/.exec(iso ?? "");
  return m ? `${m[1]} ${m[2]}` : (iso ?? "");
}

/** The browser's local time as "YYYY-MM-DDTHH:MM:SS" (no zone), for POST /api/time. */
export function localIso(d = new Date()): string {
  const p = (n: number) => String(n).padStart(2, "0");
  return (
    `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}` +
    `T${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`
  );
}

/** Minutes east of UTC as "UTC+5:30", "UTC-8", "UTC". */
export function utcOffsetText(minutes: number): string {
  if (!minutes) return "UTC";
  const a = Math.abs(minutes);
  const m = a % 60;
  return `UTC${minutes < 0 ? "-" : "+"}${Math.floor(a / 60)}${m ? `:${String(m).padStart(2, "0")}` : ""}`;
}

export function percent(done: number, total: number): number {
  if (!(total > 0)) return 0;
  return Math.max(0, Math.min(100, (done / total) * 100));
}
