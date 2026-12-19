#!/usr/bin/env python3
"""The migration linter (docs/server/hot-patch-ops.md 5.1 and 5.3, slice D5-3b).

A schema change ships in halves that run while the old build is still running (expand), or after it has stopped
(data's counted pass, contract). This tool reads each migration's SQL out of the manifest (no database) and checks it
against its phase:

  phase-statement     every statement is one its phase allows (5.1):
                        expand    CREATE TABLE; ADD COLUMN nullable or with a default (AUTO_INCREMENT counts);
                                  ADD INDEX/KEY; CREATE INDEX; MODIFY/CHANGE of a column with its own name that the
                                  linter proves a widening (below); SET DEFAULT; INSERT of new rows (seed data);
                                  anything at all on a table the same entry creates
                        data      UPDATE, DELETE, INSERT ... ON DUPLICATE KEY UPDATE, REPLACE, plus expand's INSERT
                        contract  DROP, RENAME, CHANGE to another name, ADD COLUMN NOT NULL without a default,
                                  TRUNCATE, DELETE (removing seed rows), any MODIFY/CHANGE (a widening one too)
                      A MODIFY or same-name CHANGE is a widening when, against the column's old definition, NULL stays
                      allowed, a DEFAULT stays, the type keeps every value (an integer as wide or wider with the same
                      sign, or unsigned to a wider signed; a CHAR/VARCHAR/BINARY/VARBINARY as long or longer, CHAR to
                      VARCHAR; a larger TEXT or BLOB; DECIMAL with as many integer and fraction digits; FLOAT to
                      DOUBLE; ENUM/SET values added at the end; more fractional seconds), the character set,
                      collation and ZEROFILL are unchanged, and it gains no key, AUTO_INCREMENT or generation. The old
                      definition is the one earlier entries of the manifest left (CREATE TABLE, ADD COLUMN, MODIFY,
                      CHANGE), else a comment line in the entry "widens: <table>.<column> <old definition>" (for a
                      stock table, checked by the reviewer against the schema). Without one the change is contract.
                      Content tables follow the same rule
  after-first         no AFTER/FIRST in ADD COLUMN, MODIFY or CHANGE: four real SELECT * queries read columns by
                      position (section 2)
                        offline   anything (ENGINE, CONVERT, UNIQUE and FOREIGN keys, PARTITION, procedures ...)
  replaced-table      no new column on a table in replaced_tables.txt: the old build REPLACEs whole rows there and would
                      reset it
  online-alter        an ALTER TABLE or CREATE INDEX on a player-server table (an entry with content_schema_update false;
                      the player, runtime and logs schemas share that server) says ALGORITHM=INSTANT, or
                      ALGORITHM=INPLACE with LOCK=NONE, so MariaDB refuses rather than silently copies the table under a
                      lock. A table the same entry creates is exempt
  after-release       a contract entry names after_release; no other entry does
  data-comment        a data entry says how the new build treats the old representation (5.1 rule 1): a comment (the
                      C++ comment just above the entry or an SQL comment) holding "rule-1: writes-both" or
                      "rule-1: derived"
  batch-where         a statement with {batch_rows} has LIMIT {batch_rows} and leaves the rows it converted: an UPDATE's
                      WHERE names a column its SET assigns; an INSERT ... SELECT's WHERE has NOT EXISTS, NOT IN or
                      IS NULL (the runner counts rows matched, CLIENT_FOUND_ROWS, so a WHERE that keeps matching the
                      same rows never ends, 5.2.1)
  contract-touched    an expand entry touches no table or column that an earlier contract entry drops or renames
  phase-missing       a custom entry names its phase (the unit tests and the runner also refuse one without)
  sql-source          the entry's SQL could be read (a literal, or a const char* constant this tool can find)

replaced_tables.txt is made by this script and never edited by hand: every table that a Repository::ReplaceOne/
ReplaceMany call names (the repository's TableName()), and every REPLACE INTO in the code (C++ string literals, raw
strings and the SQL(...) macro included, adjacent literals joined, matched without regard to case or line breaks),
in common/, zone/, world/, hs-control/, ucs/, queryserv/, loginserver/ and shared_memory/, migration manifests left out.

Usage:
  migration_lint.py [lint] [--since N] [--track custom|server|bots|all] [--json]
                                   lint the manifest's entries (custom by default; server and bots entries only when
                                   they name a phase: an unmarked one is offline, owner answer 4.36)
  migration_lint.py replaced [--write | --check]
                                   print the replaced tables; --write updates replaced_tables.txt, --check fails when
                                   the checked-in file differs from a fresh run
Options:
  --root DIR        the source tree (default: the checkout this script is in)
  --manifest FILE   lint this manifest file instead (repeatable; the track is guessed from its name, else custom)
  --replaced FILE   the replaced tables (default utils/scripts/replaced_tables.txt)
  --allow FILE      the allowlist (default utils/scripts/migration_lint_allow.txt beside this script): one line each,
                    tab separated, '#' starts a comment: <track> <version> <rule> <reason>. A line that excuses nothing
                    fails, so the list cannot go stale (not checked with --since or --manifest)
  --since N         only the entries above version N (the plan phase: the migrations a release adds)
Exit codes: 0 passed, 1 findings (or a stale allowlist line, or replaced_tables.txt out of date), 2 the tool could not
run.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import sys
from dataclasses import dataclass, field

_HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location("hs_sql_source", _HERE / "hs_sql_source.py")
assert _spec is not None and _spec.loader is not None
SQ = importlib.util.module_from_spec(_spec)
sys.modules.setdefault("hs_sql_source", SQ)
_spec.loader.exec_module(SQ)

DEFAULT_ROOT = _HERE.parents[1]
MANIFESTS = {
    "server": "common/database/database_update_manifest.h",
    "bots": "common/database/database_update_manifest_bots.h",
    "custom": "common/database/database_update_manifest_custom.h",
}
SCAN_DIRS = ("common", "zone", "world", "hs-control", "ucs", "queryserv", "loginserver", "shared_memory")
PHASES = ("expand", "data", "contract", "offline")
RULE1 = re.compile(r"rule[ -]?1\s*:\s*(writes[ -]both|dual[ -]write|derived?)", re.I)
SHA = re.compile(r"^[0-9a-f]{7,40}$")


# ---------------------------------------------------------------------------------------------------------------------
# The manifest


@dataclass
class Entry:
    track: str
    version: int
    description: str = ""
    sql: str = ""
    sql_from: str = ""  # "" for a literal, else the constant's name
    content: bool = False
    phase: str = ""  # "" when unset
    after_release: str = ""
    needs: list[int] = field(default_factory=list)
    comment: str = ""
    file: str = ""
    line: int = 0
    error: str = ""


def _rel(root: Path, p: Path) -> str:
    try:
        return str(p.resolve().relative_to(root.resolve()))
    except ValueError:
        return str(p)


def _source_files(root: Path, dirs=SCAN_DIRS) -> list[Path]:
    out = []
    for d in dirs:
        base = root / d
        if not base.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [x for x in dirnames if x not in ("build", ".git")]
            for f in filenames:
                if f.endswith((".cpp", ".h", ".hpp", ".cc")):
                    out.append(Path(dirpath) / f)
    return sorted(out)


def find_constant(root: Path, qualified: str) -> tuple[str, str]:
    """The text of a `const char* const name = "...";` (or std::string, string_view) constant: (text, file), or
    ("", reason). `qualified` is ns::name; the file that declares it inside that namespace wins."""
    parts = qualified.split("::")
    name = parts[-1]
    namespaces = [p for p in parts[:-1] if p]
    pattern = re.compile(r"\b" + re.escape(name) + r"\s*(?:\[\s*\])?\s*=\s*(?:u8|u|U|L)?R?\"")
    found = []
    for f in _source_files(root, ("common", "world", "zone", "hs-control")):
        try:
            text = f.read_text(errors="replace")
        except OSError:
            continue
        if not pattern.search(text):
            continue
        toks = SQ.code_tokens(SQ.lex(text))
        for k, t in enumerate(toks):
            if t.kind == "id" and t.text == name and k + 2 < len(toks) and \
                    toks[k + 1].kind == "punct" and toks[k + 1].text == "=" and toks[k + 2].kind == "str":
                score = sum(1 for ns in namespaces if re.search(r"namespace\s+[\w:]*\b" + re.escape(ns) + r"\b", text))
                found.append((score, toks[k + 2].text, _rel(root, f)))
    if not found:
        return "", f"constant [{qualified}] not found"
    found.sort(key=lambda x: -x[0])
    if len(found) > 1 and found[0][0] == found[1][0]:
        return "", f"constant [{qualified}] is ambiguous ({found[0][2]}, {found[1][2]})"
    return found[0][1], found[0][2]


def parse_manifest(path: Path, track: str, root: Path) -> list[Entry]:
    text = path.read_text(errors="replace")
    toks = SQ.lex(text)
    entries: list[Entry] = []
    comments: list[str] = []
    i = 0
    while i < len(toks):
        t = toks[i]
        if t.kind == "comment":
            comments.append(t.text)
            i += 1
            continue
        if t.kind == "id" and t.text == "ManifestEntry" and i + 1 < len(toks) and toks[i + 1].text == "{":
            # the fields, up to the matching brace
            depth, j = 0, i + 1
            body = []
            while j < len(toks):
                if toks[j].kind == "punct" and toks[j].text == "{":
                    depth += 1
                elif toks[j].kind == "punct" and toks[j].text == "}":
                    depth -= 1
                    if depth == 0:
                        break
                if depth >= 1 and j > i + 1:
                    body.append(toks[j])
                j += 1
            e = _entry_from(body, track, root)
            e.comment = "\n".join(comments)
            e.file = _rel(root, path)
            e.line = t.line
            entries.append(e)
            comments = []
            i = j + 1
            continue
        if t.kind == "punct" and t.text in ";}":
            comments = []
        if t.kind == "punct" and t.text == "," and entries:
            pass  # the comma after an entry keeps the comments that follow for the next one
        i += 1
    return entries


def _entry_from(body: list, track: str, root: Path) -> Entry:
    e = Entry(track, 0)
    code = [t for t in body if t.kind != "comment"]
    k = 0
    while k < len(code):
        t = code[k]
        if t.kind == "punct" and t.text == "." and k + 2 < len(code) and code[k + 1].kind == "id" and code[k + 2].text == "=":
            name = code[k + 1].text
            k += 3
            # the value: up to the next top-level comma
            depth, val = 0, []
            while k < len(code):
                v = code[k]
                if v.kind == "punct" and v.text in "({":
                    depth += 1
                elif v.kind == "punct" and v.text in ")}":
                    if depth == 0:
                        break
                    depth -= 1
                elif v.kind == "punct" and v.text == "," and depth == 0:
                    break
                val.append(v)
                k += 1
            _set_field(e, name, val, root)
            continue
        k += 1
    return e


def _set_field(e: Entry, name: str, val: list, root: Path) -> None:
    strs = [v.text for v in val if v.kind == "str"]
    if name == "version":
        nums = [v.text for v in val if v.kind == "num"]
        e.version = int(nums[0]) if nums else 0
    elif name == "description":
        e.description = "".join(strs)
    elif name == "sql":
        if strs:
            e.sql = "".join(strs)
        else:
            ident = "".join(v.text for v in val if v.kind in ("id", "punct"))
            e.sql_from = ident
            e.sql, where = find_constant(root, ident)
            if not e.sql:
                e.error = where
    elif name == "content_schema_update":
        e.content = any(v.text == "true" for v in val)
    elif name == "phase":
        ids = [v.text for v in val if v.kind == "id"]
        e.phase = ids[-1].lower() if ids and ids[-1] != "Unset" else ""
    elif name == "after_release":
        e.after_release = "".join(strs)
    elif name == "needs":
        e.needs = [int(v.text) for v in val if v.kind == "num"]


def load_entries(root: Path, tracks: list[str], manifests: list[Path] | None) -> list[Entry]:
    out = []
    if manifests:
        for m in manifests:
            track = "custom"
            for t, rel in MANIFESTS.items():
                if Path(rel).name == m.name:
                    track = t
            if "bots" in m.name:
                track = "bots"
            out.extend(parse_manifest(m, track, root))
        return out
    for t in tracks:
        p = root / MANIFESTS[t]
        if p.is_file():
            out.extend(parse_manifest(p, t, root))
    return out


# ---------------------------------------------------------------------------------------------------------------------
# Context: table roles and replaced tables


def load_roles(root: Path) -> dict[str, str]:
    """kRuntime and kLogs of common/database/db_roles.cpp: table -> "runtime" or "logs" (every other is player)."""
    p = root / "common/database/db_roles.cpp"
    out: dict[str, str] = {}
    if not p.is_file():
        return out
    toks = SQ.code_tokens(SQ.lex(p.read_text(errors="replace")))
    for k, t in enumerate(toks):
        if t.kind == "id" and t.text in ("kRuntime", "kLogs") and k + 1 < len(toks) and toks[k + 1].text == "=":
            role = "runtime" if t.text == "kRuntime" else "logs"
            j = k + 2
            while j < len(toks) and toks[j].text != ";":
                if toks[j].kind == "str":
                    out[toks[j].text] = role
                j += 1
    return out


def read_replaced(path: Path) -> set[str]:
    out = set()
    if not path.is_file():
        return out
    for line in path.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line:
            out.add(line.split()[0].lower())
    return out


_REPLACE_INTO = re.compile(
    r"\bREPLACE\s+(?:LOW_PRIORITY\s+|DELAYED\s+)?INTO\s+(`?)([A-Za-z_][A-Za-z0-9_$]*)\1(?:\s*\.\s*(`?)([A-Za-z_][A-Za-z0-9_$]*)\3)?",
    re.I,
)


def repository_tables(root: Path) -> dict[str, str]:
    """Repository class -> its table (TableName(), through the base class)."""
    parent: dict[str, str] = {}
    own: dict[str, str] = {}
    base = root / "common/repositories"
    if not base.is_dir():
        return {}
    for f in sorted(base.rglob("*.h")):
        toks = SQ.code_tokens(SQ.lex(f.read_text(errors="replace")))
        current = ""
        for k, t in enumerate(toks):
            if t.kind == "id" and t.text == "class" and k + 2 < len(toks) and toks[k + 1].kind == "id" and \
                    toks[k + 2].text in ("{", ":", "final"):
                current = toks[k + 1].text
                j = k + 2
                if j < len(toks) and toks[j].text == "final":
                    j += 1
                if j + 2 < len(toks) and toks[j].text == ":" and toks[j + 1].text == "public":
                    parent[current] = toks[j + 2].text
            if current and t.kind == "id" and t.text == "TableName" and k + 3 < len(toks) and \
                    toks[k + 1].text == "(" and toks[k + 2].text == ")" and toks[k + 3].text == "{":
                j = k + 4
                while j < len(toks) and toks[j].text != "}":
                    if toks[j].kind == "str":
                        own[current] = toks[j].text
                        break
                    j += 1
    out = {}
    for cls in set(parent) | set(own):
        c, seen = cls, set()
        while c and c not in own and c not in seen:
            seen.add(c)
            c = parent.get(c, "")
        if c in own:
            out[cls] = own[c]
    return out


def is_manifest(rel: str) -> bool:
    return bool(re.match(r"common/database/database_update_manifest\w*\.h$", rel))


def scan_replaced(root: Path) -> dict[str, set[str]]:
    """table -> the files that REPLACE it (lower-case names)."""
    repos = repository_tables(root)
    out: dict[str, set[str]] = {}

    def add(table: str, rel: str):
        if table and "{" not in table:
            out.setdefault(table.lower(), set()).add(rel)

    for f in _source_files(root):
        rel = _rel(root, f)
        if is_manifest(rel):
            continue
        text = f.read_text(errors="replace")
        if "eplace" not in text and "EPLACE" not in text:
            continue
        toks = SQ.code_tokens(SQ.lex(text))
        file_class = ""
        if rel.startswith("common/repositories/") and "/base/" not in rel:
            for k, t in enumerate(toks):
                if t.kind == "id" and t.text == "class" and k + 2 < len(toks) and toks[k + 2].text in ("{", ":", "final"):
                    file_class = toks[k + 1].text
                    break
        for k, t in enumerate(toks):
            if t.kind == "str":
                for m in _REPLACE_INTO.finditer(t.text):
                    add(m.group(4) or m.group(2), rel)
            elif t.kind == "id" and t.text in ("ReplaceOne", "ReplaceMany") and k + 1 < len(toks) and \
                    toks[k + 1].text == "(":
                prev = toks[k - 1] if k else None
                if prev is not None and prev.text == "::" and k >= 2 and toks[k - 2].kind == "id":
                    cls = toks[k - 2].text
                    if cls in repos:
                        add(repos[cls], rel)
                elif file_class and prev is not None and (prev.text == "return" or prev.kind == "punct") and \
                        file_class in repos:
                    add(repos[file_class], rel)  # an unqualified call inside a repository
    return out


REPLACED_HEADER = """\
# Tables the code rewrites whole rows of: Repository::ReplaceOne/ReplaceMany (the repository's table) and REPLACE INTO
# in C++ literals, any case, across lines. An old build would reset a column it does not know, so an expand migration
# adds no column to these tables (docs/server/hot-patch-ops.md 5.1, 5.3): new data goes in a side table keyed by
# the same primary key. Made by utils/scripts/migration_lint.py replaced --write; never edit by hand.
"""


def replaced_text(tables) -> str:
    return REPLACED_HEADER + "".join(t + "\n" for t in sorted(tables))


# ---------------------------------------------------------------------------------------------------------------------
# The rules


@dataclass
class Finding:
    track: str
    version: int
    description: str
    rule: str
    message: str
    allowed: str = ""

    def line(self) -> str:
        tail = f" (allowed: {self.allowed})" if self.allowed else ""
        return f"{self.track} {self.version} [{self.description}]: {self.rule}: {self.message}{tail}"


def _online(s) -> bool:
    return s.algorithm == "INSTANT" or (s.algorithm == "INPLACE" and s.lock == "NONE")


def statement_phases(s, created: set[str], old_of=None) -> tuple[set[str], str]:
    """The phases a statement may run in, and why it is not expand when it isn't."""
    t = s.table.lower()
    if s.kind == "neutral":
        return set(PHASES), ""
    if t and t in created:
        return set(PHASES), ""  # the entry's own new table
    if s.kind == "create_table":
        return {"expand", "offline"}, ""
    if s.kind == "create_index":
        if s.unique:
            return {"offline"}, "a UNIQUE index can refuse the old build's writes"
        return {"expand", "offline"}, ""
    if s.kind == "alter_table":
        allowed = set(PHASES)
        reasons = []
        for sp in s.specs:
            ph, why = spec_phases(sp, old_of(t, sp.column.lower()) if old_of and sp.column else None)
            allowed &= ph
            if why:
                reasons.append(why)
        return allowed, "; ".join(reasons)
    if s.kind in ("drop_table", "drop_index", "rename_table"):
        return {"contract", "offline"}, s.kind.replace("_", " ").upper()
    if s.kind == "truncate":
        return {"contract", "offline"}, "TRUNCATE removes rows"
    if s.kind == "insert":
        if s.on_duplicate:
            return {"data", "offline"}, "INSERT ... ON DUPLICATE KEY UPDATE changes existing rows"
        return {"expand", "data", "offline"}, ""
    if s.kind == "replace":
        return {"data", "offline"}, "REPLACE rewrites existing rows"
    if s.kind == "update":
        return {"data", "offline"}, "UPDATE changes existing rows"
    if s.kind == "delete":
        return {"data", "contract", "offline"}, "DELETE removes rows"
    return {"offline"}, "a statement the linter does not know (" + " ".join(s.text.split()[:3]) + ")"


