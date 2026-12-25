// Read-only fingerprint archive for the projected Spire crash report export.

export interface CrashRow {
  id: number;
  server_version: string;
  fingerprint: string;
  resolved: 0 | 1;
  created_at: string;
}

export interface FingerprintGroup {
  key: string;
  fingerprint: string;
  totalCount: number;
  openCount: number;
  resolvedCount: number;
  lastSeen: string;
  releases: string[];
}

export interface OccurrenceRow {
  id: number;
  resolved: 0 | 1;
  server_version: string;
  created_at: string;
}

export interface PageResult<T> {
  items: T[];
  totalGroups: number;
  totalPages: number;
  page: number;
}

const MAX_FILE_BYTES = 4 * 1024 * 1024; // 4 MiB
const MAX_ROWS = 10_000;
const PAGE_SIZE = 25;

const EXACT_KEYS = new Set([
  "id",
  "server_version",
  "fingerprint",
  "resolved",
  "created_at",
]);

const EMPTY_MD5 = "d41d8cd98f00b204e9800998ecf8427e";
const VERSION_RE = /^(?!.*\.\.)[A-Za-z0-9](?:[A-Za-z0-9 ._+-]{0,48}[A-Za-z0-9._+-])?$/;
const HEX32_OR_EMPTY_RE = /^[0-9a-fA-F]{32}$|^$/;
const DATE_RE = /^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}$/;

function isValidCalendarDate(s: string): boolean {
  if (!DATE_RE.test(s)) return false;
  const [datePart, timePart] = s.split(" ");
  const [y, m, d] = datePart.split("-").map(Number);
  const [hh, mm, ss] = timePart.split(":").map(Number);
  if (hh > 23 || mm > 59 || ss > 59) return false;
  if (m < 1 || m > 12 || d < 1) return false;
  const daysInMonth = new Date(y, m, 0).getDate();
  return d <= daysInMonth;
}

function validateRow(raw: unknown): CrashRow | null {
  if (raw === null || typeof raw !== "object" || Array.isArray(raw)) return null;
  const obj = raw as Record<string, unknown>;
  const keys = Object.keys(obj);
  if (keys.length !== EXACT_KEYS.size) return null;
  for (const k of keys) {
    if (!EXACT_KEYS.has(k)) return null;
  }

  // id: positive safe integer
  if (typeof obj.id !== "number" || !Number.isSafeInteger(obj.id) || obj.id <= 0) return null;

  // server_version: ASCII printable, no path chars, up to 50
  if (typeof obj.server_version !== "string") return null;
  const sv = obj.server_version as string;
  if (!VERSION_RE.test(sv)) return null;
  if (sv.includes("/") || sv.includes("\\")) return null;

  // fingerprint: 32 hex or empty, normalize lowercase
  if (typeof obj.fingerprint !== "string") return null;
  const fp = obj.fingerprint as string;
  if (!HEX32_OR_EMPTY_RE.test(fp)) return null;

  // resolved: strictly 0 or 1 numeric
  if (obj.resolved !== 0 && obj.resolved !== 1) return null;

  // created_at: valid calendar datetime
  if (typeof obj.created_at !== "string") return null;
  if (!isValidCalendarDate(obj.created_at as string)) return null;

  return {
    id: obj.id,
    server_version: sv,
    fingerprint: fp.toLowerCase() === EMPTY_MD5 ? "" : fp.toLowerCase(),
    resolved: obj.resolved as 0 | 1,
    created_at: obj.created_at as string,
  };
}

export function parseExportJson(content: string): CrashRow[] {
  if (content.length > MAX_FILE_BYTES) throw new Error("Invalid export");
  let parsed: unknown;
  try {
    parsed = JSON.parse(content);
  } catch {
    throw new Error("Invalid export");
  }
  if (!Array.isArray(parsed)) throw new Error("Invalid export");
  if (parsed.length > MAX_ROWS) throw new Error("Invalid export");

  const seen = new Set<number>();
  const rows: CrashRow[] = [];

  for (const item of parsed) {
    const row = validateRow(item);
    if (!row) throw new Error("Invalid export");
    if (seen.has(row.id)) throw new Error("Invalid export");
    seen.add(row.id);
    rows.push(row);
  }

  let keys = 0;
  for (const m of content.matchAll(/"[^"\\]*(?:\\.[^"\\]*)*"(\s*:)?/g)) if (m[1]) keys++;
  if (keys !== rows.length * EXACT_KEYS.size) throw new Error("Invalid export");

  return rows;
}

export function groupByFingerprint(rows: CrashRow[]): FingerprintGroup[] {
  const map = new Map<string, { fingerprint: string; openCount: number; resolvedCount: number; lastSeen: string; releases: Set<string>; totalCount: number }>();

  for (const row of rows) {
    const key = groupKey(row);
    let entry = map.get(key);
    if (!entry) {
      entry = { fingerprint: row.fingerprint, openCount: 0, resolvedCount: 0, lastSeen: "", releases: new Set(), totalCount: 0 };
      map.set(key, entry);
    }
    entry.totalCount++;
    if (row.resolved === 1) entry.resolvedCount++;
    else entry.openCount++;
    if (row.created_at > entry.lastSeen) entry.lastSeen = row.created_at;
    entry.releases.add(row.server_version);
  }

  const groups: FingerprintGroup[] = [];
  for (const [key, e] of map) {
    groups.push({
      key, fingerprint: e.fingerprint,
      totalCount: e.totalCount,
      openCount: e.openCount,
      resolvedCount: e.resolvedCount,
      lastSeen: e.lastSeen,
      releases: Array.from(e.releases).sort(),
    });
  }

  // Stable sort: descending frequency, then descending recency (lexicographic on ISO-like)
  groups.sort((a, b) => {
    if (b.totalCount !== a.totalCount) return b.totalCount - a.totalCount;
    if (a.lastSeen > b.lastSeen) return -1;
    if (a.lastSeen < b.lastSeen) return 1;
    return 0;
  });

  return groups;
}

export const groupKey = (r: CrashRow) => r.fingerprint || `row-${r.id}`;

export function filterRows(rows: CrashRow[], o: { release?: string; openOnly?: boolean }) {
  return rows.filter(r =>
    (!o.release || r.server_version === o.release) && (!o.openOnly || r.resolved === 0));
}

export function paginateGroups(
  groups: FingerprintGroup[],
  page: number
): PageResult<FingerprintGroup> {
  const totalGroups = groups.length;
  const totalPages = Math.max(1, Math.ceil(totalGroups / PAGE_SIZE));
  const clampedPage = Math.max(0, Math.min(page, totalPages - 1));
  const start = clampedPage * PAGE_SIZE;
  return {
    items: groups.slice(start, start + PAGE_SIZE),
    totalGroups,
    totalPages,
    page: clampedPage,
  };
}

export function paginateOccurrences(
  rows: CrashRow[],
  fingerprint: string,
  page: number
): PageResult<OccurrenceRow> {
  const filtered = rows.filter((r) => groupKey(r) === fingerprint);
  const totalGroups = filtered.length;
  const totalPages = Math.max(1, Math.ceil(totalGroups / PAGE_SIZE));
  const clampedPage = Math.max(0, Math.min(page, totalPages - 1));
  const start = clampedPage * PAGE_SIZE;
  const items: OccurrenceRow[] = filtered
    .slice(start, start + PAGE_SIZE)
    .map((r) => ({
      id: r.id,
      resolved: r.resolved,
      server_version: r.server_version,
      created_at: r.created_at,
    }));
  return { items, totalGroups, totalPages, page: clampedPage };
}

export { PAGE_SIZE };
