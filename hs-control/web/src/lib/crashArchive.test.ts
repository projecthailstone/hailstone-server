// crashArchive.test.ts – vitest suite for crash archive logic

import { describe, it, expect } from "vitest";
import {
  groupKey,
  parseExportJson,
  groupByFingerprint,
  filterRows,
  paginateGroups,
  paginateOccurrences,
} from "./crashArchive";

function makeValidRow(overrides: Partial<Record<string, unknown>> = {}) {
  return {
    id: 1,
    server_version: "5.11.0",
    fingerprint: "a".repeat(32),
    resolved: 0,
    created_at: "2024-06-15 12:30:00",
    ...overrides,
  };
}

describe("parseExportJson", () => {
  it("parses valid export", () => {
    const rows = parseExportJson(JSON.stringify([makeValidRow()]));
    expect(rows).toHaveLength(1);
    expect(rows[0].fingerprint).toBe("a".repeat(32));
  });

  it("normalizes fingerprint to lowercase", () => {
    const rows = parseExportJson(
      JSON.stringify([makeValidRow({ fingerprint: "A".repeat(32) })])
    );
    expect(rows[0].fingerprint).toBe("a".repeat(32));
  });

  it("rejects non-array", () => {
    expect(() => parseExportJson('{"id":1}')).toThrow("Invalid export");
  });

  it("rejects more than 10000 rows", () => {
    const arr = Array.from({ length: 10_001 }, (_, i) => makeValidRow({ id: i + 1 }));
    expect(() => parseExportJson(JSON.stringify(arr))).toThrow("Invalid export");
  });

  it("rejects file over 4 MiB", () => {
    const big = "x".repeat(4 * 1024 * 1024 + 1);
    expect(() => parseExportJson(big)).toThrow("Invalid export");
  });

  it("rejects duplicate IDs", () => {
    const arr = [makeValidRow({ id: 5 }), makeValidRow({ id: 5 })];
    expect(() => parseExportJson(JSON.stringify(arr))).toThrow("Invalid export");
  });

  it("rejects unprojected Spire API fields", () => {
    const row = { ...makeValidRow(), secret: "leak" };
    expect(() => parseExportJson(JSON.stringify([row]))).toThrow("Invalid export");
  });

  it("rejects missing field", () => {
    const { resolved, ...rest } = makeValidRow();
    expect(() => parseExportJson(JSON.stringify([rest]))).toThrow("Invalid export");
  });

  it("rejects id of zero", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ id: 0 })]))).toThrow("Invalid export");
  });

  it("rejects negative id", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ id: -1 })]))).toThrow("Invalid export");
  });

  it("rejects non-integer id", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ id: 1.5 })]))).toThrow("Invalid export");
  });

  it("rejects server_version with path separator", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ server_version: "a/b" })]))).toThrow("Invalid export");
  });

  it("rejects server_version over 50 chars", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ server_version: "x".repeat(51) })]))).toThrow("Invalid export");
  });

  it("allows spaces in server_version", () => {
    const rows = parseExportJson(JSON.stringify([makeValidRow({ server_version: "5.11 beta 2" })]));
    expect(rows[0].server_version).toBe("5.11 beta 2");
  });

  it("rejects invalid fingerprint length", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ fingerprint: "abc" })]))).toThrow("Invalid export");
  });

  it("accepts empty fingerprint", () => {
    const rows = parseExportJson(JSON.stringify([makeValidRow({ fingerprint: "" })]));
    expect(rows[0].fingerprint).toBe("");
  });

  it("rejects resolved as string", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ resolved: "0" })]))).toThrow("Invalid export");
  });

  it("rejects resolved value of 2", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ resolved: 2 })]))).toThrow("Invalid export");
  });

  it("rejects invalid calendar date", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ created_at: "2024-02-30 10:00:00" })]))).toThrow("Invalid export");
  });

  it("rejects invalid time", () => {
    expect(() => parseExportJson(JSON.stringify([makeValidRow({ created_at: "2024-06-15 25:00:00" })]))).toThrow("Invalid export");
  });

  it("accepts valid leap year date", () => {
    const rows = parseExportJson(JSON.stringify([makeValidRow({ created_at: "2024-02-29 10:00:00" })]));
    expect(rows).toHaveLength(1);
  });

  it("rejects malformed JSON", () => {
    expect(() => parseExportJson("[{")).toThrow("Invalid export");
  });
});