def spec_phases(sp, old=None) -> tuple[set[str], str]:
    """The phases one ALTER specification may run in. `old` is the column's definition before it (an earlier entry
    or a "widens:" comment), for MODIFY and CHANGE."""
    if sp.kind == "add_column":
        if sp.inline_key and not sp.auto_increment:
            return {"offline"}, f"ADD COLUMN {sp.column} with a UNIQUE or PRIMARY key"
        if not sp.nullable and not sp.has_default and not sp.auto_increment and not sp.generated:
            return {"contract", "offline"}, f"ADD COLUMN {sp.column} NOT NULL without a default"
        return {"expand", "offline"}, ""
    if sp.kind in ("add_index",):
        return {"expand", "offline"}, ""
    if sp.kind in ("option",):
        return set(PHASES), ""
    if sp.kind == "set_default":
        return {"expand", "offline"}, ""
    if sp.kind in ("modify", "change"):
        # 5.1: only a widening is expand; narrowing, NULL to NOT NULL, a lost default are contract. The linter proves
        # the widening against the column's old definition, so without one it is contract
        verb = sp.kind.upper()
        if sp.kind == "change" and sp.column.lower() != sp.new_name.lower():
            return {"contract", "offline"}, f"CHANGE renames {sp.column} to {sp.new_name}"
        if old is None:
            return {"contract", "offline"}, (f"{verb} {sp.column} with no old definition to prove it a widening (an "
                                             f"earlier entry's, or a comment \"widens: <table>.{sp.column} <old "
                                             "definition>\")")
        why = SQ.column_widens(old, sp)
        if why:
            return {"contract", "offline"}, f"{verb} {why}"
        return {"expand", "contract", "offline"}, ""  # a widening is safe in either half
    if sp.kind in ("drop_column", "drop_index", "drop_other", "drop_default", "rename_column", "rename_table",
                   "rename_index"):
        return {"contract", "offline"}, sp.kind.replace("_", " ").upper() + (f" {sp.column}" if sp.column else "")
    if sp.kind in ("add_unique", "add_primary"):
        return {"offline"}, "a UNIQUE or PRIMARY key can refuse the old build's writes"
    if sp.kind == "add_foreign":
        return {"offline"}, "a FOREIGN key can refuse the old build's writes"
    if sp.kind == "table_option":
        return {"offline"}, "a table option that copies the table (" + sp.text[:40] + ")"
    return {"offline"}, "an ALTER the linter does not know (" + sp.text[:40] + ")"


