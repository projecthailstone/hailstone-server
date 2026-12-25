"""Compare private Valorith beta and HS Control spawn snapshots offline.

Beta arrays: npc_types (id/name/level/race/class), spawnentries, spawn_2s,
spawngroups. Control maps: searches and details, keyed by query string,
holding GET spawn-npcs and spawn-groups responses respectively. Keep both
files outside the checkout. Only totals and fixed diagnostics are printed.
"""

import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
from urllib.parse import parse_qsl


GROUP = "id name spawn_limit dist max_x min_x max_y min_y delay mindelay despawn despawn_timer wp_spawns".split()
ENTRY = ("spawngroup_id npc_id chance condition_value_filter min_time max_time min_expansion "
         "max_expansion content_flags content_flags_disabled").split()
POINT = ("id spawngroup_id zone version x y z heading respawntime variance pathgrid path_when_zone_idle "
         "_condition cond_value animation min_expansion max_expansion content_flags content_flags_disabled").split()
FLOATS = {"dist", "max_x", "min_x", "max_y", "min_y", "x", "y", "z", "heading"}
ALIASES = {"spawngroup_id": "spawngroupID", "npc_id": "npcID"}


class Mismatch(ValueError):
    """Do not put private data in diagnostics."""


def index(rows):
    indexed = {int(row["id"]): row for row in rows}
    if not rows or len(rows) != len(indexed):
        raise Mismatch("Empty or duplicate beta IDs")
    return indexed


def params(query, allowed):
    pairs = parse_qsl(query.lstrip("?"), keep_blank_values=True, strict_parsing=True)
    result = dict(pairs)
    if len(pairs) != len(result) or not result.keys() <= allowed:
        raise Mismatch("Unexpected or repeated query parameter")
    return result


def check_row(reference, actual, fields):
    if set(actual) != {ALIASES.get(field, field) for field in fields}:
        raise Mismatch("Incomplete or unexpected spawn columns")
    for field in fields:
        left = reference[field]
        right = actual[ALIASES.get(field, field)]
        if left is None:
            matched = right is None
        elif field in FLOATS:
            # MariaDB text floats may have only six significant digits.
            matched = (isinstance(right, str) and math.isfinite(float(left)) and
                       math.isclose(float(left), float(right), rel_tol=5.2e-6, abs_tol=1e-6))
        else:
            matched = right == str(left)
        if not matched:
            raise Mismatch(f"Spawn field differs: {field}")


def compare(beta, control):
    npcs = index(beta["npc_types"])
    groups = index(beta["spawngroups"])
    points = index(beta["spawn_2s"])
    members = defaultdict(dict)
    assigned = defaultdict(set)
    locations = defaultdict(list)
    zones = defaultdict(set)
    for entry in beta["spawnentries"]:
        group, npc = int(entry["spawngroup_id"]), int(entry["npc_id"])
        if npc in members[group]:
            raise Mismatch("Duplicate composite spawn entry key")
        members[group][npc] = entry
        assigned[npc].add(group)
    for key in sorted(points):
        point = points[key]
        group = int(point["spawngroup_id"])
        locations[group].append(point)
        if point["zone"]:
            zones[group].add(point["zone"].lower())
    if not members or not control["searches"] or not control["details"]:
        raise Mismatch("Incomplete spawn coverage")

    ordered = sorted(npcs)
    placed = {npc for npc, ids in assigned.items() if any(g in locations for g in ids)}
    for query, page in control["searches"].items():
        p = params(query, {"q", "zones", "offset", "limit", "spawned"})
        q = p.get("q", "")
        wanted = set(p["zones"].split(",")) if p.get("zones") else set()
        start, limit = int(p.get("offset", 0)), int(p.get("limit", 25))
        if start < 0 or not 1 <= limit <= 100 or p.get("spawned", "1") not in ("0", "1"):
            raise Mismatch("Invalid spawn search settings")
        hits = []
        numeric = q.isascii() and q.isdigit()
        for npc in ordered:
            if numeric and npc != int(q):
                continue
            if not numeric and q.casefold() not in (npcs[npc]["name"] or "").casefold():
                continue
            if p.get("spawned", "1") == "1" and npc not in placed:
                continue
            if wanted and not any(wanted.intersection(zones.get(group, ())) for group in assigned.get(npc, ())):
                continue
            hits.append(npc)
        expected = []
        for npc in hits[start:start + limit]:
            row = {key: "" if npcs[npc][key] is None else str(npcs[npc][key])
                   for key in ("id", "name", "level", "class", "race")}
            ids = sorted(assigned.get(npc, ()))
            row["groups"] = list(map(str, ids))
            row["zones"] = sorted({zone for group in ids for zone in zones.get(group, ())})
            expected.append(row)
        if type(page["total"]) is not int or page["total"] != len(hits) or page["items"] != expected:
            raise Mismatch("Spawn search total, projection, membership or page order differs")

    seen = set()
    for query, detail in control["details"].items():
        p = params(query, {"group", "npc"})
        if len(p) != 1:
            raise Mismatch("Expected one detail selector")
        ids = assigned.get(int(p["npc"]), set()) if "npc" in p else {int(p["group"])}
        selected = sorted(g for g in ids if g in groups)
        if len(detail["items"]) != len(selected):
            raise Mismatch("Spawn group count differs")
        for group, item in zip(selected, detail["items"]):
            seen.add(group)
            check_row(groups[group], item["group"], GROUP)
            entries = members.get(group, {})
            placements = locations.get(group, [])
            if len(item["entries"]) != len(entries) or len(item["points"]) != len(placements):
                raise Mismatch("Spawn entry or point count differs")
            for npc, actual in zip(sorted(entries), item["entries"]):
                check_row(entries[npc], actual["row"], ENTRY)
                if actual["name"] != npcs.get(npc, {}).get("name"):
                    raise Mismatch("Linked NPC name differs")
            for point, actual in zip(placements, item["points"]):
                check_row(point, actual, POINT)
    if not seen:
        raise Mismatch("No groups verified")
    return (len(control["searches"]), len(control["details"]), len(seen),
            sum(len(members[g]) for g in seen), sum(len(locations[g]) for g in seen))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    try:
        counts = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    except Mismatch as error:
        parser.exit(1, f"{error}\n")
    except (OSError, ValueError, TypeError, KeyError, AttributeError, OverflowError, RecursionError):
        parser.exit(1, "Missing or malformed spawn snapshot\n")
    searches, details, groups, entries, points = counts
    print(f"Matched {searches} search pages and {details} detail queries "
          f"covering {groups} groups, {entries} entries and {points} points")


if __name__ == "__main__":
    main()
