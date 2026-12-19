"""Reading SQL out of C++ sources, shared by migration_lint.py and engine_ddl_lint.py (hot-patch-ops.md 5.3-5.4,
slice D5-3b).

  lex(text)              C++ tokens: string literals (raw strings and the SQL(...) macro included, adjacent literals
                         joined as the compiler joins them), identifiers, numbers, punctuation and comments
  sql_statements(text)   an SQL text split into statements (outside quotes, comments and parentheses)
  sql_tokens(stmt)       an SQL statement's words: identifiers (backticks removed), strings, numbers, punctuation
  classify(stmt)         what a statement does to the schema or the data (a Stmt)

Nothing here runs a database: the statements are read, never executed.
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field

# ---------------------------------------------------------------------------------------------------------------------
# C++


@dataclass
class Tok:
    kind: str  # "str", "id", "num", "punct", "comment"
    text: str
    line: int
    end_line: int = 0


_ID_START = re.compile(r"[A-Za-z_]")
_ID = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
_NUM = re.compile(r"[0-9](?:[0-9A-Za-z_.']|[eEpP][+-])*|\.[0-9][0-9A-Za-z_.']*")
_RAW = re.compile(r'(?:u8|u|U|L)?R"([^(\s\\]{0,16})\(')
_STR_PREFIX = re.compile(r'(?:u8|u|U|L)?"')
_ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", "\\": "\\", '"': '"', "'": "'", "?": "?", "a": "\a",
            "b": "\b", "f": "\f", "v": "\v"}


def _unescape(body: str) -> str:
    out = []
    i = 0
    while i < len(body):
        c = body[i]
        if c == "\\" and i + 1 < len(body):
            n = body[i + 1]
            if n == "\n":  # a line continuation inside a literal
                i += 2
                continue
            out.append(_ESCAPES.get(n, n))
            i += 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def lex(text: str, join: bool = True) -> list[Tok]:
    """C++ tokens. Preprocessor lines are skipped. SQL(...) (a stringizing macro, common/eqemu_logsys.cpp) is read as
    one string literal. With join, adjacent string literals become one (as "a" "b" does in C++)."""
    toks: list[Tok] = []
    i, n, line = 0, len(text), 1
    at_line_start = True
    while i < n:
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
            at_line_start = True
            continue
        if c in " \t\r\f\v":
            i += 1
            continue
        if c == "#" and at_line_start:
            # a preprocessor line, with its continuations
            while i < n and text[i] != "\n":
                if text[i] == "\\" and i + 1 < n and text[i + 1] == "\n":
                    line += 1
                    i += 2
                    continue
                i += 1
            continue
        at_line_start = False
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            toks.append(Tok("comment", text[i + 2:j], line, line))
            i = j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j
            body = text[i + 2:j]
            toks.append(Tok("comment", body, line, line + body.count("\n")))
            line += body.count("\n")
            i = j + 2
            continue
        m = _RAW.match(text, i)
        if m:
            delim = m.group(1)
            start = m.end()
            close = ")" + delim + '"'
            j = text.find(close, start)
            j = n if j < 0 else j
            body = text[start:j]
            toks.append(Tok("str", body, line, line + body.count("\n")))
            line += body.count("\n")
            i = j + len(close)
            continue
        m = _STR_PREFIX.match(text, i)
        if m:
            j = m.end()
            start_line = line
            while j < n and text[j] != '"':
                if text[j] == "\\" and j + 1 < n:
                    if text[j + 1] == "\n":
                        line += 1
                    j += 2
                    continue
                if text[j] == "\n":  # unterminated: stop at the line end
                    break
                j += 1
            toks.append(Tok("str", _unescape(text[m.end():j]), start_line, line))
            i = j + 1
            continue
        if c == "'":
            j = i + 1
            while j < n and text[j] != "'" and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            toks.append(Tok("num", text[i:j + 1], line, line))
            i = j + 1
            continue
        if _ID_START.match(c):
            m = _ID.match(text, i)
            word = m.group(0)
            i = m.end()
            if word == "SQL":
                # SQL(...) stringizes its argument (eqemu_logsys.cpp): read it as one literal
                k = i
                while k < n and text[k] in " \t":
                    k += 1
                if k < n and text[k] == "(":
                    depth, j = 0, k
                    while j < n:
                        if text[j] == "(":
                            depth += 1
                        elif text[j] == ")":
                            depth -= 1
                            if depth == 0:
                                break
                        j += 1
                    body = text[k + 1:j]
                    toks.append(Tok("str", " ".join(body.split()), line, line + body.count("\n")))
                    line += body.count("\n")
                    i = j + 1
                    continue
            toks.append(Tok("id", word, line, line))
            continue
        if c.isdigit() or (c == "." and i + 1 < n and text[i + 1].isdigit()):
            m = _NUM.match(text, i)
            toks.append(Tok("num", m.group(0), line, line))
            i = m.end()
            continue
        if text.startswith("::", i) or text.startswith("->", i):
            toks.append(Tok("punct", text[i:i + 2], line, line))
            i += 2
            continue
        toks.append(Tok("punct", c, line, line))
        i += 1
    return join_literals(toks) if join else toks


def join_literals(toks: list[Tok]) -> list[Tok]:
    """Adjacent string literals (comments between them ignored) become one literal."""
    out: list[Tok] = []
    pending_comments: list[Tok] = []
    for t in toks:
        if t.kind == "comment":
            pending_comments.append(t)
            continue
        if t.kind == "str" and out and out[-1].kind == "str":
            out[-1] = Tok("str", out[-1].text + t.text, out[-1].line, t.end_line)
            pending_comments.clear()  # a comment between two halves of one literal
            continue
        out.extend(pending_comments)
        pending_comments.clear()
        out.append(t)
    out.extend(pending_comments)
    return out


def code_tokens(toks: list[Tok]) -> list[Tok]:
    return [t for t in toks if t.kind != "comment"]


# ---------------------------------------------------------------------------------------------------------------------
# SQL text


def strip_sql_comments(sql: str) -> str:
    """Removes -- and # line comments and /* */ comments outside quotes (MariaDB's /*! */ is kept as text)."""
    out = []
    i, n = 0, len(sql)
    quote = ""
    while i < n:
        c = sql[i]
        if quote:
            out.append(c)
            if c == "\\" and quote != "`" and i + 1 < n:
                out.append(sql[i + 1])
                i += 2
                continue
            if c == quote:
                quote = ""
            i += 1
            continue
        if c in "'\"`":
            quote = c
            out.append(c)
            i += 1
            continue
        if sql.startswith("--", i) and (i + 2 >= n or sql[i + 2] in " \t\r\n"):
            j = sql.find("\n", i)
            i = n if j < 0 else j
            continue
        if c == "#":
            j = sql.find("\n", i)
            i = n if j < 0 else j
            continue
        if sql.startswith("/*", i) and not sql.startswith("/*!", i):
            j = sql.find("*/", i + 2)
            i = n if j < 0 else j + 2
            out.append(" ")
            continue
        out.append(c)
        i += 1
    return "".join(out)


