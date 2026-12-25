"""Compare beta spawn snapshots from compare_spawns.py with zone NPC search.

The HS file maps zone/version query strings to concatenated decimal ID strings
from all npc-search pages ordered by zone_name ascending. Keep both files private.
"""

import argparse
from collections import defaultdict
import json
from pathlib import Path
from urllib.parse import parse_qsl


def compare(beta, searches):
    npcs = {row["id"]: row for row in beta["npc_types"]}
    members = defaultdict(set)
    for row in beta["spawnentries"]:
        members[row["spawngroup_id"]].add(row["npc_id"])
    groups = defaultdict(set)
    for point in beta["spawn_2s"]:
        groups[((point["zone"] or "").lower(), point["version"])].add(point["spawngroup_id"])
    if not npcs or not members or not groups or not searches:
        raise ValueError("Incomplete zone NPC inputs")
    count = 0
    for query, ids in searches.items():
        p = dict(parse_qsl(query, strict_parsing=True))
        if set(p) - {"zone", "version", "q", "level", "levelOp"} or p.get("levelOp", "ge") != "ge":
            raise ValueError("Unsupported zone NPC filter")
        candidates = set()
        for group in groups[(p["zone"].lower(), int(p["version"]))]:
            candidates.update(members[group])
        text = p.get("q", "").casefold()
        expected = {key for key in candidates if key in npcs and npcs[key]["level"] >= int(p.get("level", 0))
                    and text in npcs[key]["name"].casefold()}
        if len(ids) != len(expected) or set(ids) != {str(i) for i in expected}:
            raise ValueError("Zone NPC membership, duplicates or filters differ")
        # The beta uses localeCompare within each initial group. HS uses
        # the database collation and a numeric ID tie-breaker.
        priority = [("A" <= name[:1] <= "Z" or "À" <= name[:1] <= "Ü")
                    for name in (npcs[int(i)]["name"] for i in ids)]
        if priority != sorted(priority, reverse=True):
            raise ValueError("Uppercase-first grouping differs")
        count += len(ids)
    if not count:
        raise ValueError("No populated zone queries")
    return len(searches), count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    opts = parser.parse_args()
    queries, count = compare(json.loads(opts.beta.read_bytes()), json.loads(opts.control.read_bytes()))
    print(f"Matched {queries} zone queries and {count} NPC results")