def lint_statement(e: Entry, s, created: set[str], replaced: set[str], roles: dict[str, str],
                   phase: str, old_of=None) -> list[tuple[str, str]]:
    """(rule, message) for one statement of an entry. old_of(table, column) gives a column's definition before the
    entry (a Spec), or None."""
    out = []
    t = s.table.lower()
    allowed, why = statement_phases(s, created, old_of)
    if phase and phase not in allowed:
        what = why or s.kind.replace("_", " ")
        out.append(("phase-statement", f"{what} on [{s.table}] is not allowed in {'an' if phase[0] in 'aeiou' else 'a'} {phase} entry "
                                       f"(allowed in: {', '.join(p for p in PHASES if p in allowed)})"))
    if phase == "offline":
        return out
    own = t in created
    if s.kind == "alter_table":
        for sp in s.specs:
            if sp.kind == "add_column" and sp.position and not own:
                out.append(("after-first", f"ADD COLUMN {sp.column} {sp.position} on [{s.table}]: add it at the end "
                                           "(SELECT * readers take columns by position)"))
            if sp.kind in ("modify", "change") and sp.position and not own:
                out.append(("after-first", f"{sp.kind.upper()} {sp.column} {sp.position} on [{s.table}] moves a column "
                                           "(SELECT * readers take columns by position)"))
            if sp.kind == "add_column" and t in replaced and not own:
                out.append(("replaced-table", f"ADD COLUMN {sp.column} on [{s.table}], which the code REPLACEs "
                                              "(replaced_tables.txt): put the new data in a side table"))
    if s.kind in ("alter_table", "create_index") and not e.content and not own and not _online(s):
        only_options = s.kind == "alter_table" and all(sp.kind == "option" for sp in s.specs)
        if not only_options:
            role = roles.get(t, "player")
            out.append(("online-alter", f"{s.kind.replace('_', ' ').upper()} on [{s.table}] ({role} schema) needs "
                                        "ALGORITHM=INSTANT, or ALGORITHM=INPLACE, LOCK=NONE"))
    return out


