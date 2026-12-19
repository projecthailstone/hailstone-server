#!/usr/bin/env python3
"""The engine DDL linter (docs/server/hot-patch-ops.md 5.4, slice D5-3b).

Code may not change the schema behind the migration runner's back: in a hot patch the first process of the new
release would run its DDL while the old release runs, outside the expand phase and the linter. So every DDL statement
in the code goes through hs::db::EnsureDdl, and lives in its registry (common/database/engine_ddl.cpp, a Ddl("name",
target, sql) call each), which world database:updates runs in the expand phase. This tool checks that:

  outside-registry   every DDL string literal (CREATE/ALTER/DROP/RENAME TABLE, CREATE/DROP INDEX: C++ literals, raw
                     strings and the SQL(...) macro, adjacent literals joined, comments ignored) in common/, zone/,
                     world/, hs-control/, ucs/, queryserv/, loginserver/ and shared_memory/ is inside a Ddl(...) call
                     in the registry file, or in a file the allowlist names as outside (the runner itself, dump text,
                     offline admin commands), or is the initializer of a constant the custom manifest names as an
                     entry's SQL (such as hs::counters::kCreateSql), in the file that defines it. The migration
                     manifests are not scanned. World recovery may create and drop its connection-local
                     temporary table (common/hs_world_warm.cpp)
  ensure-ddl         EnsureDdl(...) is called only inside the registry (engine_ddl.{h,cpp}): code elsewhere calls
                     EnsureEngineDdl(db, name), so every statement a process may run is a registry entry that world
                     database:updates --phase expand also runs
  manifest-run       a constant that holds a custom migration's SQL is named only by the manifest, its own definition
                     and declarations, and calls that only read it (MANIFEST_READERS, such as ParseSeed): code that ran
                     it would change the schema outside the migration runner
  not-allowed        every registry name is in the allowlist: today's statements, frozen. A new table or column is a
                     custom migration with phase expand, never a new registry entry
  expand             every registry statement passes the migration linter's expand rules (migration_lint.py): a
                     statement expand allows, no AFTER/FIRST, no new column on a table in replaced_tables.txt, and an
                     online ALGORITHM on an ALTER of a player-database table (target Player)
  stale              an allowlist line that matches nothing fails, so the list cannot go stale

The allowlist (engine_ddl_allow.txt beside this script), one line each, tab separated, '#' starts a comment:
  entry    <name>  <where it is used>        a registry statement
  outside  <path>  <reason>                  a file whose DDL is not run by an ordinary process at boot

Usage:
  engine_ddl_lint.py [--root DIR] [--allow FILE] [--replaced FILE] [--list] [--json]
    --list   print every DDL literal found, with where it is and what covers it
Exit codes: 0 passed, 1 findings, 2 the tool could not run.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
from pathlib import Path
import re
import sys
from dataclasses import dataclass, field

_HERE = Path(__file__).resolve().parent


def _load(name: str):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, _HERE / f"{name}.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


SQ = _load("hs_sql_source")
ML = _load("migration_lint")

DEFAULT_ROOT = _HERE.parents[1]
REGISTRY = "common/database/engine_ddl.cpp"
HELPERS = {"Ddl": 0, "EnsureDdl": 1}  # call name -> the argument that holds the statement's name
REGISTRY_FILES = (REGISTRY, "common/database/engine_ddl.h")  # where EnsureDdl itself is declared, defined and called
MANIFEST_READERS = {"ParseSeed"}  # calls that read a migration constant's text without running it
DDL = re.compile(
    r"(?:^|[;\n])\s*(CREATE\s+(?:OR\s+REPLACE\s+)?(?:TEMPORARY\s+)?TABLE|ALTER\s+(?:ONLINE\s+|IGNORE\s+)*TABLE|"
    r"DROP\s+(?:TEMPORARY\s+)?TABLE|RENAME\s+TABLE|CREATE\s+(?:UNIQUE\s+|FULLTEXT\s+|SPATIAL\s+)?INDEX|DROP\s+INDEX)\b",
    re.I,
)


@dataclass
class Found:
    file: str
    line: int
    text: str
    helper: str = ""  # "Ddl" or "EnsureDdl" when inside one
    name: str = ""
    target: str = ""  # "Player" or "Content" (Ddl only)
    cover: str = ""   # what makes it acceptable: "registry", "outside", "manifest", or ""
    assigned: str = ""  # the name the literal initializes (name = "..."), if it does


@dataclass
class AllowLine:
    kind: str
    key: str
    reason: str
    line: int
    used: bool = False


def read_allow(path: Path) -> tuple[list[AllowLine], list[str]]:
    out, errors = [], []
    if not path.is_file():
        return out, [f"{path}: not found"]
    for n, raw in enumerate(path.read_text().splitlines(), 1):
        if raw.lstrip().startswith("#") or not raw.strip():
            continue
        parts = [p for p in raw.split("\t") if p != ""]
        if len(parts) < 3 or parts[0] not in ("entry", "outside"):
            errors.append(f"{path.name}:{n}: want entry|outside <name or path> <reason>, tab separated")
            continue
        out.append(AllowLine(parts[0], parts[1], parts[2], n))
    return out, errors


def _args_of(toks, open_idx: int) -> list[list]:
    """The top-level arguments of the call whose '(' is at toks[open_idx]."""
    args, cur, depth = [], [], 0
    for t in toks[open_idx + 1:]:
        if t.kind == "punct" and t.text in "([{":
            depth += 1
        elif t.kind == "punct" and t.text in ")]}":
            if depth == 0:
                break
            depth -= 1
        if depth == 0 and t.kind == "punct" and t.text == ",":
            args.append(cur)
            cur = []
            continue
        cur.append(t)
    args.append(cur)
    return args


def find_ddl(root: Path, manifest_sql: dict[tuple[str, str], str]) -> list[Found]:
    """Every DDL literal. manifest_sql: (file, constant name) -> the SQL of a custom entry defined there."""
    out: list[Found] = []
    for f in ML._source_files(root):
        rel = ML._rel(root, f)
        if ML.is_manifest(rel):
            continue
        text = f.read_text(errors="replace")
        if not re.search(r"(?i)\b(TABLE|INDEX)\b", text):
            continue
        toks = SQ.code_tokens(SQ.lex(text))
        stack: list[tuple[str, int]] = []  # (the identifier before an opening bracket, its index)
        for k, t in enumerate(toks):
            if t.kind == "punct" and t.text in "({":
                name = toks[k - 1].text if k and toks[k - 1].kind == "id" else ""
                stack.append((name, k))
                continue
            if t.kind == "punct" and t.text in ")}":
                if stack:
                    stack.pop()
                continue
            if t.kind != "str" or not DDL.search(t.text):
                continue
            fd = Found(rel, t.line, t.text)
            for name, idx in reversed(stack):
                if name in HELPERS:
                    args = _args_of(toks, idx)
                    pos = HELPERS[name]
                    fd.helper = name
                    if len(args) > pos:
                        strs = [a.text for a in args[pos] if a.kind == "str"]
                        ids = [a.text for a in args[pos] if a.kind == "id"]
                        fd.name = strs[0] if strs else "::".join(ids)
                    if name == "Ddl" and len(args) > 1:
                        ids = [a.text for a in args[1] if a.kind == "id"]
                        fd.target = ids[-1] if ids else ""
                    break
            if k >= 2 and toks[k - 1].kind == "punct" and toks[k - 1].text == "=" and toks[k - 2].kind == "id":
                fd.assigned = toks[k - 2].text
            if fd.assigned and manifest_sql.get((rel, fd.assigned)) == t.text:
                fd.cover = "manifest"
            out.append(fd)
    return out


def _enclosing_calls(toks) -> list[list[str]]:
    """For each token, the names of the calls it is an argument of, innermost last."""
    out, stack = [], []
    for k, t in enumerate(toks):
        if t.kind == "punct" and t.text in "({[":
            stack.append(toks[k - 1].text if t.text == "(" and k and toks[k - 1].kind == "id" else "")
            out.append(list(stack))
            continue
        if t.kind == "punct" and t.text in ")}]":
            if stack:
                stack.pop()
        out.append(list(stack))
    return out


def find_calls(root: Path, names: set[str], manifest_names: set[str]) -> list[str]:
    """ensure-ddl and manifest-run findings: EnsureDdl calls outside the registry, and a migration constant used by
    anything but its definition, a declaration or a reading call."""
    out = []
    for f in ML._source_files(root):
        rel = ML._rel(root, f)
        if ML.is_manifest(rel):
            continue
        text = f.read_text(errors="replace")
        if "EnsureDdl" not in text and not any(n in text for n in manifest_names):
            continue
        toks = SQ.code_tokens(SQ.lex(text))
        calls = None
        for k, t in enumerate(toks):
            if t.kind != "id":
                continue
            nxt = toks[k + 1] if k + 1 < len(toks) else None
            if t.text in names and rel not in REGISTRY_FILES and nxt is not None and nxt.text == "(":
                out.append(f"{rel}:{t.line}: ensure-ddl: {t.text}(...) outside the registry: call "
                           "hs::db::EnsureEngineDdl(db, name) with a registry entry instead")
            if t.text in manifest_names:
                if nxt is not None and nxt.kind == "punct" and nxt.text == "=":
                    continue  # its definition
                j = k - 1
                decl = False
                while j >= 0 and not (toks[j].kind == "punct" and toks[j].text in ";{}"):
                    if toks[j].kind == "id" and toks[j].text == "extern":
                        decl = True
                    j -= 1
                if decl:
                    continue
                if calls is None:
                    calls = _enclosing_calls(toks)
                if any(c in MANIFEST_READERS for c in calls[k]):
                    continue
                out.append(f"{rel}:{t.line}: manifest-run: {t.text} is a custom migration's SQL; only the manifest "
                           f"runs it (readers allowed: {', '.join(sorted(MANIFEST_READERS))})")
    return out


def fill(sql: str, name: str) -> str:
    """A fmt::format template with its fields filled: the table's {} with the entry's table, any other with 1."""
    table = name.split(".", 1)[0]
    sql = re.sub(r"(?i)(TABLE\s+(?:IF\s+NOT\s+EXISTS\s+)?`?)\{\}", lambda m: m.group(1) + table, sql, count=1)
    return sql.replace("{}", "1")


def expand_problems(fd: Found, replaced: set[str], roles: dict[str, str]) -> list[str]:
    sql = fill(fd.text, fd.name)
    stmts = SQ.sql_statements(sql)
    out = []
    if len(stmts) != 1:
        out.append(f"holds {len(stmts)} statements: one per registry entry")
    entry = ML.Entry("engine", 0, fd.name, sql, content=(fd.target == "Content"))
    for text in stmts:
        s = SQ.classify(text)
        for rule, msg in ML.lint_statement(entry, s, set(), replaced, roles, "expand"):
            out.append(f"{rule}: {msg}")
    return out


@dataclass
class Report:
    found: list[Found] = field(default_factory=list)
    findings: list[str] = field(default_factory=list)


def lint(root: Path, allow_path: Path, replaced_path: Path) -> Report:
    rep = Report()
    allows, errors = read_allow(allow_path)
    rep.findings.extend(errors)
    entries = {a.key: a for a in allows if a.kind == "entry"}
    outside = {a.key: a for a in allows if a.kind == "outside"}
    custom = ML.parse_manifest(root / ML.MANIFESTS["custom"], "custom", root)
    manifest_sql: dict[tuple[str, str], str] = {}
    for e in custom:
        if e.sql_from and e.sql:
            text, where = ML.find_constant(root, e.sql_from)
            if text:
                manifest_sql[(where, e.sql_from.split("::")[-1])] = text
    replaced = ML.read_replaced(replaced_path)
    roles = ML.load_roles(root)
    rep.found = find_ddl(root, manifest_sql)
    names_seen: dict[str, Found] = {}
    for fd in rep.found:
        where = f"{fd.file}:{fd.line}"
        if fd.cover == "manifest":
            continue
        if fd.helper == "Ddl" and fd.file == REGISTRY:
            fd.cover = "registry"
            if fd.name in names_seen:
                rep.findings.append(f"{where}: not-allowed: [{fd.name}] is in the registry twice")
            names_seen[fd.name] = fd
            a = entries.get(fd.name)
            if a is None:
                rep.findings.append(
                    f"{where}: not-allowed: [{fd.name}] is not in {allow_path.name}. A new engine table or column is a "
                    "custom migration with phase expand (hot-patch-ops.md 5.4), not a registry entry")
            else:
                a.used = True
            if fd.helper == "Ddl" and fd.target not in ("Player", "Content"):
                rep.findings.append(f"{where}: registry entry [{fd.name}] has no target (T::Player or T::Content)")
            for p in expand_problems(fd, replaced, roles):
                rep.findings.append(f"{where}: expand: [{fd.name}] {p}")
            continue
        # PreciseClearsSql builds the name from kOnlineTable. Only the two literal prefixes of
        # that session-local table are exempt. Persistent DDL in the same file still fails.
        if fd.file == "common/hs_world_warm.cpp" and fd.text in (
                "CREATE TEMPORARY TABLE `", "DROP TEMPORARY TABLE IF EXISTS `"):
            fd.cover = "temporary"
            continue
        o = outside.get(fd.file)
        if o is not None:
            o.used = True
            fd.cover = "outside"
            continue
        first = " ".join(fd.text.split())[:60]
        rep.findings.append(
            f"{where}: outside-registry: DDL that does not go through hs::db::EnsureDdl ({first}...). Engine tables "
            f"are in {REGISTRY}; new ones are custom migrations")
    rep.findings.extend(find_calls(root, {"EnsureDdl"}, {n for _, n in manifest_sql}))
    for a in allows:
        if not a.used:
            rep.findings.append(f"{allow_path.name}:{a.line}: stale: {a.kind} {a.key} matches nothing: remove the line")
    return rep


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="engine_ddl_lint.py")
    p.add_argument("--root", default=str(DEFAULT_ROOT))
    p.add_argument("--allow")
    p.add_argument("--replaced")
    p.add_argument("--list", action="store_true")
    p.add_argument("--json", action="store_true")
    args = p.parse_args(argv)
    root = Path(args.root).resolve()
    if not (root / "common").is_dir():
        print(f"engine_ddl_lint: {root} is not a source tree", file=sys.stderr)
        return 2
    allow = Path(args.allow) if args.allow else _HERE / "engine_ddl_allow.txt"
    replaced = Path(args.replaced) if args.replaced else root / "utils/scripts/replaced_tables.txt"
    rep = lint(root, allow, replaced)
    if args.json:
        print(json.dumps({"found": [f.__dict__ for f in rep.found], "findings": rep.findings,
                          "passed": not rep.findings}, indent=2))
    else:
        if args.list:
            for fd in rep.found:
                first = " ".join(fd.text.split())[:70]
                print(f"{fd.file}:{fd.line}\t{fd.cover or '-'}\t{fd.name or '-'}\t{first}")
        for line in rep.findings:
            print(line)
        registry = sum(1 for f in rep.found if f.cover == "registry")
        print(f"engine_ddl_lint: {len(rep.found)} DDL literals ({registry} in the registry), {len(rep.findings)} findings")
    return 1 if rep.findings else 0


if __name__ == "__main__":
    sys.exit(main())