describe("groupByFingerprint", () => {
  it("groups mixed resolutions across releases", () => {
    const rows = parseExportJson(JSON.stringify([
      makeValidRow({ id: 1, fingerprint: "b".repeat(32), server_version: "5.10.0", resolved: 0, created_at: "2024-06-01 10:00:00" }),
      makeValidRow({ id: 2, fingerprint: "b".repeat(32), server_version: "5.11.0", resolved: 1, created_at: "2024-06-10 10:00:00" }),
      makeValidRow({ id: 3, fingerprint: "c".repeat(32), server_version: "5.11.0", resolved: 0, created_at: "2024-06-15 10:00:00" }),
    ]));
    const groups = groupByFingerprint(rows);
    expect(groups).toHaveLength(2);
    // sorted by frequency desc – both have different counts
    expect(groups[0].totalCount).toBeGreaterThanOrEqual(groups[1].totalCount);
  });

  it("keeps empty fingerprints separate from non-empty", () => {
    const rows = parseExportJson(JSON.stringify([
      makeValidRow({ id: 1, fingerprint: "" }),
      makeValidRow({ id: 2, fingerprint: "a".repeat(32) }),
    ]));
    const groups = groupByFingerprint(rows);
    expect(groups).toHaveLength(2);
    const emptyGroup = groups.find((g) => g.fingerprint === "");
    expect(emptyGroup).toBeDefined();
    expect(emptyGroup!.totalCount).toBe(1);
  });

  it("sorts by frequency descending then recency descending", () => {
    const rows = parseExportJson(JSON.stringify([
      makeValidRow({ id: 1, fingerprint: "a".repeat(32), created_at: "2024-06-01 10:00:00" }),
      makeValidRow({ id: 2, fingerprint: "b".repeat(32), created_at: "2024-06-10 10:00:00" }),
      makeValidRow({ id: 3, fingerprint: "a".repeat(32), created_at: "2024-06-05 10:00:00" }),
    ]));
    const groups = groupByFingerprint(rows);
    expect(groups[0].fingerprint).toBe("a".repeat(32)); // freq 2
    expect(groups[1].fingerprint).toBe("b".repeat(32)); // freq 1
  });

  it("breaks frequency ties by recency", () => {
    const rows = parseExportJson(JSON.stringify([
      makeValidRow({ id: 1, fingerprint: "a".repeat(32), created_at: "2024-06-01 10:00:00" }),
      makeValidRow({ id: 2, fingerprint: "b".repeat(32), created_at: "2024-06-15 10:00:00" }),
    ]));
    const groups = groupByFingerprint(rows);
    expect(groups[0].fingerprint).toBe("b".repeat(32)); // more recent
  });

  it("computes lastSeen correctly", () => {
    const rows = parseExportJson(JSON.stringify([
      makeValidRow({ id: 1, fingerprint: "d".repeat(32), created_at: "2024-06-01 10:00:00" }),
      makeValidRow({ id: 2, fingerprint: "d".repeat(32), created_at: "2024-07-20 08:00:00" }),
    ]));
    const groups = groupByFingerprint(rows);
    expect(groups[0].lastSeen).toBe("2024-07-20 08:00:00");
  });
});

it("never merges empty fingerprints", () => {
  const rows = [makeValidRow({ id: 1, fingerprint: "" }), makeValidRow({ id: 2, fingerprint: "" })];
  expect(groupByFingerprint(parseExportJson(JSON.stringify(rows)))).toHaveLength(2);
});

it("filters rows before counting", () => {
  const rows = parseExportJson(JSON.stringify([
    makeValidRow({ id: 1, server_version: "5.10.0" }),
    makeValidRow({ id: 2, resolved: 1 }),
  ]));
  expect(groupByFingerprint(rows)[0]).toMatchObject({ openCount: 1, resolvedCount: 1, totalCount: 2 });
  expect(filterRows(rows, { release: "5.11.0", openOnly: true })).toEqual([]);
});

it("enforces exact limits and unique keys", () => {
  const json = JSON.stringify([makeValidRow()]);
  const max = 4 * 1024 * 1024;
  expect(parseExportJson(json.padEnd(max))).toHaveLength(1);
  expect(() => parseExportJson(json.padEnd(max + 1))).toThrow("Invalid export");
  const many = Array.from({ length: 10_000 }, (_, i) => makeValidRow({ id: i + 1 }));
  expect(parseExportJson(JSON.stringify(many))).toHaveLength(10_000);
  expect(() => parseExportJson(json.replace('"id":1', '"id":2,"id":1'))).toThrow("Invalid export");
});

it.each([" ", " 5.11", "5.11 ", "..", "C:", "<x>"])("rejects version %j", v => {
  expect(() => parseExportJson(JSON.stringify([makeValidRow({ server_version: v })])))
    .toThrow("Invalid export");
});

describe("pagination", () => {
  it("paginateGroups returns correct page slice", () => {
    const groups = Array.from({ length: 60 }, (_, i) => ({
      key: String(i), fingerprint: String(i).padEnd(32, "0"),
      totalCount: 60 - i,
      openCount: 1,
      resolvedCount: 0,
      lastSeen: "2024-06-15 10:00:00",
      releases: ["5.11.0"],
    }));
    const p0 = paginateGroups(groups, 0);
    expect(p0.items).toHaveLength(25);
    expect(p0.totalPages).toBe(3);
    const p2 = paginateGroups(groups, 2);
    expect(p2.items).toHaveLength(10);
  });

  it("paginateOccurrences limits to 25", () => {
    const arr = Array.from({ length: 30 }, (_, i) =>
      makeValidRow({ id: i + 1, fingerprint: "e".repeat(32) })
    );
    const rows = parseExportJson(JSON.stringify(arr));
    const p = paginateOccurrences(rows, "e".repeat(32), 0);
    expect(p.items).toHaveLength(25);
    expect(p.totalPages).toBe(2);
  });

  it("clamps page to valid range", () => {
    const groups = Array.from({ length: 5 }, (_, i) => ({
      key: String(i), fingerprint: String(i).padEnd(32, "0"),
      totalCount: 1,
      openCount: 1,
      resolvedCount: 0,
      lastSeen: "2024-06-15 10:00:00",
      releases: ["5.11.0"],
    }));
    const p = paginateGroups(groups, 99);
    expect(p.page).toBe(0); // clamped to last valid page (0 since totalPages=1)
  });
});

it("keeps empty-input marker rows in separate groups", () => {
  const marker = "d41d8cd98f00b204e9800998ecf8427e";
  const [x, y] = parseExportJson(JSON.stringify([
    makeValidRow({ id: 1, fingerprint: marker }),
    makeValidRow({ id: 2, fingerprint: marker.toUpperCase() }),
  ]));
  expect([x.fingerprint, y.fingerprint]).toEqual(["", ""]);
  expect(groupKey(x)).not.toBe(groupKey(y));
});