def sql_comments(sql: str) -> str:
    """The text of the SQL's comments (for the data entry's rule-1 marker)."""
    parts = re.findall(r"--[^\n]*|#[^\n]*|/\*.*?\*/", sql, flags=re.S)
    return "\n".join(parts)


def sql_statements(sql: str) -> list[str]:
    """Statements, split on ; outside quotes and parentheses, comments removed, empty ones dropped."""
    text = strip_sql_comments(sql)
    out, cur = [], []
    quote = ""
    depth = 0
    i = 0
    while i < len(text):
        c = text[i]
        if quote:
            cur.append(c)
            if c == "\\" and quote != "`" and i + 1 < len(text):
                cur.append(text[i + 1])
                i += 2
                continue
            if c == quote:
                quote = ""
            i += 1
            continue
        if c in "'\"`":
            quote = c
        elif c == "(":
            depth += 1
        elif c == ")":
            depth = max(0, depth - 1)
        elif c == ";" and depth == 0:
            s = "".join(cur).strip()
            if s:
                out.append(s)
            cur = []
            i += 1
            continue
        cur.append(c)
        i += 1
    s = "".join(cur).strip()
    if s:
        out.append(s)
    return out


@dataclass
class W:
    """An SQL word: kind "id" (a bare or backticked name; upper holds it upper-cased), "str", "num", "punct"."""
    kind: str
    text: str
    quoted: bool = False

    @property
    def upper(self) -> str:
        return self.text.upper()

    def kw(self, *words: str) -> bool:
        return self.kind == "id" and not self.quoted and self.upper in words


