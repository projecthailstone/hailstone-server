"""Compare private beta faction editor and Control snapshots offline.

Beta has player/npc directories in name/id order and the raw content arrays
used below, including items and npc_types for assignment checks. Control has
flattened player/npc directories, details by kind then ID, and searches keyed
by URL query. Only report aggregate diagnostics.
Zero is a sentinel. TaskClientState::RewardTask treats zero amounts as NPC
template rewards, unlike beta which counts every reward as a player faction.
"""

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
from urllib.parse import parse_qsl


class Mismatch(ValueError):
    """No private data may be included in diagnostics."""


def check(condition, message):
    if not condition:
        raise Mismatch(message)


def fields(row, keys):
    return {k: None if row[k] is None else str(row[k]) for k in keys.split()}


def index(rows, key="id"):
    result = {int(r[key]): r for r in rows}
    check(len(result) == len(rows), "Duplicate IDs")
    return result


def group(rows, key):
    result = defaultdict(list)
    for row in rows:
        result[int(row[key])].append(row)
    return result


def ref(row, extra="", label="name"):
    return {"id": str(row["id"]), "name": row[label] or "", "extra": extra}


def directory(beta, kind, headers, mods, entries, primary, tasks):
    npc = kind == "npc"
    check(set(index(beta[kind])) == set(headers), "Incomplete beta directory")
    result = {}
    for summary in beta[kind]:
        key = int(summary["id"])
        if key <= 0:
            continue
        row = headers[key]
        check(summary["name"] == (row["name"] or ""), "Beta header name differs")
        rewards = tasks[key]
        counts = {"tasks": sum(bool(t["faction_amount"]) != npc for t in rewards)}
        label = ""
        if npc:
            fid = int(row["primaryfaction"])
            label = summary["primary_name"] if fid > 0 else ""
            check(fid == summary["primary_faction"] and
                  bool(row["ignore_primary_assist"]) == summary["ignore_primary_assist"] and
                  len(entries[key]) == summary["entry_count"], "Beta template fields differ")
            counts.update(entries=len(entries[key]), npcs=summary["npc_count"])
            columns = "id name primaryfaction ignore_primary_assist"
        else:
            check(row["base"] == summary["base"] and len(mods[key]) == summary["modifier_count"]
                  and primary[key] == summary["npc_template_count"]
                  and entries[key] == summary["npc_standing_count"]
                  and len(rewards) == summary["task_reference_count"], "Beta faction fields differ")
            counts.update(modifiers=len(mods[key]), primary=primary[key], standings=entries[key],
                          items=summary["item_reference_count"])
            columns = "id name base"
        result[key] = {"row": fields(row, columns), "primaryName": label,
                       "counts": {k: str(v) for k, v in counts.items()}}
    check(result, "Empty faction directory")
    return result


def assignments(beta):
    # Count each item once even if multiple slots target the same faction.
    items = defaultdict(list)
    for item in index(beta["items"]).values():
        for key in {item[f"factionmod{i}"] for i in range(1, 5)}:
            if key and key > 0:
                items[key].append(ref(item))
    npcs = defaultdict(list)
    for npc in index(beta["npc_types"]).values():
        key = npc["npc_faction_id"]
        if key and key > 0:
            npcs[key].append(fields(npc, "id name level race class"))
    return items, npcs


def linked(rows, assigned, npc):
    # Compare complete records by identity, independent of SQL name collation.
    if not npc and len(assigned) > 50:
        assigned = sorted(assigned, key=lambda r: (r["name"].casefold(), int(r["id"])))[:50]
    check(index(rows) == index(assigned), "Linked NPC or item rows differ")