def lint_batch(stmt) -> str:
    """Why a {batch_rows} statement may never end, or ""."""
    words = stmt.words
    if not any(w.kind == "param" and w.text == "{batch_rows}" for w in words):
        return ""
    limit_ok = any(words[j].kw("LIMIT") and j + 1 < len(words) and words[j + 1].text == "{batch_rows}"
                   for j in range(len(words)))
    if not limit_ok:
        return "{batch_rows} must be the statement's LIMIT"
    where = SQ.where_words(words)
    if stmt.kind == "update":
        if not where:
            return "a batched UPDATE needs a WHERE that leaves the rows it converted"
        assigned = set(SQ.set_columns(words))
        named = {w.text.lower() for w in where if w.kind == "id"}
        if not assigned & named:
            return ("a batched UPDATE's WHERE must name a column its SET assigns (" + ", ".join(sorted(assigned)) +
                    "), so a converted row no longer matches")
        return ""
    if stmt.kind == "delete":
        return ""
    if stmt.kind in ("insert", "replace"):
        ups = [w.upper for w in where if w.kind == "id"]
        text = " ".join(ups)
        if "NOT EXISTS" in text or "NOT IN" in text or "IS NULL" in text:
            return ""
        return "a batched INSERT ... SELECT needs NOT EXISTS, NOT IN or an IS NULL anti-join in its WHERE"
    return "only UPDATE, DELETE and INSERT ... SELECT may be batched"