_SQL_WORD = re.compile(r"[A-Za-z_$][A-Za-z0-9_$]*|[0-9]+(?:\.[0-9]+)?|\{[A-Za-z_]*\}")


def sql_tokens(stmt: str) -> list[W]:
    out: list[W] = []
    i, n = 0, len(stmt)
    while i < n:
        c = stmt[i]
        if c.isspace():
            i += 1
            continue
        if c == "`":
            j = stmt.find("`", i + 1)
            j = n if j < 0 else j
            out.append(W("id", stmt[i + 1:j], True))
            i = j + 1
            continue
        if c in "'\"":
            j = i + 1
            while j < n and stmt[j] != c:
                j += 2 if stmt[j] == "\\" else 1
            out.append(W("str", stmt[i + 1:j]))
            i = j + 1
            continue
        m = _SQL_WORD.match(stmt, i)
        if m:
            word = m.group(0)
            kind = "num" if word[0].isdigit() else ("id" if not word.startswith("{") else "param")
            out.append(W(kind, word))
            i = m.end()
            continue
        out.append(W("punct", c))
        i += 1
    return out


def split_top(words: list[W], sep: str = ",") -> list[list[W]]:
    """Splits on a punctuation word outside parentheses."""
    parts, cur, depth = [], [], 0
    for w in words:
        if w.kind == "punct" and w.text == "(":
            depth += 1
        elif w.kind == "punct" and w.text == ")":
            depth -= 1
        if depth == 0 and w.kind == "punct" and w.text == sep:
            parts.append(cur)
            cur = []
            continue
        cur.append(w)
    if cur:
        parts.append(cur)
    return parts


# ---------------------------------------------------------------------------------------------------------------------
# What a statement does


@dataclass
class Spec:
    """One ALTER TABLE specification."""
    kind: str  # add_column, add_index, add_unique, add_primary, add_foreign, add_other, modify, change, set_default,
    # drop_default, drop_column, drop_index, drop_other, rename_column, rename_table, rename_index, option,
    # table_option, other
    column: str = ""
    new_name: str = ""
    nullable: bool = True
    has_default: bool = False
    auto_increment: bool = False
    generated: bool = False
    inline_key: bool = False
    position: str = ""  # "AFTER x" or "FIRST"
    text: str = ""
    defn: list = field(default_factory=list)  # a column definition's words after the name (add_column, modify, change)


@dataclass
class Stmt:
    kind: str  # create_table, alter_table, create_index, drop_table, drop_index, rename_table, truncate, insert,
    # replace, update, delete, neutral, other
    table: str = ""
    tables: list[str] = field(default_factory=list)  # every table a DROP/RENAME names (rename: the old names)
    specs: list[Spec] = field(default_factory=list)
    columns: list[Spec] = field(default_factory=list)  # create_table: its column definitions
    unique: bool = False
    on_duplicate: bool = False
    ignore: bool = False
    if_not_exists: bool = False
    algorithm: str = ""
    lock: str = ""
    text: str = ""
    words: list[W] = field(default_factory=list)


def _name(words: list[W], i: int) -> tuple[str, int]:
    """A possibly dotted name at words[i]: the last part (the table), and the index after it."""
    if i >= len(words):
        return "", i
    name = words[i].text
    i += 1
    while i + 1 < len(words) and words[i].kind == "punct" and words[i].text == "." and words[i + 1].kind in ("id", "param"):
        name = words[i + 1].text
        i += 2
    return name, i


def _column_def(words: list[W], kind: str) -> Spec:
    s = Spec(kind, text=" ".join(w.text for w in words))
    if not words:
        return s
    s.column = words[0].text
    s.defn = list(words[1:])
    i = 1
    depth = 0
    while i < len(words):
        w = words[i]
        if w.kind == "punct" and w.text == "(":
            depth += 1
        elif w.kind == "punct" and w.text == ")":
            depth -= 1
        elif depth == 0 and w.kind == "id" and not w.quoted:
            u = w.upper
            if u == "NOT" and i + 1 < len(words) and words[i + 1].kw("NULL"):
                s.nullable = False
                i += 2
                continue
            if u == "DEFAULT":
                s.has_default = True
            elif u == "AUTO_INCREMENT":
                s.auto_increment = True
            elif u in ("AS", "GENERATED"):
                s.generated = True
            elif u in ("PRIMARY", "UNIQUE"):
                s.inline_key = True
                if u == "PRIMARY":
                    s.nullable = False
            elif u == "AFTER" and i + 1 < len(words):
                s.position = "AFTER " + words[i + 1].text
            elif u == "FIRST":
                s.position = "FIRST"
        i += 1
    return s


