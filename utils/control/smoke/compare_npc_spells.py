"""Check matching private NPC spell snapshots offline. Keep files outside the checkout.

Beta keys: lists (npc_spells), entries (npc_spells_entries), assignments
(npc_types id and npc_spells_id), names (spells_new id and name).
Control keys: lists and entries (all pages of npc-spell-lists and
content/npc_spells_entries in ID order), filters (search strings mapped
to ordered list ID strings). Include both numeric and text searches.
"""

import argparse
from collections import Counter
import json
from pathlib import Path
from urllib.parse import unquote_plus


FIELDS = ("npc_spells_id", "spellid", "type", "minlevel", "maxlevel", "priority",
          "manacost", "recast_delay", "resist_adjust", "min_hp", "max_hp",
          "min_expansion", "max_expansion", "content_flags", "content_flags_disabled")


class Mismatch(ValueError):
    """Only fixed diagnostics and aggregate counts may be reported."""


def indexed(rows):
    result = {int(row["id"]): row for row in rows}
    if len(result) != len(rows):
        raise Mismatch("Duplicate beta IDs")
    return result


def compare(beta, control):
    lists = indexed(beta["lists"])
    entries = indexed(beta["entries"])
    assignments = indexed(beta["assignments"])
    names = indexed(beta["names"])
    if not lists or not entries or not names or not assignments:
        raise Mismatch("Incomplete beta fixture")
    spell_counts = Counter(int(row["npc_spells_id"]) for row in entries.values())
    npc_counts = Counter(int(row["npc_spells_id"]) for row in assignments.values())
    ordered = sorted(lists)
    expected_lists = [
        {"id": str(key), "name": lists[key]["name"] or "", "parent_list": str(lists[key]["parent_list"]),
         "spell_count": str(spell_counts[key]), "npc_count": str(npc_counts[key])}
        for key in ordered
    ]
    if control["lists"] != expected_lists:
        raise Mismatch("Spell list order, IDs, names, parents or direct counts differ")

    if len(control["entries"]) != len(entries):
        raise Mismatch("Entry counts differ")
    linked = 0
    for key, actual in zip(sorted(entries), control["entries"]):
        entry = entries[key]
        if actual["key"] != {"id": str(key)}:
            raise Mismatch("Entry key or order differs")
        for field in FIELDS:
            value = entry[field]
            if field not in actual or actual[field] != (None if value is None else str(value)):
                raise Mismatch(f"Entry field mismatch in {field}")
        name = names.get(int(entry["spellid"]), {}).get("name")
        if actual.get("spell_name") != name or ("spell_name" in actual) != (name is not None):
            raise Mismatch("Linked spell name differs")
        linked += name is not None

    numeric = text = 0
    for raw, ids in control["filters"].items():
        query = unquote_plus(raw[2:]) if raw.startswith("q=") else raw
        if query.isascii() and query.isdigit():
            numeric += 1
            matches = [str(key) for key in ordered if key == int(query)]
        else:
            text += bool(query)
            matches = [row["id"] for row in expected_lists if query.casefold() in row["name"].casefold()]
        if ids != matches:
            raise Mismatch("Spell list filter membership or order differs")
    if not numeric or not text:
        raise Mismatch("Need both numeric and text spell list filters")
    return len(lists), len(entries), linked, len(assignments), len(control["filters"])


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
        parser.exit(1, "Missing or malformed NPC spell snapshot\n")
    lists, entries, linked, assignments, filters = counts
    print(f"Matched {lists} spell lists, {entries} entries, {linked} linked names, "
          f"counts from {assignments} NPCs and {filters} filters")


if __name__ == "__main__":
    main()
