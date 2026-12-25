"""Compare private beta and HS Control database strings offline.

Beta has strings (all db_str rows). Control has pages (complete responses
to GET content/db_str?limit=500, following next) and searches (query strings
mapped to complete responses). Optionally include keyOrder from the table
descriptor. --legacy takes the exact GET client-files?type=dbstring bytes.
Keep files outside the checkout. Only counts and fixed diagnostics are shown.
"""

import argparse
import json
from pathlib import Path
from urllib.parse import parse_qsl


class Mismatch(ValueError):
    """Diagnostics must never include player or operator data."""


def check_page(page, expected, start, limit):
    stop = start + limit
    if page["table"] != "db_str" or type(page["total"]) is not int or page["total"] != len(expected):
        raise Mismatch("Wrong string table or total")
    if page["next"] != (str(stop) if stop < len(expected) else None):
        raise Mismatch("String cursor mismatch")
    if page["items"] != expected[start:stop]:
        raise Mismatch("String keys, order, full labels or page length differ")


def search(items, query, page):
    pairs = parse_qsl(query.removeprefix("?"), keep_blank_values=True, strict_parsing=True, errors="strict")
    args = dict(pairs)
    if len(args) != len(pairs) or args.keys() - {"type", "id", "q", "limit", "after"}:
        raise Mismatch("Unsupported or repeated string query parameter")
    start = int(args.get("after", "0"))
    limit = int(args.get("limit", "100"))
    if start < 0 or not 1 <= limit <= 500:
        raise Mismatch("Invalid string page bounds")
    filters = {k: str(int(args[k])) for k in ("type", "id") if k in args}
    # The browser sends digit-only queries as id. The API's generic q
    # additionally matches text containing those digits, and escapes % and _.
    term = args.get("q", "").casefold()
    numeric = str(int(term)) if term.isascii() and term.isdigit() and len(term) <= 20 else None
    matches = [r for r in items if all(r["key"][k] == v for k, v in filters.items())
               and (r["key"]["id"] == numeric or term in r["label"].casefold())]
    check_page(page, matches, start, limit)


def compare(beta, control, legacy=None):
    values = {}
    for row in beta["strings"]:
        key = row["id"], row["type"]
        if any(type(n) is not int for n in key) or not isinstance(row["value"], str):
            raise Mismatch("Invalid string key or value")
        if key in values:
            raise Mismatch("Duplicate beta string key")
        values[key] = row["value"]
    pages = control["pages"]
    if not values or len(pages) != (len(values) + 499) // 500 or not control["searches"]:
        raise Mismatch("Incomplete string snapshot")

    # InstallColumns accepts either database primary key order. Neither
    # changes the identity (id, type) or the ID-first legacy file format.
    order = control.get("keyOrder")
    if order is None:
        keys = [(int(item["key"]["id"]), int(item["key"]["type"])) for page in pages for item in page["items"]]
        order = ["id", "type"] if keys == sorted(values) else ["type", "id"]
    if order not in (["id", "type"], ["type", "id"]):
        raise Mismatch("Invalid string primary key order")
    ordered = sorted(values, key=lambda key: key if order[0] == "id" else key[::-1])
    items = [dict(key=dict(id=str(i), type=str(t)), label=values[i, t]) for i, t in ordered]
    for number, page in enumerate(pages):
        check_page(page, items, number * 500, 500)
    for query, page in control["searches"].items():
        search(items, query, page)

    result = dict(strings=len(values), types=len({t for _, t in values}), pages=len(pages),
                  searches=len(control["searches"]), multiline=sum("\n" in v for v in values.values()))
    if legacy is not None:
        if any(any(c in v for c in "^\r\n\x00") for v in values.values()):
            raise Mismatch("Legacy export must reject invalid fields")
        expected = "\n".join(f"{i}^{t}^{values[i, t]}^0" for i, t in sorted(values)).encode("utf-8")
        if legacy != expected:
            raise Mismatch("Legacy string export bytes differ")
        result["legacy_bytes"] = len(legacy)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    parser.add_argument("--legacy", type=Path)
    args = parser.parse_args()
    try:
        result = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()),
                         args.legacy.read_bytes() if args.legacy else None)
    except Mismatch as error:
        parser.exit(1, f"{error}\n")
    except (OSError, ValueError, TypeError, KeyError, AttributeError, OverflowError, RecursionError):
        parser.exit(1, "Missing or malformed string snapshot\n")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
