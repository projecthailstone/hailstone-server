"""Compare private beta and HS Control aura and evolution snapshots offline.

Beta contains auras, stages, npcs, spells and items. Control contains auras
(the rows from GET aura-directory) and stages (all items in order from GET
content/items_evolving_details). Keep both files outside the checkout.
Only aggregate counts and fixed diagnostics are printed.
"""

import argparse
from collections import Counter
import json
from pathlib import Path


AURA_FIELDS = ("type", "name", "npc_type", "spell_id", "distance", "aura_type",
               "spawn_type", "movement", "duration", "icon", "cast_time")
STAGE_FIELDS = ("item_evo_id", "item_evolve_level", "item_id", "type", "sub_type", "required_amount")


class Mismatch(ValueError):
    """Never include snapshot values in messages."""


def indexed(rows, key="id"):
    result = {}
    for row in rows:
        value = row[key]
        if type(value) is not int:
            raise Mismatch("Invalid beta key")
        if value in result:
            raise Mismatch("Duplicate beta key")
        result[value] = row
    return result


def value(raw):
    return None if raw is None else str(raw)


def persistent(spell):
    # hs-control/aura_sql.h coalesces missing spells and null effects to zero.
    if spell is None:
        return "0"
    slots = [spell[f"effectid_{i}"] for i in range(1, 13)]
    return "1" if 351 in slots else "0"


def compare(beta, control):
    auras = indexed(beta["auras"], "type")
    stages = indexed(beta["stages"])
    npcs = indexed(beta["npcs"])
    spells = indexed(beta["spells"])
    items = indexed(beta["items"])
    if not all((auras, stages, npcs, spells, items)):
        raise Mismatch("Incomplete beta fixture")
    if len(control["auras"]) != len(auras) or len(control["stages"]) != len(stages):
        raise Mismatch("Row counts differ")

    linked_casts = linked_effects = linked_npcs = 0
    for key, actual in zip(sorted(auras), control["auras"]):
        row = auras[key]
        cast = spells.get(key)
        effect = spells.get(row["spell_id"])
        npc = npcs.get(row["npc_type"])
        expected = {field: value(row[field]) for field in AURA_FIELDS}
        expected.update(casting_name=cast["name"] if cast else None,
                        spell_name=effect["name"] if effect else None,
                        npc_name=npc["name"] if npc else None,
                        new_icon=value(effect["new_icon"]) if effect else None,
                        cast_persistent=persistent(cast), effect_persistent=persistent(effect))
        if actual != expected:
            raise Mismatch("Aura order, fields or linked data differ")
        linked_casts += cast is not None
        linked_effects += effect is not None
        linked_npcs += npc is not None

    # Only the item name is joined by Control. Measure definition consistency
    # independently on the beta input so shared legacy gaps remain visible.
    levels = Counter(row["item_evo_id"] for row in stages.values())
    linked_items = consistent = 0
    for key, actual in zip(sorted(stages), control["stages"]):
        row = stages[key]
        expected = {field: value(row[field]) for field in STAGE_FIELDS}
        expected.update(key={"id": str(key)}, label=value(row["item_id"]))
        item = items.get(row["item_id"])
        if item is not None:
            linked_items += 1
            if item["name"] is not None:
                expected["item_name"] = item["name"]
            consistent += (item["evoitem"] == 1 and item["evoid"] == row["item_evo_id"] and
                           item["evolvinglevel"] == row["item_evolve_level"] and
                           item["evomax"] == levels[row["item_evo_id"]])
        if actual != expected:
            raise Mismatch("Evolution stage order, fields or item links differ")
    return dict(auras=len(auras), casting_spells=linked_casts, effect_spells=linked_effects,
                persistent_casts=sum(row["cast_persistent"] == "1" for row in control["auras"]),
                persistent_effects=sum(row["effect_persistent"] == "1" for row in control["auras"]),
                npcs=linked_npcs, chains=len(levels), stages=len(stages), linked_items=linked_items,
                missing_items=len(stages) - linked_items, beta_matching_item_metadata=consistent,
                beta_mismatched_item_metadata=linked_items - consistent)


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
        parser.exit(1, "Missing or malformed aura or evolution snapshot\n")
    print(json.dumps(counts, sort_keys=True))


if __name__ == "__main__":
    main()