WIDENS = re.compile(r"widens:\s*`?([A-Za-z_][A-Za-z0-9_$]*)`?\.`?([A-Za-z_][A-Za-z0-9_$]*)`?[ \t]+([^\n]+)", re.I)


def widens_comments(text: str) -> dict[tuple[str, str], object]:
    """The old column definitions an entry states: a comment line "widens: <table>.<column> <old definition>"."""
    out = {}
    for m in WIDENS.finditer(text):
        defn = m.group(3).strip().rstrip("*/").strip()
        words = [SQ.W("id", m.group(2), True)] + SQ.sql_tokens(defn)
        out[(m.group(1).lower(), m.group(2).lower())] = SQ._column_def(words, "add_column")
    return out


def _remember(known: dict, s) -> None:
    """What a statement leaves a column defined as, for a later entry's MODIFY or CHANGE."""
    t = s.table.lower()
    if not t:
        return
    if s.kind == "create_table":
        for c in s.columns:
            known.setdefault((t, c.column.lower()), c)
        return
    if s.kind in ("drop_table", "rename_table"):
        for name in (s.tables or [t]):
            for key in [k for k in known if k[0] == name.lower()]:
                del known[key]
        return
    for sp in s.specs:
        col = sp.column.lower()
        if sp.kind in ("add_column", "modify"):
            known[(t, col)] = sp
        elif sp.kind == "change":
            known.pop((t, col), None)
            known[(t, sp.new_name.lower())] = sp
        elif sp.kind in ("drop_column", "rename_column"):
            known.pop((t, col), None)