def compare(beta, control):
    items, npcs = assignments(beta)
    players = index(beta["faction_lists"])
    templates = index(beta["npc_factions"])
    template_order = index(beta["npc"])
    # Reuse beta SQL sorting to avoid guessing the database collation.
    ranks = {r["id"]: i for i, r in enumerate(beta["player"])}
    bounds = index(beta["faction_base_data"], "client_faction_id")
    mods = group(beta["faction_list_mods"], "faction_id")
    last = max(index(beta["faction_list_mods"]), default=0)
    entries = group(beta["npc_faction_entries"], "npc_faction_id")
    standings = Counter(int(r["faction_id"]) for r in beta["npc_faction_entries"])
    primary = Counter(int(r["primaryfaction"]) for r in templates.values())
    tasks = group(beta["tasks"], "faction_reward")
    associations = Counter()
    for row in beta["faction_associations"]:
        associations.update({row["id"], *(row[f"id_{i}"] for i in range(1, 11))})

    directories = {}
    suggestions = {}
    details = 0
    for kind in ("player", "npc"):
        npc = kind == "npc"
        expected = directory(beta, kind, templates if npc else players, mods,
                             entries if npc else standings, primary, tasks)
        for key, summary in expected.items():
            assigned = npcs[key] if npc else items[key]
            check(len(assigned) == int(summary["counts"]["npcs" if npc else "items"]),
                  "Faction assignment total differs")
            if npc:
                fid = summary["row"]["primaryfaction"]
                label = players.get(int(fid), {}).get("name") if int(fid) > 0 else ""
                check(summary["primaryName"] == (label or ""), "Template primary label differs")
        directories[kind] = list(expected.values())
        check(control[kind] == directories[kind], f"{kind} directory order, fields or counts differ")
        gap = 1
        while gap in expected:
            gap += 1
        suggestions[kind] = {"nextId": str(gap) if gap <= (2147483647 if npc else 32767) else "",
                             "nextMod": "" if npc or last >= 4294967295 else str(last + 1)}
        samples = control["details"][kind]
        check(samples, "Need detail samples from both directories")
        for raw, actual in samples.items():
            key = int(raw)
            summary = expected[key]
            counts = dict(summary["counts"])
            rewards = [ref(t, label="title") for t in tasks[key] if bool(t["faction_amount"]) != npc]
            detail = {**summary, "counts": counts,
                      "tasks": sorted(rewards, key=lambda r: (r["name"].casefold(), int(r["id"])))[:50]}
            if npc:
                linked(actual["npcs"], npcs[key], True)
                lines = [{"row": fields(e, "npc_faction_id faction_id value npc_value temp"),
                          "name": players.get(e["faction_id"], {}).get("name")} for e in entries[key]]
                detail.update(npcs=actual["npcs"], entries=sorted(lines, key=lambda e: (
                    ranks.get(int(e["row"]["faction_id"]), -1), int(e["row"]["faction_id"]))))
            else:
                linked(actual["items"], items[key], False)
                counts["associations"] = str(associations[key])
                base = None
                if key in bounds:
                    row = bounds[key]
                    base = fields(row, "client_faction_id min max")
                    for i in range(1, 4):
                        value = row[f"unk_hero_{i}"]
                        base[f"unk_hero{i}"] = str(value) if value is not None else None
                users = []
                for tid, template in template_order.items():
                    main = template["primary_faction"] == key
                    hit = any(e["faction_id"] == key for e in entries[tid])
                    if main or hit:
                        users.append(ref(template, "both" if main and hit else "primary" if main else "standing"))
                ordered = sorted(mods[key], key=lambda r: (r["mod_name"].casefold(), r["id"]))
                detail.update(items=actual["items"], base=base, templates=users[:50],
                              modifiers=[fields(r, "id faction_id mod_name mod") for r in ordered])
            check(detail == actual, f"{kind} detail fields or references differ")
            details += 1

    check(control["searches"], "Missing filtered pages")
    for query, page in control["searches"].items():
        params = dict(parse_qsl(query.split("?")[-1]))
        kind = params["kind"]
        q = params.get("q", "").casefold()
        start, limit = int(params.get("offset", 0)), int(params.get("limit", 25))
        identity = str(int(q)) if q.isascii() and q.isdigit() else ""
        found = [r for r in directories[kind] if q in (r["row"]["name"] or "").casefold()
                 or r["row"]["id"] == identity]
        check(page == {**suggestions[kind], "total": len(found), "items": found[start:start + limit]},
              "Search membership, order, page or suggestions differ")
    return len(control["player"]), len(control["npc"]), details, len(control["searches"])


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
        parser.exit(1, "Missing or malformed faction snapshot\n")
    print("Matched %d player factions, %d NPC templates, %d details and %d pages" % counts)


if __name__ == "__main__":
    main()