_KEY_WORDS = ("KEY", "INDEX", "PRIMARY", "UNIQUE", "FULLTEXT", "SPATIAL", "CONSTRAINT", "FOREIGN", "CHECK", "PERIOD")


def _alter_spec(words: list[W]) -> Spec:
    text = " ".join(w.text for w in words)
    if not words:
        return Spec("other", text=text)
    w0 = words[0]
    rest = words[1:]

    def skip_if(ws: list[W], *pattern: str) -> list[W]:
        if len(ws) >= len(pattern) and all(ws[k].kw(p) for k, p in enumerate(pattern)):
            return ws[len(pattern):]
        return ws

    if w0.kw("ALGORITHM", "LOCK"):
        return Spec("option", text=text)
    if w0.kw("ADD"):
        if rest and rest[0].kw("COLUMN"):
            rest = rest[1:]
            rest = skip_if(rest, "IF", "NOT", "EXISTS")
            if rest and rest[0].kind == "punct" and rest[0].text == "(":
                return Spec("add_other", text=text)  # ADD COLUMN (a, b): several at once
            return _column_def(rest, "add_column")
        if rest and rest[0].kw("PRIMARY"):
            return Spec("add_primary", text=text)
        if rest and rest[0].kw("UNIQUE"):
            return Spec("add_unique", text=text)
        if rest and rest[0].kw("FOREIGN"):
            return Spec("add_foreign", text=text)
        if rest and rest[0].kw("CONSTRAINT"):
            # CONSTRAINT [name] FOREIGN KEY / UNIQUE / CHECK / PRIMARY KEY
            if any(w.kw("UNIQUE", "PRIMARY") for w in rest):
                return Spec("add_unique", text=text)
            if any(w.kw("FOREIGN") for w in rest):
                return Spec("add_foreign", text=text)
            return Spec("add_other", text=text)
        if rest and rest[0].kw("KEY", "INDEX", "FULLTEXT", "SPATIAL"):
            return Spec("add_index", text=text)
        if rest and rest[0].kw("PARTITION", "CHECK", "PERIOD", "SYSTEM"):
            return Spec("add_other", text=text)
        rest = skip_if(rest, "IF", "NOT", "EXISTS")
        return _column_def(rest, "add_column")
    if w0.kw("MODIFY"):
        rest = skip_if(rest, "COLUMN")
        rest = skip_if(rest, "IF", "EXISTS")
        s = _column_def(rest, "modify")
        s.text = text
        return s
    if w0.kw("CHANGE"):
        rest = skip_if(rest, "COLUMN")
        rest = skip_if(rest, "IF", "EXISTS")
        old = rest[0].text if rest else ""
        s = _column_def(rest[1:], "change")
        s.new_name = s.column
        s.column = old
        s.text = text
        return s
    if w0.kw("ALTER"):
        rest = skip_if(rest, "COLUMN")
        col = rest[0].text if rest else ""
        tail = [w.upper for w in rest[1:] if w.kind == "id"]
        if tail[:2] == ["SET", "DEFAULT"]:
            return Spec("set_default", column=col, text=text)
        if tail[:2] == ["DROP", "DEFAULT"]:
            return Spec("drop_default", column=col, text=text)
        return Spec("other", column=col, text=text)
    if w0.kw("DROP"):
        if rest and rest[0].kw("COLUMN"):
            rest = skip_if(rest[1:], "IF", "EXISTS")
            return Spec("drop_column", column=rest[0].text if rest else "", text=text)
        if rest and rest[0].kw("INDEX", "KEY", "PRIMARY", "FOREIGN", "CONSTRAINT", "CHECK", "PARTITION"):
            return Spec("drop_index" if rest[0].kw("INDEX", "KEY") else "drop_other", text=text)
        rest = skip_if(rest, "IF", "EXISTS")
        return Spec("drop_column", column=rest[0].text if rest else "", text=text)
    if w0.kw("RENAME"):
        if rest and rest[0].kw("COLUMN"):
            return Spec("rename_column", column=rest[1].text if len(rest) > 1 else "",
                        new_name=rest[3].text if len(rest) > 3 else "", text=text)
        if rest and rest[0].kw("INDEX", "KEY"):
            return Spec("rename_index", text=text)
        return Spec("rename_table", text=text)
    if w0.kw("COMMENT", "AUTO_INCREMENT"):
        return Spec("option", text=text)
    if w0.kw("ENGINE", "CONVERT", "DEFAULT", "CHARACTER", "CHARSET", "COLLATE", "ROW_FORMAT", "FORCE", "ORDER",
             "PARTITION", "REMOVE", "KEY_BLOCK_SIZE", "STATS_PERSISTENT", "PAGE_COMPRESSED", "ENCRYPTED"):
        return Spec("table_option", text=text)
    return Spec("other", text=text)


