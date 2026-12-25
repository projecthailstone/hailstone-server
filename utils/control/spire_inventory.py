"""Compare a local Valorith Spire checkout with the documented dashboard inventory.

This is a source inventory only. It never starts either server or grants parity.
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]


def strip_comments(source, raw_backticks=False):
    code = []
    quote = None
    i = 0
    while i < len(source):
        ch = source[i]
        if quote:
            code.append(ch)
            if ch == "\\" and i + 1 < len(source) and not (raw_backticks and quote == "`"):
                i += 1
                code.append(source[i])
            elif ch == quote:
                quote = None
        elif ch in "'\"`":
            quote = ch
            code.append(ch)
        elif source.startswith("//", i):
            while i < len(source) and source[i] not in "\r\n":
                code.append(" ")
                i += 1
            continue
        elif source.startswith("/*", i):
            code.extend((" ", " "))
            i += 2
            while i < len(source) and not source.startswith("*/", i):
                code.append("\n" if source[i] == "\n" else " ")
                i += 1
            if i < len(source):
                code.extend((" ", " "))
                i += 2
            else:
                raise ValueError("Unterminated source comment")
            continue
        else:
            code.append(ch)
        i += 1
    if quote:
        raise ValueError("Unterminated source string")
    return "".join(code)


def go_method_returns(source, method):
    strings = re.compile(r"`[^`]*`|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'", re.S)
    bare = strings.sub(lambda match: " " * len(match.group()), source)
    pattern = rf"\bfunc\s*(?:\([^)]*\)\s*)?{re.escape(method)}\s*\(\s*\)\s*string\s*\{{"
    values = []
    for declaration in re.finditer(pattern, bare):
        depth = 1
        closing = declaration.end()
        while closing < len(bare) and depth:
            if bare[closing] == "{":
                depth += 1
            elif bare[closing] == "}":
                depth -= 1
            closing += 1
        if depth:
            raise ValueError(f"Unterminated {method} method")
        body = source[declaration.end():closing - 1]
        returned = re.fullmatch(r'\s*return\s+"((?:\\.|[^"\\])*)"\s*;?\s*', body)
        if not returned:
            raise ValueError(f"Cannot identify one literal return from {method}()")
        values.append(returned[1])
    return values


def content_catalog_tables(catalog):
    if re.search(r'(?<![\w$])(?:u8|u|U|L)?R"', catalog):
        raise ValueError("Raw C++ strings in the Hailstone table catalog need manual review")
    code = strip_comments(catalog)
    strings = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S)
    bare = strings.sub(lambda match: " " * len(match.group()), code)
    if re.search(r"\b\d[\w']*'\w", bare):
        raise ValueError("C++ digit separators in the Hailstone table catalog need manual review")
    tables = set()
    calls = list(re.finditer(r"(?<![\w$])(?:Content|Reloads)\s*\(", bare))
    for call in calls:
        first = re.match(r'\s*"(\w+)"', code[call.end():])
        if first:
            tables.add(first.group(1))
        elif not re.match(r"\s*(?:std::string\b|std::move\s*\()", code[call.end():]):
            raise ValueError("Unrecognized Hailstone content table descriptor")
    return tables


def content_models(source):
    tables = set()
    for path in (source / "internal/models").glob("*.go"):
        if path.name.endswith("_test.go"):
            continue
        code = strip_comments(path.read_text(encoding="utf-8"), raw_backticks=True)
        connections = go_method_returns(code, "Connection")
        if "eqemu_content" in connections:
            table = go_method_returns(code, "TableName")
            if len(connections) != 1 or len(table) != 1 or not re.fullmatch(r"\w+", table[0]):
                raise ValueError(f"Cannot identify the table for {path.name}")
            tables.add(table[0])
    if not tables:
        raise ValueError("No Spire content models found")
    return tables


def route_components(router):
    # Strip comments with string awareness: comment markers in a route import or
    # a comment line must not change the parsed route inventory.
    code = strip_comments(router)

    # This inventory parser does not implement TypeScript regex literals. Router
    # expressions containing slash tokens need review rather than partial counts.
    strings = re.compile(r"'(?:\\.|[^'\\])*'|\"(?:\\.|[^\"\\])*\"|`(?:\\.|[^`\\])*`", re.S)
    bare = strings.sub(lambda match: " " * len(match.group()), code)
    if "/" in bare:
        raise ValueError("Slash expression in router source needs manual review")

    fields = list(re.finditer(r"(?<![\w$])component\s*:", bare))
    # Every component identifier in code must be a supported lazy-import key;
    # this rejects static values, shorthand properties, and `components` maps.
    component_tokens = list(re.finditer(r"(?<![\w$])components?(?![\w$])", bare))
    if len(component_tokens) != len(fields) or any(
        token.group() != "component" or not re.match(r"\s*:", code[token.end():])
        for token in component_tokens
    ):
        raise ValueError("Unrecognized router component format. Review route imports manually.")
    quoted_component_key = any(
        match.group()[1:-1] in {"component", "components"} and re.match(r"\s*(?:\]\s*)?:", code[match.end():])
        for match in strings.finditer(code) if match.group()[0] in "'\""
    )
    if quoted_component_key:
        raise ValueError("Unrecognized quoted router component key. Review route imports manually.")
    paths = []
    for field in fields:
        match = re.match(r"\s*\(\s*\)\s*=>\s*import\(\s*(['\"])([^'\"]+\.vue)\1\s*\)", code[field.end():])
        if not match:
            raise ValueError("Unrecognized router component format. Review route imports manually.")
        paths.append(match.group(2))
    names = {}
    for import_path in paths:
        name = Path(import_path).stem
        previous = names.setdefault(name, import_path)
        if previous != import_path:
            raise ValueError(f"Same-named views have different import paths: {previous} and {import_path}")
    return [Path(path).stem for path in paths]


def runtime_route_counts(raw_json: str):
    """Count recorded runtime route rows, ignoring the placeholder route."""
    rows = json.loads(raw_json)
    if not isinstance(rows, list):
        raise ValueError("Runtime route inventory must be a JSON array")
    pairs = set()
    paths = set()
    counts = Counter()
    for index, row in enumerate(rows):
        if not isinstance(row, dict) or not {"method", "path"} <= row.keys():
            raise ValueError(f"Malformed runtime route row at index {index}")
        method, path = row["method"], row["path"]
        if not isinstance(method, str) or not isinstance(path, str):
            raise ValueError(f"Malformed runtime route row at index {index}")
        if method == "echo_route_not_found":
            continue
        if not method.strip() or not path.strip():
            raise ValueError(f"Empty runtime route method or path at index {index}")
        pairs.add((method, path))
        paths.add(path)
        counts[method] += 1
    return len(pairs), len(paths), dict(sorted(counts.items()))


def runtime_route_counts_file(path: Path):
    """Read and parse a runtime route JSON file, failing clearly on errors."""
    try:
        raw_json = path.read_text(encoding="utf-8")
    except OSError as exc:
        sys.exit(f"Cannot read runtime route JSON {path}: {exc}")
    try:
        return runtime_route_counts(raw_json)
    except ValueError as exc:
        sys.exit(f"Invalid runtime route JSON {path}: {exc}")


# Only whole components covered by the explicit Spire publishing and demo
# exclusions. Releases still includes server crash triage and release notes.
EXCLUDED = frozenset({"SpireChangelog", "Components", "Test", "Coffee", "Break"})
FINDINGS = ("Verified", "Partial", "Gap", "Review", "Excluded")


def classifications(report):
    counts = Counter()
    inventory = []
    sections = list(re.finditer(r"(?ms)^## Workflow inventory\s*\n(.*?)(?=^## |\Z)", report))
    if len(sections) != 1:
        raise ValueError("Cannot find the Workflow inventory section")
    section_text = sections[0].group(1)
    if "<!--" in section_text or "```" in section_text:
        raise ValueError("HTML comments and code fences are not supported in the Workflow inventory")
    lines = section_text.splitlines()
    separator = next((i for i, line in enumerate(lines) if re.fullmatch(r"\s*\|\s*:?-{3,}.*", line)), None)
    if separator is None:
        raise ValueError("Cannot find the Workflow inventory table header")
    rows = []
    table_ended = False
    for line in lines[separator + 1:]:
        if not line.strip():
            table_ended = True
            continue
        if table_ended:
            if "|" in line:
                raise ValueError(f"Inventory table row appears after a blank line: {line}")
            continue
        if not line.lstrip().startswith("|"):
            table_ended = True
            if "|" in line:
                raise ValueError(f"Malformed inventory table row: {line}")
            continue
        row = re.fullmatch(r"\s*\|\s*`([^`]+)`\s*\|\s*([^|]+?)\s*\|\s*([^|]*?)\s*\|\s*", line)
        if not row:
            raise ValueError(f"Malformed inventory row: {line}")
        names = [name.strip() for name in row.group(1).split(",")]
        if any(not re.fullmatch(r"\w+", name) for name in names):
            raise ValueError(f"Invalid component names: {row.group(1)}")
        rows.append((", ".join(names), row.group(2).strip(), row.group(3).strip()))
    for names, status, detail in rows:
        if status not in FINDINGS:
            raise ValueError(f"Unknown finding for {names}: {status}")
        if status == "Verified" and not re.search(r"\[[^]]+\]\([^)]+\)", detail):
            raise ValueError(f"Verified finding needs an evidence link: {names}")
        for name in names.split(", "):
            if status == "Excluded" and (name.strip() not in EXCLUDED or not detail.strip()):
                raise ValueError(f"Missing authorization or rationale for exclusion: {name.strip()}")
            inventory.append(name.strip())
            counts[status] += 1
    return inventory, counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="extracted Spire source directory")
    parser.add_argument("--require-verified", action="store_true",
                        help="also fail if the beta router changed or an in-scope view has an open finding")
    parser.add_argument("--runtime-routes-json", type=Path, metavar="PATH",
                        help="recorded runtime route JSON array; print registered route counts")
    args = parser.parse_args()
    if args.runtime_routes_json:
        pairs, paths, method_counts = runtime_route_counts_file(args.runtime_routes_json)
        print(f"{pairs} registered method/path pairs, {paths} unique paths")
        print("Method counts: " + ", ".join(f"{method} {count}" for method, count in method_counts.items()))
        if not args.require_verified:
            return 0
    router = (args.source / "frontend/src/router.ts").read_text(encoding="utf-8")
    try:
        views = route_components(router)
    except ValueError as exc:
        sys.exit(str(exc))
    report = (ROOT / "docs/server/spire-parity.md").read_text(encoding="utf-8")
    try:
        inventory, counts = classifications(report)
    except ValueError as exc:
        sys.exit(str(exc))
    print(f"{len(views)} router entries, {len(set(views))} unique components")
    print("Reported components: " + ", ".join(f"{counts[key]} {key}" for key in FINDINGS))
    fingerprint = hashlib.sha256(router.encode()).hexdigest()
    reproductions = list(re.finditer(r"(?ms)^## Reproduce the inventory\s*\n(.*?)(?=^## |\Z)", report))
    baselines = re.findall(r"Router SHA-256 `([0-9a-f]{64})`", reproductions[0].group(1)) if len(reproductions) == 1 else []
    changed = len(reproductions) != 1 or len(baselines) != 1 or fingerprint != (baselines[0] if baselines else "")
    if changed:
        print("Router differs from the documented beta. Check paths and access rules.", file=sys.stderr)
    models = content_models(args.source)
    catalog = (ROOT / "common/content_tables.cpp").read_text(encoding="utf-8")
    try:
        tables = content_catalog_tables(catalog)
    except ValueError as exc:
        sys.exit(str(exc))
    if not tables:
        sys.exit("Unrecognized Hailstone table catalog")
    print(f"{len(models)} Spire content tables, {len(tables)} Hailstone SQL descriptors")
    for label, names in [("Shared names", models & tables), ("Only in Spire content models", models - tables),
                         ("Only in Hailstone descriptors", tables - models)]:
        print(f"{label} ({len(names)}): {', '.join(sorted(names))}")
    failed = False
    for label, names in [("Unreviewed", set(views) - set(inventory)),
                         ("Stale", set(inventory) - set(views)),
                         ("Repeated in report", {v for v in inventory if inventory.count(v) > 1})]:
        if names:
            print(f"{label}: {', '.join(sorted(names))}", file=sys.stderr)
            failed = True
    if args.require_verified and (changed or counts["Verified"] + counts["Excluded"] != len(set(views))):
        print("Workflow verification is incomplete. Keep Spire available.", file=sys.stderr)
        failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