def lint_entries(entries: list[Entry], replaced: set[str], roles: dict[str, str]) -> list[Finding]:
    findings: list[Finding] = []
    dropped_tables: dict[str, int] = {}
    dropped_columns: dict[tuple[str, str], int] = {}
    known: dict[tuple[str, str], object] = {}  # (table, column) -> its definition as the earlier entries left it
    for e in sorted(entries, key=lambda x: (x.track, x.version)):
        def add(rule: str, msg: str):
            findings.append(Finding(e.track, e.version, e.description, rule, msg))

        stated = widens_comments(e.comment + "\n" + SQ.sql_comments(e.sql))

        def old_of(table: str, column: str):
            return known.get((table, column)) or stated.get((table, column))

        phase = e.phase
        if not phase:
            if e.track == "custom":
                add("phase-missing", "a custom entry must name its phase (expand, data, contract or offline)")
            for text in SQ.sql_statements(e.sql):
                _remember(known, SQ.classify(text))
            continue  # upstream and bots: offline unless marked (4.36); offline allows anything
        if e.error:
            add("sql-source", e.error)
            continue
        if phase == "contract" and not e.after_release:
            add("after-release", "a contract entry names after_release (the release after which nothing reads what it "
                                 "removes)")
        if e.after_release and phase != "contract":
            add("after-release", f"only contract entries name after_release (this one is {phase})")
        if e.after_release and not SHA.match(e.after_release):
            add("after-release", f"after_release [{e.after_release}] is not a commit sha (7-40 lower-case hex)")
        if phase == "data" and not RULE1.search(e.comment + "\n" + SQ.sql_comments(e.sql)):
            add("data-comment", "a data entry says how the new build treats the old form (5.1 rule 1): a comment "
                                "\"rule-1: writes-both\" or \"rule-1: derived\"")
        created: set[str] = set()
        for text in SQ.sql_statements(e.sql):
            s = SQ.classify(text)
            for rule, msg in lint_statement(e, s, created, replaced, roles, phase, old_of):
                add(rule, msg)
            why = lint_batch(s)
            if why:
                add("batch-where", why)
            t = s.table.lower()
            if phase == "expand":
                touched = [t] if t else []
                for name in touched:
                    if name in dropped_tables and name not in created:
                        add("contract-touched", f"[{s.table}] is dropped or renamed by contract entry "
                                                f"{dropped_tables[name]}")
                for sp in s.specs:
                    key = (t, sp.column.lower())
                    if sp.column and key in dropped_columns:
                        add("contract-touched", f"[{s.table}.{sp.column}] is dropped or renamed by contract entry "
                                                f"{dropped_columns[key]}")
            if s.kind == "create_table" and t:
                created.add(t)
            _remember(known, s)
            if phase == "contract":
                if s.kind in ("drop_table", "rename_table"):
                    for name in (s.tables or [s.table]):
                        dropped_tables[name.lower()] = e.version
                for sp in s.specs:
                    if sp.kind in ("drop_column", "rename_column") or (sp.kind == "change" and
                                                                       sp.column.lower() != sp.new_name.lower()):
                        dropped_columns[(t, sp.column.lower())] = e.version
                    if sp.kind == "rename_table":
                        dropped_tables[t] = e.version
    return findings