def classify(stmt: str) -> Stmt:
    words = sql_tokens(stmt)
    s = Stmt("other", text=stmt, words=words)
    if not words:
        s.kind = "neutral"
        return s
    w0 = words[0]
    i = 1

    def at(k: int, *kw: str) -> bool:
        return k < len(words) and words[k].kw(*kw)

    if w0.kw("SET", "SELECT", "DO", "SHOW", "COMMIT", "BEGIN", "START", "ANALYZE", "OPTIMIZE"):
        s.kind = "neutral"
        return s
    if w0.kw("CREATE"):
        k = 1
        if at(k, "OR") and at(k + 1, "REPLACE"):
            k += 2
        if at(k, "TEMPORARY"):
            s.kind = "neutral"  # a session's own table
            return s
        if at(k, "TABLE"):
            s.kind = "create_table"
            k += 1
            if at(k, "IF") and at(k + 1, "NOT") and at(k + 2, "EXISTS"):
                s.if_not_exists = True
                k += 3
            s.table, k = _name(words, k)
            # the column definitions: the first parenthesis group
            if k < len(words) and words[k].kind == "punct" and words[k].text == "(":
                depth, j = 0, k
                while j < len(words):
                    if words[j].kind == "punct" and words[j].text == "(":
                        depth += 1
                    elif words[j].kind == "punct" and words[j].text == ")":
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                for part in split_top(words[k + 1:j]):
                    if part and not part[0].kw(*_KEY_WORDS):
                        s.columns.append(_column_def(part, "add_column"))
            return s
        unique = at(k, "UNIQUE")
        if at(k, "UNIQUE", "FULLTEXT", "SPATIAL"):
            k += 1
        if at(k, "INDEX"):
            s.kind = "create_index"
            s.unique = unique
            j = k + 1
            while j < len(words) and not words[j].kw("ON"):
                j += 1
            s.table, _ = _name(words, j + 1)
            _options(s, words)
            return s
        return s  # CREATE VIEW, PROCEDURE, TRIGGER, USER ...: other
    if w0.kw("ALTER") and at(1, "TABLE", "IGNORE", "ONLINE"):
        k = 1
        while at(k, "IGNORE", "ONLINE"):
            k += 1
        if not at(k, "TABLE"):
            return s
        k += 1
        if at(k, "IF") and at(k + 1, "EXISTS"):
            k += 2
        s.kind = "alter_table"
        s.table, k = _name(words, k)
        for part in split_top(words[k:]):
            if not part:
                continue
            # "ALGORITHM=INPLACE, LOCK=NONE" may also come after a specification without a comma
            spec_words = list(part)
            for j in range(len(spec_words)):
                if spec_words[j].kw("ALGORITHM", "LOCK") and j > 0 and j + 1 < len(spec_words) and \
                        spec_words[j + 1].kind == "punct" and spec_words[j + 1].text == "=":
                    s.specs.append(_alter_spec(spec_words[:j]))
                    spec_words = spec_words[j:]
                    break
            s.specs.append(_alter_spec(spec_words))
        _options(s, words)
        return s
    if w0.kw("DROP"):
        if at(1, "TABLE") or (at(1, "TEMPORARY") and at(2, "TABLE")):
            if at(1, "TEMPORARY"):
                s.kind = "neutral"
                return s
            s.kind = "drop_table"
            k = 2
            if at(k, "IF") and at(k + 1, "EXISTS"):
                k += 2
            for part in split_top(words[k:]):
                name, _ = _name(part, 0)
                if name:
                    s.tables.append(name)
            s.table = s.tables[0] if s.tables else ""
            return s
        if at(1, "INDEX"):
            s.kind = "drop_index"
            j = 2
            while j < len(words) and not words[j].kw("ON"):
                j += 1
            s.table, _ = _name(words, j + 1)
            return s
        return s
    if w0.kw("RENAME") and at(1, "TABLE"):
        s.kind = "rename_table"
        for part in split_top(words[2:]):
            name, _ = _name(part, 0)
            if name:
                s.tables.append(name)
        s.table = s.tables[0] if s.tables else ""
        return s
    if w0.kw("TRUNCATE"):
        s.kind = "truncate"
        s.table, _ = _name(words, 2 if at(1, "TABLE") else 1)
        return s
    if w0.kw("INSERT", "REPLACE"):
        s.kind = "insert" if w0.kw("INSERT") else "replace"
        k = 1
        while at(k, "LOW_PRIORITY", "DELAYED", "HIGH_PRIORITY", "IGNORE"):
            if at(k, "IGNORE"):
                s.ignore = True
            k += 1
        if at(k, "INTO"):
            k += 1
        s.table, _ = _name(words, k)
        for j in range(len(words) - 2):
            if words[j].kw("ON") and words[j + 1].kw("DUPLICATE") and words[j + 2].kw("KEY"):
                s.on_duplicate = True
        return s
    if w0.kw("UPDATE"):
        s.kind = "update"
        k = 1
        while at(k, "LOW_PRIORITY", "IGNORE"):
            k += 1
        s.table, _ = _name(words, k)
        return s
    if w0.kw("DELETE"):
        s.kind = "delete"
        j = 1
        while j < len(words) and not words[j].kw("FROM"):
            j += 1
        s.table, _ = _name(words, j + 1)
        return s
    return s


