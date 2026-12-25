"""Compare private tradeskill snapshots offline without printing row data.

Beta contains recipes, entries and items (id, name, icon). Control contains
pages (ascending ID, limit 100), details (recipe ID to GET recipe response)
and searches (URL query to GET recipes response). Use matching snapshots.
"""

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
from urllib.parse import parse_qsl


SUMMARY = "id name tradeskill skillneeded trivial enabled quest".split()
RECIPE = SUMMARY + """nofail replace_container notes must_learn learned_by_item_id
min_expansion max_expansion content_flags content_flags_disabled""".split()
ENTRY = "id recipe_id item_id successcount failcount componentcount salvagecount iscontainer".split()


class Mismatch(ValueError):
    """Use static diagnostic messages or allowlisted field names only."""


def check(ok, message):
    if not ok:
        raise Mismatch(message)


def indexed(rows):
    result = {int(r["id"]): r for r in rows}
    check(len(result) == len(rows), "Duplicate beta keys")
    return result


def values(row, columns):
    return {field: None if row[field] is None else str(row[field]) for field in columns}


def suggestion(rows):
    last = max(rows, default=0)
    return "" if last >= 2147483647 else str(last + 1)


def filtered(directory, query):
    params = dict(parse_qsl(query.split("?", 1)[-1]))
    q = params.get("q", "").casefold()
    identity = str(int(q)) if q.isascii() and q.isdigit() else ""
    skill = params.get("skill")
    trivial = params.get("maxTrivial")
    rows = [
        row for row in directory
        if (q in row["name"].casefold() or row["id"] == identity)
        and (not skill or int(row["tradeskill"]) == int(skill))
        and (not trivial or int(row["trivial"]) <= int(trivial))
    ]
    column = params.get("sort", "name")
    direction = params.get("direction", "asc")
    check(column in ("id", "name", "skillneeded", "trivial") and direction in ("asc", "desc"),
          "Invalid sort in search fixture")
    # Start in ascending ID order. A stable sort retains that tie-breaker
    # even when the primary field sorts descending.
    rows.sort(key=lambda r: r[column].casefold() if column == "name" else int(r[column]),
              reverse=direction == "desc")
    offset, limit = int(params.get("offset", 0)), int(params.get("limit", 25))
    return {"total": len(rows), "items": rows[offset:offset + limit]}


def compare(beta, control):
    recipes = indexed(beta["recipes"])
    entries = indexed(beta["entries"])
    items = indexed(beta["items"])
    ids = sorted(key for key in recipes if key > 0)
    check(ids and entries and items, "Incomplete beta snapshot")
    by_recipe = defaultdict(list)
    for key in sorted(entries):
        row = entries[key]
        by_recipe[int(row["recipe_id"])].append(row)

    directory = [dict(values(recipes[key], SUMMARY), entries=str(len(by_recipe[key]))) for key in ids]
    counts = Counter(row["tradeskill"] for row in directory)
    suggestions = {"nextId": suggestion(recipes), "nextEntry": suggestion(entries)}
    metadata = {**suggestions, "counts": dict(counts)}
    pages = control["pages"]
    check(len(pages) == (len(ids) + 99) // 100, "Missing or extra directory pages")
    for i, page in enumerate(pages):
        check(page == {**metadata, "total": len(ids), "items": directory[i * 100:(i + 1) * 100]},
              "Directory page, counts, order or ID suggestions differ")

    searches = control["searches"]
    check(searches, "Missing search pages")
    for query, page in searches.items():
        check(page == {**metadata, **filtered(directory, query)}, "Search rows, counts, order or suggestions differ")

    details = control["details"]
    sampled = 0
    linked = 0
    for raw, detail in details.items():
        key = int(raw)
        check(raw == str(key) and key > 0 and key in recipes, "Unknown detail ID")
        row = recipes[key]
        expected = values(row, RECIPE)
        for field in RECIPE:
            check(detail["row"][field] == expected[field], f"Recipe field differs: {field}")
        children = [values(e, ENTRY) for e in by_recipe[key]]
        check(detail["entries"] == children, "Recipe entry order, keys, roles or quantities differ")
        item_ids = {int(e["item_id"]) for e in by_recipe[key]}
        item_ids.add(int(row["learned_by_item_id"]))
        labels = {str(i): {"name": items[i]["name"] or "", "icon": str(items[i]["icon"])}
                  for i in item_ids if i in items}
        check(detail["items"] == labels, "Recipe item name, icon or linked IDs differ")
        check(detail == {**suggestions, "row": expected, "entries": children, "items": labels},
              "Detail shape or ID suggestions differ")
        sampled += len(children)
        linked += len(labels)

    check(sampled, "Need recipe details with entries")
    for predicate, message in [
        (lambda r: 0 in (r["min_expansion"], r["max_expansion"]), "Sample a zero expansion bound"),
        (lambda r: None in (r["notes"], r["content_flags"], r["content_flags_disabled"]), "Sample nullable text"),
    ]:
        if any(predicate(recipes[i]) for i in ids):
            check(any(predicate(recipes[int(key)]) for key in details), message)
    return len(ids), len(counts), len(pages), len(searches), len(details), sampled, linked


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    try:
        counts = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    except Mismatch as error:
        parser.exit(1, f"{error}\n")
    except (ValueError, KeyError, TypeError, AttributeError, OSError, OverflowError, RecursionError):
        parser.exit(1, "Missing or malformed recipe snapshot\n")
    print("Matched %d recipes, %d skills, %d directory pages, %d filtered pages, "
          "%d details, %d sampled entries and %d item links" % counts)


if __name__ == "__main__":
    main()