# ---------------------------------------------------------------------------------------------------------------------
# The allowlist


@dataclass
class Allow:
    track: str
    version: int
    rule: str
    reason: str
    line: int
    used: bool = False


def read_allow(path: Path) -> tuple[list[Allow], list[str]]:
    out, errors = [], []
    if not path.is_file():
        return out, errors
    for n, raw in enumerate(path.read_text().splitlines(), 1):
        line = raw.split("#", 1)[0].rstrip() if not raw.lstrip().startswith("#") else ""
        if not line.strip():
            continue
        parts = [p for p in line.split("\t") if p != ""]
        if len(parts) < 4 or not parts[1].isdigit():
            errors.append(f"{path.name}:{n}: want <track> <version> <rule> <reason>, tab separated")
            continue
        out.append(Allow(parts[0], int(parts[1]), parts[2], parts[3], n))
    return out, errors


def apply_allow(findings: list[Finding], allows: list[Allow]) -> None:
    for f in findings:
        for a in allows:
            if a.track == f.track and a.version == f.version and a.rule == f.rule:
                f.allowed = a.reason
                a.used = True


# ---------------------------------------------------------------------------------------------------------------------


def cmd_lint(args) -> int:
    root = Path(args.root).resolve()
    tracks = list(MANIFESTS) if args.track == "all" else [args.track]
    manifests = [Path(m) for m in args.manifest] if args.manifest else None
    try:
        entries = load_entries(root, tracks, manifests)
    except OSError as ex:
        print(f"migration_lint: {ex}", file=sys.stderr)
        return 2
    if not entries:
        print("migration_lint: no manifest entries found", file=sys.stderr)
        return 2
    replaced = read_replaced(Path(args.replaced) if args.replaced else root / "utils/scripts/replaced_tables.txt")
    roles = load_roles(root)
    findings = lint_entries(entries, replaced, roles)
    if args.since is not None:
        findings = [f for f in findings if f.version > args.since]
    allow_path = Path(args.allow) if args.allow else _HERE / "migration_lint_allow.txt"
    allows, errors = read_allow(allow_path)
    apply_allow(findings, allows)
    stale = []
    if args.since is None and not args.manifest:
        stale = [a for a in allows if not a.used and (a.track in tracks)]
    failing = [f for f in findings if not f.allowed]
    linted = [e for e in entries if args.since is None or e.version > args.since]
    if args.json:
        print(json.dumps({
            "entries": len(linted),
            "findings": [f.__dict__ for f in findings],
            "stale_allow": [a.__dict__ for a in stale],
            "errors": errors,
            "passed": not failing and not stale and not errors,
        }, indent=2))
    else:
        for f in findings:
            print(f.line())
        for a in stale:
            print(f"{allow_path.name}:{a.line}: {a.track} {a.version} {a.rule} excuses nothing: remove the line")
        for err in errors:
            print(err)
        print(f"migration_lint: {len(linted)} entries, {len(findings)} findings, {len(findings) - len(failing)} "
              f"allowed, {len(failing)} failing" + (f", {len(stale)} stale allow lines" if stale else ""))
    return 1 if failing or stale or errors else 0


