"""Compare private JSON snapshots of NPC searches on two identical fixtures.

Both files hold {"rows": [...], "results": {case: [id, ...]}}. Collect every
page ordered by ID and label each filtered case consistently in both files.
Use the beta's projected columns. Keep all data outside the checkout.
"""

import argparse
import json
from pathlib import Path


FIELDS = ("id", "name", "level", "class", "race", "bodytype", "hp", "mana",
          "mindmg", "maxdmg", "assistradius", "npc_spells_id", "npc_faction_id",
          "texture", "helmtexture", "gender")


def compare(beta, control):
    reference, actual = beta["rows"], control["rows"]
    if not reference or len(reference) != len(actual):
        raise ValueError("NPC count mismatch or empty fixture")
    previous = -1
    for index, (left, right) in enumerate(zip(reference, actual)):
        if int(left["id"]) <= previous:
            raise ValueError("duplicate or unordered beta page")
        previous = int(left["id"])
        for field in FIELDS:
            if str(left[field]) != right[field]:
                raise ValueError(f"mismatched {field} at row {index}")
    queries = beta["results"]
    if not queries or set(queries) != set(control["results"]):
        raise ValueError("missing NPC search cases")
    for index, (key, ids) in enumerate(queries.items()):
        if list(map(str, ids)) != control["results"][key]:
            raise ValueError(f"mismatched NPC results for case {index}")
    return len(reference), len(queries)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    n, cases = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    print(f"Matched {n} NPCs across {len(FIELDS)} fields and {cases} search cases")