def _options(s: Stmt, words: list[W]) -> None:
    for j in range(len(words) - 2):
        if words[j].kw("ALGORITHM", "LOCK") and words[j + 1].kind == "punct" and words[j + 1].text == "=":
            v = words[j + 2].upper
            if words[j].upper == "ALGORITHM":
                s.algorithm = v
            else:
                s.lock = v


def where_words(words: list[W]) -> list[W]:
    """The words of a statement's top-level WHERE clause (up to ORDER BY / LIMIT / GROUP BY)."""
    depth = 0
    start = -1
    for j, w in enumerate(words):
        if w.kind == "punct" and w.text == "(":
            depth += 1
        elif w.kind == "punct" and w.text == ")":
            depth -= 1
        elif depth == 0 and w.kw("WHERE"):
            start = j + 1
            break
    if start < 0:
        return []
    out = []
    depth = 0
    for w in words[start:]:
        if w.kind == "punct" and w.text == "(":
            depth += 1
        elif w.kind == "punct" and w.text == ")":
            depth -= 1
        if depth == 0 and (w.kw("ORDER", "LIMIT", "GROUP", "HAVING") or (w.kind == "punct" and w.text == ";")):
            break
        out.append(w)
    return out


def set_columns(words: list[W]) -> list[str]:
    """The columns an UPDATE's SET assigns."""
    out = []
    j = 0
    while j < len(words) and not words[j].kw("SET"):
        j += 1
    j += 1
    depth = 0
    expect_column = True
    while j < len(words):
        w = words[j]
        if w.kind == "punct" and w.text == "(":
            depth += 1
        elif w.kind == "punct" and w.text == ")":
            depth -= 1
        elif depth == 0 and w.kw("WHERE", "ORDER", "LIMIT"):
            break
        elif depth == 0 and w.kind == "punct" and w.text == ",":
            expect_column = True
            j += 1
            continue
        if expect_column and w.kind == "id":
            # a.b = ...: the column is the last part before "="
            k = j
            name = w.text
            while k + 2 < len(words) and words[k + 1].kind == "punct" and words[k + 1].text == "." and \
                    words[k + 2].kind == "id":
                name = words[k + 2].text
                k += 2
            out.append(name.lower())
            expect_column = False
            j = k + 1
            continue
        j += 1
    return out