def cmd_replaced(args) -> int:
    root = Path(args.root).resolve()
    tables = scan_replaced(root)
    text = replaced_text(tables)
    path = Path(args.replaced) if args.replaced else root / "utils/scripts/replaced_tables.txt"
    if args.write:
        path.write_text(text)
        print(f"wrote {len(tables)} tables to {path}")
        return 0
    if args.check:
        have = path.read_text() if path.is_file() else ""
        if have != text:
            old = read_replaced(path)
            new = set(tables)
            for t in sorted(new - old):
                print(f"missing from {path.name}: {t} ({', '.join(sorted(tables[t]))})")
            for t in sorted(old - new):
                print(f"no longer replaced: {t}")
            print(f"{path.name} is out of date: run utils/scripts/migration_lint.py replaced --write")
            return 1
        print(f"{path.name}: up to date ({len(tables)} tables)")
        return 0
    for t in sorted(tables):
        print(f"{t}\t{', '.join(sorted(tables[t]))}")
    return 0


def main(argv=None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    command = "lint"
    if argv and argv[0] in ("lint", "replaced"):
        command = argv.pop(0)
    p = argparse.ArgumentParser(prog="migration_lint.py " + command)
    p.add_argument("--root", default=str(DEFAULT_ROOT))
    p.add_argument("--replaced")
    if command == "lint":
        p.add_argument("--manifest", action="append")
        p.add_argument("--allow")
        p.add_argument("--since", type=int)
        p.add_argument("--track", default="custom", choices=["custom", "server", "bots", "all"])
        p.add_argument("--json", action="store_true")
        args = p.parse_args(argv)
        return cmd_lint(args)
    g = p.add_mutually_exclusive_group()
    g.add_argument("--write", action="store_true")
    g.add_argument("--check", action="store_true")
    args = p.parse_args(argv)
    return cmd_replaced(args)


if __name__ == "__main__":
    sys.exit(main())
