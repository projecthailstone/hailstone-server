"""Compare beta title and flag definitions with private HS Control pages offline.

Beta has titles and flags arrays. Control has titles and flags arrays of whole
GET responses, offset 0 then steps of 50 through more=false, captured without
players.read. Control categories maps linked, progression and special to the
corresponding filtered title pages or ordered ID lists. Keep captures private.
Only aggregate counts or fixed diagnostics are printed.
"""

import argparse
import json
from pathlib import Path


TITLE_FIELDS = set("id skill_id min_skill_value max_skill_value min_aa_points max_aa_points "
                   "class gender char_id status item_id prefix suffix title_set".split())
FLAG_FIELDS = {"id", "flag_name", "enabled", "notes"}
CATEGORIES = ("linked", "progression", "special")


class Mismatch(ValueError):
    """Do not include values from the capture in error messages."""


def definitions(rows, fields):
    if not isinstance(rows, list) or not rows:
        raise Mismatch("Missing beta definitions")
    indexed = {}
    for row in rows:
        if row.keys() != fields or any(type(v) is not (str if k in {"prefix", "suffix", "flag_name", "notes"} else int)
                                      for k, v in row.items()):
            raise Mismatch("Invalid beta definition fields")
        if row["id"] in indexed:
            raise Mismatch("Duplicate beta definition ID")
        indexed[row["id"]] = {key: str(value) for key, value in row.items()}
    return [indexed[key] for key in sorted(indexed)]


def category(row):
    if int(row["item_id"]) > 0 or int(row["char_id"]) >= 0:
        return "linked"
    if any(int(row[k]) >= 0 for k in ("skill_id", "min_aa_points", "max_aa_points")):
        return "progression"
    if int(row["title_set"]) > 0 or int(row["status"]) >= 0:
        return "special"
    return None


def title_sets(rows):
    sets = {}
    for row in rows:
        key = int(row["title_set"])
        if key > 0:
            sample = (row["prefix"] + " " + row["suffix"]).strip(" ")
            group = sets.setdefault(key, dict(id=str(key), count="0", sample=sample))
            group["count"] = str(int(group["count"]) + 1)
    return [sets[key] for key in sorted(sets)]


def check_pages(pages, rows, sets=None):
    if not isinstance(pages, list) or len(pages) != max(1, (len(rows) + 49) // 50):
        raise Mismatch("Incomplete page sequence")
    for index, page in enumerate(pages):
        start = index * 50
        expected = rows[start:start + 50]
        if type(page["total"]) is not int or page["total"] != len(rows) or page["more"] is not (start + 50 < len(rows)):
            raise Mismatch("Incorrect page total or continuation")
        if page["rows"] != expected:
            raise Mismatch("Definition content or order differs")
        if sets is not None:
            if "characters" in page:
                raise Mismatch("Capture must exclude player lookups")
            if page["sets"] != sets:
                raise Mismatch("Title set counts, samples or order differ")
            allowed = {r["item_id"] for r in expected if int(r["item_id"]) > 0}
            if any(k not in allowed or not isinstance(v, str) for k, v in page.get("items", {}).items()):
                raise Mismatch("Unrelated item lookup")
        else:
            enabled = sum(r["enabled"] == "1" for r in rows)
            for key, value in (("enabledCount", enabled), ("disabledCount", len(rows) - enabled)):
                if type(page[key]) is not int or page[key] != value:
                    raise Mismatch("Flag status totals differ")


def compare(beta, control):
    titles = definitions(beta["titles"], TITLE_FIELDS)
    flags = definitions(beta["flags"], FLAG_FIELDS)
    sets = title_sets(titles)
    check_pages(control["titles"], titles, sets)
    check_pages(control["flags"], flags)
    counts = dict(titles=len(titles), flags=len(flags), sets=len(sets))
    if control["categories"].keys() != set(CATEGORIES):
        raise Mismatch("Incomplete title categories")
    for key in CATEGORIES:
        rows = [r for r in titles if category(r) == key]
        data = control["categories"][key]
        if isinstance(data, list) and all(type(value) in (str, int) for value in data):
            if [str(value) for value in data] != [row["id"] for row in rows]:
                raise Mismatch("Title category membership or order differs")
        else:
            check_pages(data, rows, sets)
        counts[key] = len(rows)
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    try:
        result = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    except Mismatch as error:
        parser.exit(1, f"{error}\n")
    except (OSError, ValueError, KeyError, TypeError, AttributeError, RecursionError):
        parser.exit(1, "Missing or malformed definition snapshot\n")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
