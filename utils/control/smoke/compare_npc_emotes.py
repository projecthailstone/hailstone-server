"""Compare private snapshots from separate matching Spire and HS Control fixtures.

Use the complete GET npc_emotes array from the Valorith beta. For HS Control,
collect GET content/npc_emotes pages into {"rows": [...], "filters": {...}}.
Each filter maps a query string to the ordered list of matching line ID strings.
Keep both snapshots outside the checkout. No row contents are printed.
"""

import argparse
from collections import Counter
import json
from pathlib import Path


def compare(beta, control):
    if not beta or len({row["id"] for row in beta}) != len(beta):
        raise ValueError("missing or duplicate beta rows")
    ordered = sorted(beta, key=lambda row: row["id"])
    projected = [
        {"id": int(row["key"]["id"]), "emoteid": int(row["emoteid"]),
         "event_": int(row["event_"]), "type": int(row["type"]), "text": row["label"]}
        for row in control["rows"]
    ]
    if projected != ordered:
        raise ValueError("line order, IDs, groups, event codes, delivery codes or text differ")
    required = {f"event_={i}" for i in range(9)} | {f"type={i}" for i in range(4)}
    filters = control["filters"]
    if not required.issubset(filters):
        raise ValueError("missing event or delivery filter")
    for query, ids in filters.items():
        field, value = query.split("=", 1)
        if field == "q":
            matches = [row for row in ordered if any(
                value.lower() in str(row[key]).lower() for key in ("id", "emoteid", "text"))]
        elif field in ("event_", "type", "emoteid"):
            matches = [row for row in ordered if row[field] == int(value)]
        else:
            raise ValueError("unexpected emote filter")
        if [str(row["id"]) for row in matches] != ids:
            raise ValueError(f"mismatch in {field} results")
    unknown = Counter(row["event_"] for row in ordered if row["event_"] not in range(9))
    return len(ordered), len(filters), dict(unknown)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    count, queries, unknown = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    print(f"Matched {count} rows and {queries} filters. Unrecognized events by code {unknown}")
