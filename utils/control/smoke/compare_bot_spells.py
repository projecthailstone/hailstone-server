"""Compare private bot spell snapshots offline. Keep both files outside the checkout.

Beta has lists (all npc_spells), entries (all bot_spells_entries) and
names (spells_new id, name, mana and recast_time). HS Control has directory
(GET bot-spell-lists) and entries (concatenated items from every page of
GET content/bot_spells_entries, in ID order).
"""

import argparse
from collections import Counter
import json
from pathlib import Path


FIELDS = ("npc_spells_id", "type", "minlevel", "maxlevel", "priority",
          "manacost", "recast_delay", "resist_adjust", "min_hp", "max_hp",
          "bucket_name", "bucket_value", "bucket_comparison")
LINKS = {"name": "spell_name", "mana": "spell_mana", "recast_time": "spell_recast"}


class Mismatch(ValueError):
    """Only fixed diagnostics and aggregate counts may be reported."""


def indexed(rows):
    result = {}
    for row in rows:
        value = row["id"]
        if type(value) is not int and not (isinstance(value, str) and value.isascii() and value.isdigit()):
            raise Mismatch("Invalid beta ID")
        key = int(value)
        if key in result:
            raise Mismatch("Duplicate beta IDs")
        result[key] = row
    return result


def compare(beta, control):
    lists = indexed(beta["lists"])
    entries = indexed(beta["entries"])
    spells = indexed(beta["names"])
    classes = sorted(key for key in lists if 3001 <= key <= 3016)
    if not classes or not entries or not spells:
        raise Mismatch("Incomplete beta fixture")
    counts = Counter(int(row["npc_spells_id"]) for row in entries.values())
    expected = [
        dict(id=str(key), name=lists[key]["name"] or "", parent_list=str(lists[key]["parent_list"] or 0),
             spell_count=str(counts[key]))
        for key in classes
    ]
    directory = control["directory"]
    if directory["items"] != expected:
        raise Mismatch("Class order, IDs, names, parents or direct counts differ")
    last = max(entries)
    if last > 4294967295 or directory["nextId"] != ("" if last == 4294967295 else str(last + 1)):
        raise Mismatch("Next global entry ID differs")
    if len(control["entries"]) != len(entries):
        raise Mismatch("Entry counts differ")

    linked = 0
    for key, actual in zip(sorted(entries), control["entries"]):
        row = entries[key]
        if actual["key"] != {"id": str(key)} or actual["label"] != str(row["spell_id"]):
            raise Mismatch("Entry key, order or spell ID differs")
        for field in FIELDS:
            value = row[field]
            if field not in actual or actual[field] != (None if value is None else str(value)):
                raise Mismatch(f"Entry field mismatch in {field}")
        spell = spells.get(int(row["spell_id"]))
        for source, target in LINKS.items():
            value = spell[source] if spell else None
            if (target in actual) != (value is not None) or (value is not None and actual[target] != str(value)):
                raise Mismatch(f"Linked field mismatch in {target}")
        linked += spell is not None and spell["name"] is not None
    return len(classes), len(entries), linked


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
        parser.exit(1, "Missing or malformed bot spell snapshot\n")
    classes, entries, linked = counts
    print(f"Matched {classes} bot classes and {entries} entries. "
          f"Verified linked names for {linked} entries and all available mana and recast fields.")


if __name__ == "__main__":
    main()