# ---------------------------------------------------------------------------------------------------------------------
# Column types: what a MODIFY or same-name CHANGE may do in an expand entry (docs/server/hot-patch-ops.md 5.1)


@dataclass
class ColType:
    base: str = ""            # upper case, synonyms folded (INTEGER -> INT, BOOL -> TINYINT, NUMERIC -> DECIMAL, ...)
    args: list = field(default_factory=list)  # the numbers or quoted values in its (...)
    unsigned: bool = False
    zerofill: bool = False
    charset: str = ""         # CHARACTER SET / CHARSET, lower case
    collate: str = ""         # COLLATE, lower case
    binary: bool = False      # the BINARY attribute of a character type


_SYNONYMS = {"INTEGER": "INT", "INT4": "INT", "INT1": "TINYINT", "INT2": "SMALLINT", "INT3": "MEDIUMINT",
             "MIDDLEINT": "MEDIUMINT", "INT8": "BIGINT", "BOOL": "TINYINT", "BOOLEAN": "TINYINT", "NUMERIC": "DECIMAL",
             "DEC": "DECIMAL", "FIXED": "DECIMAL", "REAL": "DOUBLE", "FLOAT8": "DOUBLE", "FLOAT4": "FLOAT",
             "CHARACTER": "CHAR", "NCHAR": "CHAR", "NVARCHAR": "VARCHAR", "LONG": "MEDIUMTEXT"}
_INT_BYTES = {"TINYINT": 1, "SMALLINT": 2, "MEDIUMINT": 3, "INT": 4, "BIGINT": 8}
_TEXT_RANK = {"TINYTEXT": 1, "TEXT": 2, "MEDIUMTEXT": 3, "LONGTEXT": 4}
_BLOB_RANK = {"TINYBLOB": 1, "BLOB": 2, "MEDIUMBLOB": 3, "LONGBLOB": 4}
_SIZED = ("CHAR", "VARCHAR", "BINARY", "VARBINARY")


def column_type(defn: list[W]) -> ColType:
    """The type of a column definition (the words after the column's name)."""
    t = ColType()
    if not defn:
        return t
    base = defn[0].upper
    i = 1
    if base in ("DOUBLE",) and i < len(defn) and defn[i].kw("PRECISION"):
        i += 1
    if base in ("CHARACTER", "CHAR", "NATIONAL") and i < len(defn) and defn[i].kw("VARYING", "VARCHAR", "CHAR"):
        base = "VARCHAR" if defn[i].upper in ("VARYING", "VARCHAR") else "CHAR"
        i += 1
        if i < len(defn) and defn[i].kw("VARYING"):
            base = "VARCHAR"
            i += 1
    t.base = _SYNONYMS.get(base, base)
    if base in ("BOOL", "BOOLEAN"):
        t.args = ["1"]
    if i < len(defn) and defn[i].kind == "punct" and defn[i].text == "(":
        i += 1
        while i < len(defn) and not (defn[i].kind == "punct" and defn[i].text == ")"):
            if defn[i].kind in ("num", "str"):
                t.args.append(defn[i].text)
            i += 1
        i += 1
    while i < len(defn):
        w = defn[i]
        if w.kw("UNSIGNED"):
            t.unsigned = True
        elif w.kw("ZEROFILL"):
            t.zerofill = True
            t.unsigned = True
        elif w.kw("BINARY") and t.base in ("CHAR", "VARCHAR", "TEXT", "TINYTEXT", "MEDIUMTEXT", "LONGTEXT"):
            t.binary = True
        elif w.kw("CHARACTER", "CHARSET"):
            j = i + 1
            if w.kw("CHARACTER") and j < len(defn) and defn[j].kw("SET"):
                j += 1
            if j < len(defn):
                t.charset = defn[j].text.lower()
            i = j + 1
            continue
        elif w.kw("COLLATE"):
            if i + 1 < len(defn):
                t.collate = defn[i + 1].text.lower()
            i += 2
            continue
        elif w.kind == "id" and not w.quoted and w.upper in ("NULL", "NOT", "DEFAULT", "AUTO_INCREMENT", "COMMENT",
                                                              "PRIMARY", "UNIQUE", "KEY", "ON", "AS", "GENERATED",
                                                              "AFTER", "FIRST", "INVISIBLE", "CHECK", "REFERENCES"):
            break
        i += 1
    return t


