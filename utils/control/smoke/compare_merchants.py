"""Compare private Valorith merchant and spawn exports against HS snapshots offline.

Control input contains all (concatenated merchant pages' items), searches
(query string to GET merchants result), and details (ID to GET merchant result).
Only aggregate counts and fixed diagnostics are printed. Keep exports private.
"""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
from urllib.parse import parse_qsl


MAX_ID = 2147483647
FIELDS = ("merchantid slot item faction_required level_required min_status max_status "
          "alt_currency_cost classes_required probability bucket_name bucket_value bucket_comparison "
          "min_expansion max_expansion content_flags content_flags_disabled").split()
RANGES = {
    "merchantid": (1, MAX_ID), "item": (1, MAX_ID), "slot": (1, 500),
    "faction_required": (-32768, 32767), "level_required": (0, 127),
    "min_status": (0, 255), "max_status": (0, 255), "alt_currency_cost": (0, 65535),
    "classes_required": (-2147483648, MAX_ID), "probability": (0, 100),
    "bucket_comparison": (0, 9), "min_expansion": (-1, 127), "max_expansion": (-1, 127),
}


class Mismatch(ValueError):
    """Diagnostics must never contain input values."""


def unique(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise Mismatch("Duplicate query or JSON key")
        out[key] = value
    return out


def numeric(value):
    return value.isascii() and value.isdecimal()


def text(value):
    return None if value is None else str(value)


def read_only(row):
    def number(key, fallback):
        return int(row[key]) if row[key] is not None else fallback

    return (any(not low <= number(key, low) <= high for key, (low, high) in RANGES.items())
            or number("min_status", 0) > number("max_status", 255)
            or bool(row["bucket_name"]) != bool(row["bucket_value"])
            or (number("max_expansion", -1) != -1 and number("min_expansion", -1) > number("max_expansion", -1)))


def locations(spawns, linked):
    members = defaultdict(set)
    for entry in spawns["spawnentries"]:
        npc = int(entry["npc_id"])
        if npc in linked:
            members[int(entry["spawngroup_id"])].add(npc)
    result = defaultdict(set)
    for point in spawns["spawn_2s"]:
        if point["zone"]:
            for npc in members.get(int(point["spawngroup_id"]), ()):
                result[npc].add((point["zone"].lower(), int(point["version"])))
    return result


def parameters(query):
    p = unique(parse_qsl(query, keep_blank_values=True, strict_parsing=True, errors="strict"))
    if set(p) - {"q", "item", "zone", "version", "offset", "limit"}:
        raise Mismatch("Unexpected merchant filter")
    for field in ("q", "item"):
        term = p.get(field, "")
        if (len(term.encode()) > 80 or re.search(r"[\x00-\x1f\x7f]", term)
                or (numeric(term) and not 1 <= int(term) <= MAX_ID)):
            raise Mismatch("Invalid merchant search term")
    for field, low, high in (("offset", 0, 4294967295), ("limit", 1, 100)):
        if field in p and (not numeric(p[field]) or not low <= int(p[field]) <= high):
            raise Mismatch("Invalid merchant page")
    zone, version = p.get("zone", ""), p.get("version", "")
    if (zone or version) and (not re.fullmatch(r"[a-z0-9_]{1,32}", zone)
                              or not re.fullmatch(r"-1|0|[1-9][0-9]*", version) or int(version) > 32767):
        raise Mismatch("Invalid merchant zone filter")
    return p


def matching(p, lists, slots, items, zones):
    q, item = p.get("q", "").casefold(), p.get("item", "").casefold()
    zone = p.get("zone")
    version = int(p["version"]) if zone else None

    def npc_match(npc):
        if q and not numeric(q) and q not in npc["name"].casefold():
            return False
        return not zone or any(short == zone and (v >= -1 if version == -1 else v == version)
                               for short, v in zones[int(npc["id"])])

    def item_match(stock):
        key = int(stock["item"])
        if numeric(item):
            return int(item) == key
        return key in items and item in (items[key]["name"] or "").casefold()

    for merchant in lists:
        key = int(merchant["id"])
        if numeric(q) and key != int(q):
            continue
        if (zone or (q and not numeric(q))) and not any(map(npc_match, merchant["npcs"])):
            continue
        if item and not any(map(item_match, slots[key])):
            continue
        yield merchant


def compare(beta, spawns, control, sample_details=False):
    slots = defaultdict(list)
    for row in beta["merchantlists"]:
        key = int(row["merchantid"])
        if key > 0:
            slots[key].append(row)
    if not slots:
        raise Mismatch("Empty merchant list export")
    for stock in slots.values():
        stock.sort(key=lambda row: int(row["slot"]))
        if len({int(r["slot"]) for r in stock}) != len(stock):
            raise Mismatch("Duplicate beta slot")

    indexed = unique((int(n["id"]), n) for n in beta["npc_types"])
    items = unique((int(i["id"]), i) for i in beta["items"])
    if not indexed or not items:
        raise Mismatch("Missing NPC or item export")
    linked = {key for key, n in indexed.items() if int(n["merchant_id"] or 0) in slots}
    zones = locations(spawns, linked)
    npcs = defaultdict(list)
    for key in sorted(linked):
        n = indexed[key]
        npcs[int(n["merchant_id"])].append({"id": str(key), "name": n["name"] or "",
                                            "zones": sorted({zone for zone, _ in zones[key]})})
    last = max(max(slots), max(int(n["merchant_id"] or 0) for n in indexed.values()))
    next_id = str(last + 1) if last < MAX_ID else ""
    lists = [{"id": str(key), "count": str(len(slots[key])), "npcs": npcs[key]} for key in sorted(slots)]
    if control["all"] != lists:
        raise Mismatch("Merchant membership, order, slot count, linked NPC or zone differs")

    if not control["searches"]:
        raise Mismatch("Missing merchant searches")
    for query, page in control["searches"].items():
        p = parameters(query)
        offset, limit = int(p.get("offset", 0)), int(p.get("limit", 25))
        hits = list(matching(p, lists, slots, items, zones))
        if (type(page["total"]) is not int or page["total"] != len(hits) or page["nextId"] != next_id
                or page["items"] != hits[offset:offset + limit]):
            raise Mismatch("Merchant search total, membership, projection, order or next ID differs")

    details = control["details"]
    expected = {str(key) for key in slots}
    if not details or not set(details) <= expected or (not sample_details and set(details) != expected):
        raise Mismatch("Missing or unexpected merchant details")
    checked = legacy = missing = 0
    for key, card in details.items():
        stock = slots[int(key)]
        last = int(stock[-1]["slot"])
        if (card["id"] != key or card["npcs"] != npcs[int(key)] or len(card["items"]) != len(stock)
                or card["nextSlot"] != (str(last + 1) if last < 500 else "")):
            raise Mismatch("Merchant detail identity, NPCs, count or next slot differs")
        for row, actual in zip(stock, card["items"]):
            if actual["row"] != {field: text(row[field]) for field in FIELDS}:
                raise Mismatch("Merchant stock order, keys or restrictions differ")
            master = items.get(int(row["item"]))
            if actual["readOnly"] is not (master is None or read_only(row)):
                raise Mismatch("Merchant legacy row editability differs")
            for field in ("name", "price", "icon", "stacksize"):
                if actual[field] != (text(master[field]) if master else None):
                    raise Mismatch("Merchant item name, base price, icon or stack size differs")
            checked += 1
            legacy += actual["readOnly"]
            missing += master is None
    return (len(lists), len(linked), sum(len(n["zones"]) for s in lists for n in s["npcs"]),
            len(control["searches"]), len(details), checked, legacy, missing)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("beta", "spawns", "control"):
        parser.add_argument(key, type=Path)
    parser.add_argument("--sample-details", action="store_true", help="Allow a nonempty subset of detail responses")
    args = parser.parse_args()
    try:
        counts = compare(*(json.loads(path.read_bytes(), object_pairs_hook=unique)
                           for path in (args.beta, args.spawns, args.control)), sample_details=args.sample_details)
    except Mismatch as exc:
        parser.exit(1, f"{exc}\n")
    except (OSError, ValueError, TypeError, KeyError, AttributeError, OverflowError, RecursionError):
        parser.exit(1, "Missing or malformed merchant snapshot\n")
    lists, linked, zones, searches, details, checked, legacy, missing = counts
    print(f"Matched {lists} merchant lists, {linked} linked NPCs, {zones} NPC-zone pairs, "
          f"{searches} search pages, {details} inventories and {checked} slots "
          f"({legacy} read-only, {missing} missing items)")


if __name__ == "__main__":
    main()
