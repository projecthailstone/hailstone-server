"""Compare private beta loot exports with published HS Control snapshots.

The beta file holds arrays from loottables, loottable_entries, lootdrops,
lootdrop_entries, global_loots, npc_types and items. The control file holds
all (concatenated table summaries), searches and choices (query to page),
and details (table ID to response). Never print private records.
"""

import argparse
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
from urllib.parse import parse_qsl


def require(ok, message):
    if not ok:
        raise ValueError(message)


def index(rows):
    result = {r["id"]: r for r in rows}
    require(rows and len(rows) == len(result), "Empty or duplicate master keys")
    return result


def group(rows, parent, child):
    result = defaultdict(dict)
    for row in rows:
        children = result[row[parent]]
        require(row[child] not in children, "Duplicate link")
        children[row[child]] = row
    return result


def matches(key, records, text):
    if not text:
        return True
    if text.isascii() and text.isdecimal():
        return key == int(text)
    return text.casefold() in (records.get(key, {}).get("name") or "").casefold()


def next_id(last):
    return str(last + 1) if last < 2**32 - 1 else ""


def check_row(expected, actual):
    if expected is None:
        require(actual is None, "Unexpected master record")
        return
    require(isinstance(actual, dict) and expected.keys() == actual.keys(), "Different columns")
    for field, value in expected.items():
        got = actual[field]
        if field in {"probability", "chance", "disabled_chance"}:
            # The beta serializes floats and the server reads MariaDB text.
            require(math.isfinite(float(value)) and math.isclose(float(value), float(got), rel_tol=5e-6),
                    "Different loot probability")
        else:
            require((None if value is None else str(value)) == got, "Different row field")


def compare(beta, hs):
    tables, drops, items = [index(beta[t]) for t in ("loottables", "lootdrops", "items")]
    links = group(beta["loottable_entries"], "loottable_id", "lootdrop_id")
    entries = group(beta["lootdrop_entries"], "lootdrop_id", "item_id")
    consumers = group(beta["npc_types"], "loottable_id", "id")
    globals_by_id = Counter(r["loottable_id"] for r in beta["global_loots"])
    uses = Counter(d for children in links.values() for d in children)
    item_uses = Counter(i for children in entries.values() for i in children)
    last = max(max(source, default=0) for source in (tables, links, consumers, globals_by_id))
    last_drop = max(max(source, default=0) for source in (drops, entries, uses))
    summaries = {k: dict(id=str(k), name=tables[k]["name"] or "", drops=str(len(links[k])),
                         npcs=str(len(consumers[k])), mincash=str(tables[k]["mincash"]),
                         maxcash=str(tables[k]["maxcash"])) for k in sorted(tables) if k > 0}
    require(hs["all"] == list(summaries.values()), "Different table inventory")
    for section in ("searches", "choices"):
        require(hs[section], "Missing pages")
        for query, page in hs[section].items():
            p = dict(parse_qsl(query, strict_parsing=True))
            start = int(p.pop("offset", 0))
            size = int(p.pop("limit", 50 if section == "searches" else 20))
            q = p.pop("q", "")
            if section == "searches":
                drop, item = p.pop("drop", ""), p.pop("item", "")
                hits = [s for k, s in summaries.items() if matches(k, tables, q) and
                        (not (drop or item) or any(matches(d, drops, drop) and
                         (not item or any(matches(i, items, item) for i in entries[d])) for d in links[k]))]
                require(page["nextId"] == next_id(last) and page["nextDrop"] == next_id(last_drop),
                        "Different key suggestions")
            else:
                records, counts = {"item": (items, item_uses), "drop": (drops, uses)}[p.pop("kind")]
                hits = [dict(id=str(k), name=records[k]["name"] or "", uses=str(counts[k]),
                             icon=str(records[k]["icon"]) if records[k].get("icon") is not None else None)
                        for k in sorted(records) if k > 0 and matches(k, records, q)]
            require(not p and page["total"] == len(hits) and page["items"] == hits[start:start + size],
                    "Different search or selector results")
    require(hs["details"], "Missing detail sample")
    link_count = item_count = 0
    for key, detail in hs["details"].items():
        k = int(key)
        require(detail["id"] == key and detail["globals"] == str(globals_by_id[k]), "Different global references")
        check_row(tables[k], detail["loottable"])
        require([(n["id"], n["name"]) for n in detail["npcs"]] ==
                [(str(i), consumers[k][i]["name"] or "") for i in sorted(consumers[k])], "Different NPCs")
        for d, link in zip(sorted(links[k]), detail["drops"], strict=True):
            check_row(links[k][d], link["entry"])
            check_row(drops.get(d), link["lootdrop"])
            require(link["uses"] == str(uses[d]), "Different shared drop count")
            link_count += 1
            for i, item in zip(sorted(entries[d]), link["items"], strict=True):
                check_row(entries[d][i], item["entry"])
                master = items.get(i, {})
                icon = master.get("icon")
                require(item["name"] == master.get("name") and item["icon"] == (str(icon) if icon is not None else None),
                        "Different linked item")
                item_count += 1
    return len(summaries), len(hs["searches"]), len(hs["choices"]), len(hs["details"]), link_count, item_count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    try:
        counts = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    except (KeyError, ValueError, TypeError, OSError, AttributeError):
        parser.exit(1, "Loot comparison failed. Check private inputs and result counts.\n")
    print("Matched {} tables, {} searches, {} selectors, {} details, {} links and {} item entries".format(*counts))