def _num(args: list, k: int, default: int) -> int:
    try:
        return int(args[k]) if len(args) > k else default
    except ValueError:
        return -1


def type_widens(old: ColType, new: ColType) -> str:
    """"" when every value of `old` is a value of `new` (the same type, or a wider one MariaDB converts without loss),
    else why not."""
    if (old.charset, old.collate, old.binary) != (new.charset, new.collate, new.binary):
        return "it changes the character set or collation"
    if old.zerofill != new.zerofill:
        return "it changes ZEROFILL"
    if old.base == new.base and old.args == new.args and old.unsigned == new.unsigned:
        return ""
    o, n = old.base, new.base
    if o in _INT_BYTES and n in _INT_BYTES:
        ob, nb = _INT_BYTES[o], _INT_BYTES[n]
        if old.unsigned == new.unsigned and nb >= ob:
            return ""
        if old.unsigned and not new.unsigned and nb > ob:
            return ""
        return f"{o}{' UNSIGNED' if old.unsigned else ''} to {n}{' UNSIGNED' if new.unsigned else ''} narrows"
    if o == n and o in _SIZED:
        ol, nl = _num(old.args, 0, 1), _num(new.args, 0, 1)
        if ol >= 0 and nl >= ol:
            return ""
        return f"{o}({ol}) to {n}({nl}) narrows"
    if o == "CHAR" and n == "VARCHAR" or o == "BINARY" and n == "VARBINARY":
        ol, nl = _num(old.args, 0, 1), _num(new.args, 0, 1)
        if ol >= 0 and nl >= ol:
            return ""
        return f"{o}({ol}) to {n}({nl}) narrows"
    for rank in (_TEXT_RANK, _BLOB_RANK):
        if o in rank and n in rank:
            return "" if rank[n] >= rank[o] else f"{o} to {n} narrows"
    if o == "DECIMAL" and n == "DECIMAL":
        op, os_ = _num(old.args, 0, 10), _num(old.args, 1, 0)
        np_, ns = _num(new.args, 0, 10), _num(new.args, 1, 0)
        if min(op, os_, np_, ns) >= 0 and ns >= os_ and np_ - ns >= op - os_ and \
                (old.unsigned == new.unsigned or old.unsigned):
            return ""
        return f"DECIMAL({op},{os_}) to DECIMAL({np_},{ns}) narrows"
    if o in ("FLOAT", "DOUBLE") and n in ("FLOAT", "DOUBLE") and not old.args and not new.args:
        if (o, n) != ("DOUBLE", "FLOAT") and (old.unsigned == new.unsigned or old.unsigned):
            return ""
        return f"{o} to {n} narrows"
    if o == n and o in ("ENUM", "SET"):
        if new.args[:len(old.args)] == old.args:
            return ""
        return f"{o} values are not the old ones with new ones added at the end"
    if o == n and o in ("DATETIME", "TIMESTAMP", "TIME"):
        if _num(new.args, 0, 0) >= _num(old.args, 0, 0) >= 0:
            return ""
        return f"{o} loses fractional seconds"
    return f"{o} to {n} is not a widening the linter knows"


def column_widens(old: Spec, new: Spec) -> str:
    """"" when `new` (a MODIFY or same-name CHANGE) only widens the column `old` defines: every value the old build
    writes is still accepted and kept, and an INSERT that leaves the column out still works. Else why not."""
    if old.nullable and not new.nullable:
        return f"{new.column or old.column} NULL to NOT NULL"
    if old.has_default and not new.has_default:
        return f"{new.column or old.column} loses its DEFAULT"
    if not new.nullable and not new.has_default and not new.auto_increment and not new.generated and \
            (old.has_default or old.auto_increment):
        return f"{new.column or old.column} NOT NULL without a DEFAULT"
    if new.generated != old.generated:
        return f"{new.column or old.column} becomes or stops being generated"
    if new.auto_increment and not old.auto_increment:
        return f"{new.column or old.column} becomes AUTO_INCREMENT"
    if new.inline_key:
        return f"{new.column or old.column} gains a UNIQUE or PRIMARY key"
    why = type_widens(column_type(old.defn), column_type(new.defn))
    return f"{new.column or old.column}: {why}" if why else ""
