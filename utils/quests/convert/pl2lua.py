#!/usr/bin/env python3
"""Perl quest -> Lua quest converter (docs/server/quests.md, "Converting Perl quests").

    pl2lua.py ROOT SCRIPT.pl [...]        write SCRIPT.lua next to each (ROOT is the quests folder)
    pl2lua.py --stdout ROOT SCRIPT.pl     print the Lua instead

The output is the quest format: helper functions, the file's state, then quest.<kind>({zone=..., file=...}, {say =
function(e) ... end, ...}). Perl's meaning is kept through hs_perl (zone/lua/hs_perl.lua): truth, string and number
coercion, regexes, 0-based arrays, hash keys as strings. quest:: calls become quest.<same name> (zone/lua_quest_api.cpp),
plugin:: calls plugin.<same name> (lua_modules/plugin.lua), $client->X() client:X(). What it cannot convert it marks
with "TODO(pl2lua)" and reports; utils/quests/runner/qtest.py checks the result against the Perl's recorded traces.
"""
import json
import os
import re
import sys

# ---------------------------------------------------------------------------------------------------------------------
# lexer


class Tok:
    __slots__ = ("kind", "value", "line", "extra")

    def __init__(self, kind, value, line, extra=None):
        self.kind, self.value, self.line, self.extra = kind, value, line, extra

    def __repr__(self):
        return f"{self.kind}:{self.value!r}@{self.line}"


class ConvertError(Exception):
    pass


OPERATORS = sorted([
    "<=>", "**=", "||=", "//=", "&&=", "...", "<<=", ">>=",
    "=>", "->", "++", "--", "**", "=~", "!~", "==", "!=", "<=", ">=", "&&", "||", "//", "..", "::",
    "+=", "-=", "*=", "/=", ".=", "%=", "x=", "|=", "&=", "^=", "<<", ">>",
    "+", "-", "*", "/", "%", "=", "<", ">", "!", "~", "\\", "?", ":", ".", ",", ";", "(", ")", "[", "]", "{", "}",
    "&", "|", "^",
], key=len, reverse=True)

WORD_OPS = {"eq", "ne", "lt", "gt", "le", "ge", "cmp", "and", "or", "not", "xor", "x"}
PAIRS = {"(": ")", "{": "}", "[": "]", "<": ">"}


class Lexer:
    def __init__(self, src):
        self.s = src.replace("\r\n", "\n").replace("\r", "\n")
        self.i = 0
        self.line = 1
        self.toks = []
        self.comments = {}      # line -> (text, own_line)
        self.pending_heredocs = []

    def error(self, msg):
        raise ConvertError(f"line {self.line}: {msg}")

    def expect_term(self):
        if not self.toks:
            return True
        t = self.toks[-1]
        if t.kind in ("num", "str", "var", "qw", "regex"):
            return False
        if t.kind == "word":
            # a method name (->Name) ends a term; any other word (a function or operator) wants one
            return not (len(self.toks) > 1 and self.toks[-2].kind == "op" and self.toks[-2].value == "->")
        if t.kind == "op":
            if t.value == "}" and t.line != self.line:
                return True  # a block ended on an earlier line: a statement starts
            return t.value not in (")", "]", "}", "++", "--")
        return True

    def read_delimited(self, open_ch):
        """Text up to the matching close delimiter (nesting for brackets); self.i is just past open_ch."""
        close = PAIRS.get(open_ch, open_ch)
        depth = 1
        out = []
        s = self.s
        while self.i < len(s):
            c = s[self.i]
            if c == "\\" and self.i + 1 < len(s):
                out.append(c + s[self.i + 1])
                if s[self.i + 1] == "\n":
                    self.line += 1
                self.i += 2
                continue
            if c == "\n":
                self.line += 1
            if open_ch != close and c == open_ch:
                depth += 1
            elif c == close:
                depth -= 1
                if depth == 0:
                    self.i += 1
                    return "".join(out)
            out.append(c)
            self.i += 1
        self.error("unterminated quote")

    def skip_space_in_quote(self):
        while self.i < len(self.s) and self.s[self.i] in " \t\n":
            if self.s[self.i] == "\n":
                self.line += 1
            self.i += 1

    def add(self, kind, value, extra=None):
        self.toks.append(Tok(kind, value, self.line, extra))

    def heredoc_body(self, term, indent):
        # the body starts on the line after the current one
        nl = self.s.find("\n", self.i)
        if nl < 0:
            self.error("heredoc without body")
        lines = []
        j = nl + 1
        while True:
            k = self.s.find("\n", j)
            line = self.s[j:] if k < 0 else self.s[j:k]
            if (line.strip() if indent else line) == term:
                end = len(self.s) if k < 0 else k + 1
                break
            lines.append(line)
            if k < 0:
                self.error(f"heredoc {term} not terminated")
            j = k + 1
        if indent:
            pad = min((len(l) - len(l.lstrip()) for l in lines if l.strip()), default=0)
            lines = [l[pad:] for l in lines]
        body = "\n".join(lines) + "\n"
        # remove the body from the source, keeping the line count right with empty lines
        removed = self.s[nl + 1:end]
        self.s = self.s[:nl + 1] + "\n" * removed.count("\n") + self.s[end:]
        return body

    def run(self):
        s = self.s
        at_line_start = True
        while True:
            s = self.s
            if self.i >= len(s):
                break
            c = s[self.i]
            if c == "\n":
                self.line += 1
                self.i += 1
                at_line_start = True
                continue
            if c in " \t\f":
                self.i += 1
                continue
            if at_line_start and c == "=" and re.match(r"=[a-zA-Z]", s[self.i:self.i + 2]):
                m = re.compile(r"^=cut\b.*$", re.M).search(s, self.i)
                end = m.end() if m else len(s)
                self.line += s.count("\n", self.i, end)
                self.i = end
                continue
            at_line_start = False
            if c == "#":
                end = s.find("\n", self.i)
                end = len(s) if end < 0 else end
                own = not self.toks or self.toks[-1].line != self.line
                self.comments[self.line] = (s[self.i + 1:end].rstrip(), own)
                self.i = end
                continue
            if s.startswith("__END__", self.i) or s.startswith("__DATA__", self.i):
                break
            # numbers
            m = re.compile(r"0[xX][0-9a-fA-F_]+|0[bB][01_]+|(\d[\d_]*)(\.(?!\.)[\d_]*)?([eE][-+]?\d+)?|\.\d[\d_]*([eE][-+]?\d+)?").match(s, self.i)
            if m and m.group(0) and (c.isdigit() or (c == "." and self.expect_term())):
                text = m.group(0).replace("_", "")
                if text.lower().startswith("0x"):
                    val = int(text, 16)
                elif text.lower().startswith("0b"):
                    val = int(text[2:], 2)
                elif re.fullmatch(r"0\d+", text):
                    val = int(text, 8)
                elif re.fullmatch(r"\d+", text):
                    val = int(text)
                else:
                    val = float(text)
                self.add("num", val)
                self.i = m.end()
                continue
            # variables
            if c in "$@%&" and self.i + 1 < len(s):
                n = s[self.i + 1]
                if c == "%" and not self.expect_term():
                    pass
                elif c == "&" and not (self.expect_term() and (n.isalpha() or n == "_" or n == "$" or n == "{")):
                    pass
                elif c == "$" and n == "#" and self.i + 2 < len(s) and (s[self.i + 2].isalpha() or s[self.i + 2] in "_{$"):
                    if s[self.i + 2] == "{" or s[self.i + 2] == "$":
                        self.i += 2
                        self.add("var", "", "$#")
                        continue
                    m = re.compile(r"[A-Za-z_]\w*(?:::\w+)*").match(s, self.i + 2)
                    self.add("var", m.group(0), "$#")
                    self.i = m.end()
                    continue
                else:
                    m = re.compile(r"(?:::)?[A-Za-z_]\w*(?:(?:::|')\w+)*").match(s, self.i + 1)
                    if c == "$" and n == "{" and re.match(r"\{\s*\w+\s*\}", s[self.i + 1:]):
                        m2 = re.compile(r"\{\s*(\w+)\s*\}").match(s, self.i + 1)
                        self.add("var", m2.group(1), c)
                        self.i = m2.end()
                        continue
                    if m:
                        name = m.group(0).lstrip(":").replace("main::", "")
                        self.add("var", name, c)
                        self.i = m.end()
                        continue
                    if c == "$" and (n.isdigit() or n in "_@!&0;,/\\"):
                        if n.isdigit():
                            m = re.compile(r"\d+").match(s, self.i + 1)
                            self.add("var", m.group(0), "$")
                            self.i = m.end()
                        else:
                            self.add("var", n, "$")
                            self.i += 2
                        continue
                    if c == "@" and n == "_":
                        self.add("var", "_", "@")
                        self.i += 2
                        continue
                    if n in "${":
                        # dereference: $$x, @$x, %$x, @{...}, %{...}, ${...}
                        self.add("deref", c)
                        self.i += 1
                        continue
            # quotes
            if c == "'":
                self.i += 1
                body = self.read_delimited("'")
                self.add("str", body.replace("\\\\", "\x00").replace("\\'", "'").replace("\x00", "\\"), False)
                continue
            if c == '"':
                self.i += 1
                self.add("str", self.read_delimited('"'), True)
                continue
            if c == "`":
                self.i += 1
                self.read_delimited("`")
                self.add("str", "", False)
                continue
            if c == "<" and s.startswith("<<", self.i) and self.expect_term():
                m = re.compile(r"<<(~?)(?:\"([^\"]*)\"|'([^']*)'|([A-Za-z_]\w*))").match(s, self.i)
                if m:
                    term = m.group(2) if m.group(2) is not None else (m.group(3) if m.group(3) is not None else m.group(4))
                    interp = m.group(3) is None
                    self.i = m.end()
                    body = self.heredoc_body(term, bool(m.group(1)))
                    self.add("str", body, interp)
                    continue
            # words (and quote-like operators)
            m = re.compile(r"[A-Za-z_]\w*(?:::\w+)*(?:::)?").match(s, self.i)
            if m:
                word = m.group(0)
                after = self.i + len(word)
                typo = re.compile(r"quest:(\w+)").match(s, self.i)
                if typo and word == "quest":
                    # quest:say(...) is a typo for quest::say (Perl took "quest:" as a label and failed at run time)
                    self.add("word", "quest::" + typo.group(1))
                    self.i = typo.end()
                    continue
                nxt = s[after:after + 1]
                # bareword hash keys and => left sides are never quote operators
                is_key = re.match(r"\s*=>", s[after:]) or (self.toks and self.toks[-1].value == "{" and re.match(r"\s*\}", s[after:]))
                if word in ("q", "qq", "qw", "m", "qr", "s", "tr", "y") and not is_key:
                    j = after
                    while j < len(s) and s[j] in " \t":
                        j += 1
                    d = s[j:j + 1]
                    if d and not d.isalnum() and d not in "_,;)=" and not d.isspace() and (d != "=" or word in "sy"):
                        if word in ("m", "qr", "s", "tr", "y") or d != "#" or j == after:
                            self.i = j + 1
                            body = self.read_delimited(d)
                            if word == "q":
                                self.add("str", body.replace("\\\\", "\\"), False)
                            elif word == "qq":
                                self.add("str", body, True)
                            elif word == "qw":
                                self.add("qw", body.split())
                            elif word in ("m", "qr"):
                                flags = re.compile(r"[a-z]*").match(s, self.i).group(0)
                                self.i += len(flags)
                                self.add("regex", body, {"kind": word, "flags": flags})
                            else:
                                if d in PAIRS:
                                    self.skip_space_in_quote()
                                    d2 = s[self.i]
                                    self.i += 1
                                    repl = self.read_delimited(d2)
                                else:
                                    repl = self.read_delimited(d)
                                flags = re.compile(r"[a-z]*").match(s, self.i).group(0)
                                self.i += len(flags)
                                self.add("regex", body, {"kind": "s" if word == "s" else "tr", "flags": flags, "repl": repl})
                            continue
                self.add("word", word.rstrip(":") if word.endswith("::") and word != "::" else word)
                self.i = after
                continue
            # a regex where a term is expected
            if c == "/" and self.expect_term():
                self.i += 1
                body = self.read_delimited("/")
                flags = re.compile(r"[a-z]*").match(s, self.i).group(0)
                self.i += len(flags)
                self.add("regex", body, {"kind": "m", "flags": flags})
                continue
            if c == "?" and self.expect_term() and False:
                pass
            for op in OPERATORS:
                if s.startswith(op, self.i):
                    self.add("op", op)
                    self.i += len(op)
                    break
            else:
                self.error(f"unexpected character {c!r}")
        self.add("eof", None)
        return self.toks


# ---------------------------------------------------------------------------------------------------------------------
# parser: AST nodes are tuples (kind, ...)

NAMED_UNARY = {"defined", "ref", "scalar", "lc", "uc", "lcfirst", "ucfirst", "length", "int", "abs", "chr", "ord", "hex",
               "oct", "rand", "srand", "exists", "delete", "undef", "shift", "pop", "keys", "values", "each", "sqrt",
               "log", "exp", "sin", "cos", "chomp", "chop", "quotemeta", "localtime", "gmtime", "time", "wantarray",
               "caller", "lock", "exit", "chdir", "rmdir", "readline", "close", "sleep", "uc", "fc"}
LIST_OPS = {"push", "unshift", "splice", "join", "split", "sprintf", "print", "printf", "die", "warn", "sort", "reverse",
            "map", "grep", "index", "rindex", "substr", "pack", "unpack", "atan2", "open", "binmode", "sprintf", "return",
            "bless", "kill", "system", "exec", "select"}
NO_ARG = {"time", "wantarray", "__PACKAGE__", "__LINE__", "__FILE__"}


class Parser:
    def __init__(self, toks):
        self.toks = toks
        self.p = 0
        self.hoisted = []
        self.depth = 0

    def peek(self, k=0):
        return self.toks[min(self.p + k, len(self.toks) - 1)]

    def next(self):
        t = self.toks[self.p]
        self.p += 1
        return t

    def at(self, kind, value=None, k=0):
        t = self.peek(k)
        return t.kind == kind and (value is None or t.value == value)

    def at_op(self, *values):
        t = self.peek()
        return t.kind == "op" and t.value in values

    def at_word(self, *values):
        t = self.peek()
        return t.kind == "word" and t.value in values

    def expect(self, kind, value=None):
        t = self.next()
        if t.kind != kind or (value is not None and t.value != value):
            raise ConvertError(f"line {t.line}: expected {value or kind}, got {t.value!r}")
        return t

    # statements -------------------------------------------------------------------------------------------------
    def program(self):
        out = []
        while not self.at("eof"):
            st = self.statement()
            if st is not None:
                out.append(st)
        # a named sub inside a block is still a global sub in Perl
        return out + self.hoisted

    def block(self):
        self.expect("op", "{")
        self.depth += 1
        try:
            return self.block_rest()
        finally:
            self.depth -= 1

    def block_rest(self):
        out = []
        while not self.at_op("}"):
            if self.at("eof"):
                raise ConvertError("unterminated block")
            st = self.statement()
            if st is not None:
                out.append(st)
        self.expect("op", "}")
        return out

    def end_statement(self):
        if self.at_op(";"):
            self.next()
        elif not self.at_op("}") and not self.at("eof"):
            t = self.peek()
            raise ConvertError(f"line {t.line}: expected ';', got {t.value!r}")

    def statement(self):
        t = self.peek()
        line = t.line
        if t.kind == "op" and t.value == ";":
            self.next()
            return None
        if t.kind == "op" and t.value == "{":
            return ("block", line, self.block())
        if t.kind == "word":
            w = t.value
            # labels
            if self.at("op", ":", 1) and not self.at("op", "::", 1) and w.isupper() and w not in ("EVENT",):
                self.next()
                self.next()
                return self.statement()
            if w == "sub" and self.peek(1).kind == "word":
                self.next()
                name = self.next().value
                if self.at_op("("):  # a prototype
                    while not self.at_op(")"):
                        self.next()
                    self.next()
                body = self.block()
                if self.depth > 0:
                    self.hoisted.append(("sub", line, name, body))
                    return None
                return ("sub", line, name, body)
            if w in ("if", "unless"):
                self.next()
                self.expect("op", "(")
                cond = self.expr()
                self.expect("op", ")")
                if w == "unless":
                    cond = ("not", cond)
                branches = [(cond, self.block())]
                other = None
                while self.at_word("elsif"):
                    self.next()
                    self.expect("op", "(")
                    c = self.expr()
                    self.expect("op", ")")
                    branches.append((c, self.block()))
                if self.at_word("else"):
                    self.next()
                    other = self.block()
                return ("if", line, branches, other)
            if w in ("while", "until"):
                self.next()
                self.expect("op", "(")
                cond = self.expr() if not self.at_op(")") else ("num", 1)
                self.expect("op", ")")
                if w == "until":
                    cond = ("not", cond)
                return ("while", line, cond, self.block())
            if w in ("for", "foreach"):
                self.next()
                var = None
                if self.at_word("my", "our", "local"):
                    self.next()
                if self.at("var"):
                    v = self.next()
                    var = v.value
                self.expect("op", "(")
                if var is None:
                    # C-style?
                    depth, k, semis = 0, 0, 0
                    while True:
                        tk = self.peek(k)
                        if tk.kind == "eof":
                            break
                        if tk.kind == "op" and tk.value in "([{":
                            depth += 1
                        elif tk.kind == "op" and tk.value in ")]}":
                            if depth == 0:
                                break
                            depth -= 1
                        elif tk.kind == "op" and tk.value == ";" and depth == 0:
                            semis += 1
                        k += 1
                    if semis == 2:
                        init = None if self.at_op(";") else self.expr()
                        self.expect("op", ";")
                        cond = None if self.at_op(";") else self.expr()
                        self.expect("op", ";")
                        step = None if self.at_op(")") else self.expr()
                        self.expect("op", ")")
                        return ("cfor", line, init, cond, step, self.block())
                lst = self.expr() if not self.at_op(")") else ("list", [])
                self.expect("op", ")")
                return ("foreach", line, var or "_", lst, self.block())
            if w == "do" and self.at("op", "{", 1):
                self.next()
                body = self.block()
                if self.at_word("while", "until"):
                    kw = self.next().value
                    cond = self.expr()
                    self.end_statement()
                    if kw == "until":
                        cond = ("not", cond)
                    return ("dowhile", line, body, cond)
                self.end_statement()
                return ("block", line, body)
            if w in ("use", "no", "package", "require", "BEGIN", "END"):
                self.next()
                if w in ("BEGIN", "END") and self.at_op("{"):
                    self.block()
                    return None
                while not self.at_op(";") and not self.at("eof"):
                    self.next()
                self.end_statement()
                return None
        # expression statement with optional modifier
        e = self.expr()
        if self.at_word("if", "unless", "while", "until", "for", "foreach"):
            kw = self.next().value
            cond = self.expr()
            self.end_statement()
            if kw == "if":
                return ("if", line, [(cond, [("expr", line, e)])], None)
            if kw == "unless":
                return ("if", line, [(("not", cond), [("expr", line, e)])], None)
            if kw == "while":
                return ("while", line, cond, [("expr", line, e)])
            if kw == "until":
                return ("while", line, ("not", cond), [("expr", line, e)])
            return ("foreach", line, "_", cond, [("expr", line, e)])
        self.end_statement()
        return ("expr", line, e)

    # expressions --------------------------------------------------------------------------------------------------
    def expr(self):
        return self.low_or()

    def low_or(self):
        a = self.low_and()
        while self.at_word("or", "xor"):
            op = self.next().value
            b = self.low_and()
            a = ("or" if op == "or" else "xor", a, b)
        return a

    def low_and(self):
        a = self.low_not()
        while self.at_word("and"):
            self.next()
            a = ("and", a, self.low_not())
        return a

    def low_not(self):
        if self.at_word("not"):
            self.next()
            return ("not", self.low_not())
        return self.comma()

    def comma(self):
        items = [self.assign()]
        trailing = False
        while self.at_op(",", "=>"):
            self.next()
            if self.at_op(")", "]", "}", ";") or self.at("eof") or self.at_word("or", "and", "if", "unless", "for", "foreach", "while"):
                trailing = True
                break
            items.append(self.assign())
        if len(items) == 1 and not trailing:
            return items[0]
        return ("list", items)

    ASSIGN_OPS = {"=", "+=", "-=", "*=", "/=", ".=", "%=", "x=", "**=", "||=", "&&=", "//=", "|=", "&=", "^=", "<<=", ">>="}

    def assign(self):
        a = self.ternary()
        if self.peek().kind == "op" and self.peek().value in self.ASSIGN_OPS:
            op = self.next().value
            b = self.assign()
            return ("assign", op, a, b)
        return a

    def ternary(self):
        c = self.range_()
        if self.at_op("?"):
            self.next()
            a = self.assign()
            self.expect("op", ":")
            b = self.assign()
            return ("cond", c, a, b)
        return c

    def range_(self):
        a = self.oror()
        if self.at_op("..", "..."):
            self.next()
            return ("range", a, self.oror())
        return a

    def oror(self):
        a = self.andand()
        while self.at_op("||", "//"):
            op = self.next().value
            a = ("||" if op == "||" else "//", a, self.andand())
        return a

    def andand(self):
        a = self.bitor()
        while self.at_op("&&"):
            self.next()
            a = ("&&", a, self.bitor())
        return a

    def bitor(self):
        a = self.bitand()
        while self.at_op("|", "^"):
            op = self.next().value
            a = ("bin", op, a, self.bitand())
        return a

    def bitand(self):
        a = self.equality()
        while self.at_op("&"):
            self.next()
            a = ("bin", "&", a, self.equality())
        return a

    def equality(self):
        a = self.relational()
        while self.at_op("==", "!=", "<=>") or self.at_word("eq", "ne", "cmp"):
            op = self.next().value
            a = ("cmp", op, a, self.relational())
        return a

    def relational(self):
        a = self.uniop()
        while self.at_op("<", ">", "<=", ">=") or self.at_word("lt", "gt", "le", "ge"):
            op = self.next().value
            a = ("cmp", op, a, self.uniop())
        return a

    def uniop(self):
        return self.shift_()

    def shift_(self):
        a = self.additive()
        while self.at_op("<<", ">>"):
            op = self.next().value
            a = ("bin", op, a, self.additive())
        return a

    def additive(self):
        a = self.multiplicative()
        while self.at_op("+", "-", "."):
            op = self.next().value
            a = ("bin", op, a, self.multiplicative())
        return a

    def multiplicative(self):
        a = self.binding()
        while self.at_op("*", "/", "%") or self.at_word("x"):
            op = self.next().value
            a = ("bin", op, a, self.binding())
        return a

    def binding(self):
        a = self.unary()
        while self.at_op("=~", "!~"):
            op = self.next().value
            t = self.peek()
            if t.kind == "regex":
                self.next()
                kind = t.extra["kind"]
                if kind in ("m", "qr"):
                    a = ("match", a, t.value, t.extra["flags"], op == "!~")
                elif kind == "s":
                    a = ("subst", a, t.value, t.extra["repl"], t.extra["flags"])
                else:
                    a = ("trans", a, t.value, t.extra["repl"], t.extra["flags"])
            else:
                rx = self.unary()
                a = ("match_dyn", a, rx, op == "!~")
        return a

    def unary(self):
        if self.at_op("!"):
            self.next()
            return ("not", self.unary())
        if self.at_op("-"):
            self.next()
            if self.at("word") and not self.at("op", "(", 1) and self.peek().value not in NAMED_UNARY:
                return ("str", "-" + self.next().value, False)
            return ("neg", self.unary())
        if self.at_op("+"):
            self.next()
            return self.unary()
        if self.at_op("\\"):
            self.next()
            return ("ref", self.unary())
        if self.at_op("~"):
            self.next()
            return ("bnot", self.unary())
        if self.at_op("++", "--"):
            op = self.next().value
            return ("preinc", op, self.unary())
        return self.power()

    def power(self):
        a = self.incdec()
        if self.at_op("**"):
            self.next()
            return ("bin", "**", a, self.unary())
        return a

    def incdec(self):
        a = self.postfix(self.primary())
        if self.at_op("++", "--"):
            op = self.next().value
            return ("postinc", op, a)
        return a

    def call_args(self):
        """Arguments after a function name: (list) or a bare list up to a low-precedence boundary."""
        if self.at_op("("):
            self.next()
            if self.at_op(")"):
                self.next()
                return [], True
            e = self.expr()
            self.expect("op", ")")
            return (e[1] if e[0] == "list" else [e]), True
        if self.at_op(";", ")", "}", "]", ":", "?", ",", "=>", "=", "==", "!=", "<", ">", "<=", ">=", "&&", "||", ".") or \
                self.at("eof") or self.at_word("or", "and", "if", "unless", "for", "foreach", "while", "until", "eq", "ne", "x"):
            return [], False
        items = [self.assign()]
        while self.at_op(",", "=>"):
            self.next()
            if self.at_op(")", ";", "}") or self.at_word("or", "and", "if", "unless"):
                break
            items.append(self.assign())
        return items, False

    def unary_arg(self):
        if self.at_op("("):
            self.next()
            if self.at_op(")"):
                self.next()
                return None
            e = self.expr()
            self.expect("op", ")")
            return e
        if self.at_op(";", ")", "}", "]", ",", "=>", "?", ":", "==", "!=", "<", ">", "<=", ">=", "=", "&&", "||", "+", "*", "/", ".") or \
                self.at("eof") or self.at_word("or", "and", "if", "unless", "eq", "ne", "lt", "gt", "le", "ge", "x", "for", "foreach"):
            return None
        return self.binding() if self.peek().kind != "op" or self.peek().value not in ("-",) else self.unary()

    def primary(self):
        t = self.next()
        k = t.kind
        if k == "num":
            return ("num", t.value)
        if k == "str":
            return ("str", t.value, t.extra)
        if k == "qw":
            return ("list", [("str", w, False) for w in t.value])
        if k == "regex":
            kind = t.extra["kind"]
            if kind == "qr":
                return ("qr", t.value, t.extra["flags"])
            if kind == "m":
                return ("match", ("var", "$", "_"), t.value, t.extra["flags"], False)
            if kind == "s":
                return ("subst", ("var", "$", "_"), t.value, t.extra["repl"], t.extra["flags"])
            return ("trans", ("var", "$", "_"), t.value, t.extra["repl"], t.extra["flags"])
        if k == "var":
            sigil = t.extra
            if sigil == "$#":
                if t.value == "":
                    inner = self.deref_target()
                    return ("lastidx", inner)
                return ("lastidx", ("var", "@", t.value))
            if sigil == "&":
                args, _ = self.call_args() if self.at_op("(") else ([("var", "@", "_")], False)
                return ("call", t.value, args)
            if sigil == "$" and self.at_op("["):
                return ("elem", ("var", "@", t.value), self.subscript("["))
            if sigil == "$" and self.at_op("{"):
                return ("helem", ("var", "%", t.value), self.subscript("{"))
            if sigil == "@" and self.at_op("["):
                idx = self.subscript("[")
                return ("slice", ("var", "@", t.value), idx)
            if sigil == "@" and self.at_op("{"):
                idx = self.subscript("{")
                return ("hslice", ("var", "%", t.value), idx)
            return ("var", sigil, t.value)
        if k == "deref":
            inner = self.deref_target()
            sig = t.value
            if sig == "$" and self.at_op("["):
                return ("elem", inner, self.subscript("["))
            if sig == "$" and self.at_op("{"):
                return ("helem", inner, self.subscript("{"))
            if sig == "@" and self.at_op("["):
                return ("slice", ("deref", "@", inner), self.subscript("["))
            return ("deref", sig, inner)
        if k == "op":
            v = t.value
            if v == "(":
                if self.at_op(")"):
                    self.next()
                    e = ("list", [])
                else:
                    e = self.expr()
                    self.expect("op", ")")
                    if e[0] != "list":
                        e = ("paren", e)
                if self.at_op("["):
                    return ("lslice", e, self.subscript("["))
                return e
            if v == "[":
                if self.at_op("]"):
                    self.next()
                    return ("anonarray", [])
                e = self.expr()
                self.expect("op", "]")
                return ("anonarray", e[1] if e[0] == "list" else [e])
            if v == "{":
                if self.at_op("}"):
                    self.next()
                    return ("anonhash", [])
                e = self.expr()
                self.expect("op", "}")
                return ("anonhash", e[1] if e[0] == "list" else [e])
            if v == "<":
                # <FH> / <STDIN>
                while not self.at_op(">"):
                    self.next()
                self.next()
                return ("str", "", False)
            raise ConvertError(f"line {t.line}: unexpected {v!r}")
        if k == "word":
            w = t.value
            if self.at_op("=>"):
                return ("str", w, False)
            if w in ("my", "our", "local"):
                if self.at_op("("):
                    self.next()
                    vs = []
                    while not self.at_op(")"):
                        v = self.next()
                        if v.kind == "var":
                            vs.append((v.extra, v.value))
                        elif v.kind == "word" and v.value == "undef":
                            vs.append(("$", None))
                    self.expect("op", ")")
                    return ("my", w, vs, True)
                v = self.expect("var")
                return ("my", w, [(v.extra, v.value)], False)
            if w == "sub" and self.at_op("{"):
                return ("anonsub", self.block())
            if w == "do" and self.at_op("{"):
                return ("doblock", self.block())
            if w in ("__PACKAGE__",):
                return ("str", "main", False)
            if w in ("qw",):
                return ("list", [])
            if w == "undef":
                if self.at_op("(") or self.at("var"):
                    a = self.unary_arg()
                    if a is not None:
                        return ("undef", a)
                return ("undef", None)
            if w in ("sort", "map", "grep") :
                return self.block_list_op(w)
            if w in NAMED_UNARY:
                a = self.unary_arg() if w not in NO_ARG else (self.unary_arg() if self.at_op("(") else None)
                return ("call", w, [] if a is None else [a])
            if w == "return":
                # not a function: "return (a) ? b : c" returns the whole expression
                if self.at_op(";", "}") or self.at("eof") or self.at_word("if", "unless"):
                    return ("call", "return", [])
                e = self.expr()
                return ("call", "return", e[1] if e[0] == "list" else [e])
            if w in ("print", "printf", "die", "warn", "exit"):
                args, _ = self.call_args()
                return ("call", w, args)
            if w == "return":
                args, _ = self.call_args()
                return ("call", "return", args)
            if self.at_op("->") and w[0].isupper():
                return ("class", w)
            if "::" in w or w in LIST_OPS or self.at_op("("):
                args, parens = self.call_args()
                return ("call", w, args)
            # a bareword: a call of a sub of this file, else a string
            return ("bareword", w)
        raise ConvertError(f"line {t.line}: unexpected {t.value!r}")

    def block_list_op(self, w):
        paren = False
        if self.at_op("("):
            self.next()
            paren = True
        block = None
        if self.at_op("{"):
            # a block, unless it is an anonymous hash; quests only use blocks here
            save = self.p
            try:
                block = self.block()
            except ConvertError:
                self.p = save
                block = None
            if self.at_op(","):
                self.next()
        elif w == "sort" and (self.at("var") and self.peek().extra == "$"):
            pass
        rest = self.expr() if not self.at_op(")", ";") else ("list", [])
        if paren:
            self.expect("op", ")")
        return (w, block, rest)

    def deref_target(self):
        if self.at_op("{"):
            self.next()
            e = self.expr()
            self.expect("op", "}")
            return e
        if self.at("var"):
            v = self.next()
            return ("var", "$", v.value)
        if self.at("deref"):
            self.next()
            return ("deref", "$", self.deref_target())
        raise ConvertError(f"line {self.peek().line}: bad dereference")

    def subscript(self, open_ch):
        close = "]" if open_ch == "[" else "}"
        self.expect("op", open_ch)
        if open_ch == "{" and self.at("word") and self.at("op", "}", 1):
            w = self.next().value
            self.next()
            return ("str", w, False)
        if open_ch == "{" and self.at_op("-") and self.at("word", None, 1) and self.at("op", "}", 2):
            self.next()
            w = self.next().value
            self.next()
            return ("str", "-" + w, False)
        e = self.expr()
        self.expect("op", close)
        return e

    def postfix(self, e):
        while True:
            if self.at_op("->"):
                self.next()
                if self.at_op("["):
                    e = ("elem", e, self.subscript("["))
                elif self.at_op("{"):
                    e = ("helem", e, self.subscript("{"))
                elif self.at_op("("):
                    args, _ = self.call_args()
                    e = ("callref", e, args)
                elif self.at("word"):
                    name = self.next().value
                    args, _ = self.call_args() if self.at_op("(") else ([], False)
                    e = ("method", e, name, args)
                elif self.at("var"):
                    v = self.next()
                    args, _ = self.call_args() if self.at_op("(") else ([], False)
                    e = ("dynmethod", e, ("var", v.extra, v.value), args)
                else:
                    raise ConvertError(f"line {self.peek().line}: bad ->")
            elif self.at_op("[") and e[0] in ("elem", "helem"):
                e = ("elem", e, self.subscript("["))
            elif self.at_op("{") and e[0] in ("elem", "helem"):
                e = ("helem", e, self.subscript("{"))
            else:
                return e


# ---------------------------------------------------------------------------------------------------------------------
# emitter

LUA_RESERVED = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local", "nil",
    "not", "or", "repeat", "return", "then", "true", "until", "while", "global",
    "e", "P", "quest", "eq", "plugin", "table", "string", "math", "os", "io", "type", "print", "pairs", "ipairs",
    "select", "next", "error", "tostring", "tonumber", "require", "unpack", "bit", "perlre", "_G", "_ENV",
    "setmetatable", "getmetatable", "rawget", "rawset", "rawequal", "rawlen", "pcall", "xpcall", "Spell", "Class",
    "Skill", "MT", "Zone", "Faction", "Slot", "Material", "Language", "BT", "Filter", "Event", "Appearance",
    "SpecialAbility", "Client", "NPC", "Mob", "Entity", "EntityList", "Database", "utf8", "coroutine", "debug", "load",
    "assert", "collectgarbage", "args", "it", "self", "dofile", "loadstring", "ItemInst", "Item", "Group", "Raid",
    "Corpse", "Door", "Object", "Spawn", "Inventory", "Expedition", "Packet", "Opcode", "Encounter", "HateEntry",
}

# methods that return a list in Perl (an entity list object or a table in Lua)
LIST_METHODS = set("""GetAccountFlags GetAugmentIDs GetAugmentIDsBySlotID GetBotList GetBotListByCharacterID
GetBotListByClientName GetBuffs GetBuffSpellIDs GetClientList GetCloseMobList GetCorpseList GetDoorsList
GetEntityVariables GetHateList GetHateListBots GetHateListByDistance GetHateListClients GetHateListNPCs
GetInventorySlots GetKeyRing GetLearnableDisciplines GetLearnedDisciplines GetLootList GetMemmedSpells GetMobList
GetNPCList GetNPCsByExcludedIDs GetNPCsByIDs GetObjectList GetPausedTimers GetPEQZoneFlags GetRaidOrGroupOrSelf
GetScribeableSpells GetScribedSpells GetSpawnList GetTimers GetVariables GetZoneFlags""".split())
QUEST_LIST_FUNCTIONS = set("""GetBotIDsByCharacterID GetInstanceIDs GetInstanceIDsByCharID get_paused_timers
GetRecipeComponentItemIDs GetRecipeContainerItemIDs GetRecipeFailItemIDs GetRecipeSalvageItemIDs
GetRecipeSuccessItemIDs get_timers""".split())

LUA_KEYWORDS = {"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local",
                "nil", "not", "or", "repeat", "return", "then", "true", "until", "while", "global"}

# Perl method names whose Lua binding has another name
METHOD_RENAMES = {"GetMobByID": "GetMobID", "MarkCompassLoc": "MarkSingleCompassLoc"}
# Perl's HateEntry getters are fields in Lua
HATE_ENTRY_FIELDS = {"GetEnt": "ent", "GetHate": "hate", "GetDamage": "damage", "GetFrenzy": "frenzy"}
# Perl's SendIllusion(race, gender, texture, ...) is SendIllusionPacket({...}) in Lua
ILLUSION_FIELDS = ["race", "gender", "texture", "helmtexture", "luclinface", "hairstyle", "haircolor", "beard",
                   "beardcolor", "drakkin_heritage", "drakkin_tattoo", "drakkin_details", "size", "target"]

# plugin subs written by hand in lua_modules/plugin.lua (they reach into Perl's symbol tables)
PLUGIN_BY_HAND = {"val", "var", "setval", "IP"}

# Perl's event names -> the quest format's handler names (zone/embparser.cpp and zone/lua_parser.cpp, by event id)
EVENTS = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "events.json")))

# Perl's exported variables (zone/embparser.cpp) -> Lua, by script kind. "c" is the client, "n" the NPC.
COMMON_VARS = {
    "zonesn": ("eq.get_zone_short_name()", "str"), "zoneln": ("eq.get_zone_long_name()", "str"),
    "zoneid": ("eq.get_zone_id()", "num"), "instanceid": ("eq.get_zone_instance_id()", "num"),
    "instanceversion": ("eq.get_zone_instance_version()", "num"),
    "zonehour": ("eq.get_zone_time().zone_hour", "num"), "zonemin": ("eq.get_zone_time().zone_minute", "num"),
    "zonetime": ("eq.get_zone_time().zone_time", "num"),
    "entity_list": ("eq.get_entity_list()", "obj"),
}
MOB_VARS = {  # about the mob that triggered the event ("other" for NPC scripts, the client itself for player scripts)
    "name": ("{c}:GetName()", "str"), "race": ("{c}:GetRaceName()", "str"), "class": ("{c}:GetClassName()", "str"),
    "ulevel": ("{c}:GetLevel()", "num"), "userid": ("{c}:GetID()", "num"), "status": ("{c}:Admin()", "num"),
    "uguild_id": ("{c}:GuildID()", "num"), "uguildrank": ("{c}:GuildRank()", "num"),
    "charid": ("{c}:CharacterID()", "num"), "client": ("{c}", "obj"),
}
NPC_VARS = {
    "mname": ("{n}:GetName()", "str"), "mobid": ("{n}:GetID()", "num"), "mlevel": ("{n}:GetLevel()", "num"),
    "hpratio": ("{n}:GetHPRatio()", "num"), "x": ("{n}:GetX()", "num"), "y": ("{n}:GetY()", "num"),
    "z": ("{n}:GetZ()", "num"), "h": ("{n}:GetHeading()", "num"), "npc": ("{n}", "obj"),
    "faction": ("quest.faction_level()", "any"),
}
EVENT_VARS = {
    "text": ("{e}.message", "str"), "langid": ("{e}.language", "num"), "data": ("{e}.data", "any"),
    "signal": ("{e}.signal", "num"), "timer": ("{e}.timer", "str"), "wp": ("{e}.wp", "num"),
    "hpevent": ("{e}.hp_event", "num"), "inchpevent": ("{e}.inc_hp_event", "num"),
    "combat_state": ("({e}.joined and 1 or 0)", "num"),
    "copper": ("P.money({e}, \"copper\")", "num"), "silver": ("P.money({e}, \"silver\")", "num"),
    "gold": ("P.money({e}, \"gold\")", "num"), "platinum": ("P.money({e}, \"platinum\")", "num"),
    "doorid": ("{e}.door:GetDoorID()", "num"), "itemid": ("{e}.item:GetID()", "num"),
    "itemname": ("{e}.item:GetName()", "str"), "spell_id": ("{e}.spell:GetID()", "num"),
    "task_id": ("{e}.task_id", "num"), "activity_id": ("{e}.activity_id", "num"),
    "popupid": ("{e}.popup_id", "num"), "killer_id": ("{e}.killer_id", "num"),
    "killer_damage": ("{e}.damage", "num"), "killer_spell": ("{e}.spell:GetID()", "num"),
    "killer_skill": ("{e}.skill_id", "num"), "target_zone_id": ("{e}.zone_id", "num"),
    "objectid": ("{e}.object:GetID()", "num"), "slotid": ("{e}.slot_id", "num"),
    "recipe_id": ("{e}.recipe_id", "num"), "recipe_name": ("{e}.recipe_name", "str"),
    "picked_up_id": ("{e}.item:GetID()", "num"), "looted_id": ("{e}.item:GetID()", "num"),
    "looted_charges": ("{e}.item:GetCharges()", "num"), "corpse_name": ("{e}.corpse:GetName()", "str"),
    "corpse_id": ("{e}.corpse:GetID()", "num"),
}
for n in range(1, 9):
    EVENT_VARS[f"item{n}"] = (f"P.item({{e}}, {n})", "num")
    EVENT_VARS[f"item{n}_charges"] = (f"P.item_charges({{e}}, {n})", "num")
    EVENT_VARS[f"item{n}_attuned"] = ("0", "num")
    EVENT_VARS[f"item{n}_inst"] = (f"P.item_inst({{e}}, {n})", "obj")


# The Lua bindings check argument types strictly (luabind: a number for int, a string for const char*, a boolean for
# bool) where Perl converted. The converter reads the bindings' parameter types and converts arguments to match.
ZONE_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../zone"))


def param_kind(t):
    t = t.strip()
    if "lua_State" in t or "luabind" in t or "Lua_" in t:
        return "other"
    if re.search(r"\bchar\b|std::string", t):
        return "str"
    if re.search(r"\bbool\b", t):
        return "bool"
    if re.search(r"\b(u?int(8|16|32|64)?(_t)?|int|long|short|unsigned|float|double|size_t)\b", t):
        return "num"
    return "other"


def split_params(params):
    out, depth, cur = [], 0, ""
    for ch in params:
        if ch in "<(":
            depth += 1
        elif ch in ">)":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur)
            cur = ""
        else:
            cur += ch
    if cur.strip() and cur.strip() != "void":
        out.append(cur)
    return [re.sub(r"\s*=.*$", "", x).strip() for x in out]


def load_signatures():
    quest, methods = {}, {}
    for name in ("lua_quest_api.cpp", "lua_quest_api_extra.cpp"):
        path = os.path.join(ZONE_DIR, name)
        if not os.path.exists(path):
            continue
        for m in re.finditer(r"^[\w:<>\*& ]+?\bLuaQuest__(\w+)\(([^)]*)\)\s*$", open(path).read(), re.M):
            quest.setdefault(m.group(1), []).append([param_kind(x.rsplit(" ", 1)[0] if " " in x else x)
                                                     for x in split_params(m.group(2))])
    declared = {}  # (class, method) -> parameter lists, from the headers, for .def("X", &Lua_Class::X)
    for fn in sorted(os.listdir(ZONE_DIR)):
        if fn.startswith("lua_") and fn.endswith(".h"):
            text = open(os.path.join(ZONE_DIR, fn), errors="replace").read()
            cls = None
            for line in text.split("\n"):
                mc = re.match(r"\s*class\s+(Lua_\w+)", line)
                if mc:
                    cls = mc.group(1)
                md = re.match(r"\s*[\w:<>\*& ]+?[\s\*&](\w+)\(([^()]*)\)\s*;", line)
                if md and cls:
                    params = [re.sub(r"\s+\w+$", "", x) if re.search(r"[\w\*&>]\s+\w+$", x) else x
                              for x in split_params(md.group(2))]
                    declared.setdefault((cls, md.group(1)), []).append([param_kind(x) for x in params])
    for fn in sorted(os.listdir(ZONE_DIR)):
        if not (fn.startswith("lua_") and fn.endswith(".cpp")):
            continue
        text = open(os.path.join(ZONE_DIR, fn), errors="replace").read()
        for m in re.finditer(r'\.def\("(\w+)",\s*\([^()]*\((?:Lua_\w+)::\*\)\(([^()]*)\)', text):
            methods.setdefault(m.group(1), []).append([param_kind(x) for x in split_params(m.group(2))])
        free = {}
        for m in re.finditer(r"^static [\w:<>\*& ]+?\b(\w+)\(Lua_\w+& \w+(?:, ([^)]*))?\)\s*\{", text, re.M):
            free[m.group(1)] = [param_kind(re.sub(r"\s+\w+$", "", x)) for x in split_params(m.group(2) or "")]
        for m in re.finditer(r'\.def\("(\w+)",\s*&(\w+)\)', text):
            if m.group(2) in free:
                methods.setdefault(m.group(1), []).append(free[m.group(2)])
        for m in re.finditer(r'\.def\("(\w+)",\s*&(Lua_\w+)::(\w+)\)', text):
            for params in declared.get((m.group(2), m.group(3)), []):
                methods.setdefault(m.group(1), []).append(params)
    return quest, methods


def arg_kinds(overloads, n):
    """The kind of each of n arguments every overload taking n arguments agrees on (None where they differ)."""
    if not overloads:
        return None
    fit = [o for o in overloads if len(o) == n]
    if not fit:
        return None
    out = []
    for i in range(n):
        ks = {o[i] for o in fit}
        out.append(ks.pop() if len(ks) == 1 else None)
    return out


QUEST_SIGS, METHOD_SIGS = load_signatures()


EVENT_OF_VAR = {
    "signal": ("signal",), "timer": ("timer",), "wp": ("waypoint_arrive", "waypoint_depart"),
    "hpevent": ("hp",), "inchpevent": ("hp",), "langid": ("say",), "data": (),
    "task_id": (), "activity_id": (), "popupid": ("popup_response",), "killer_id": (), "killer_damage": (),
    "killer_skill": (), "target_zone_id": (), "slotid": (), "recipe_id": (), "recipe_name": (),
}


def script_kind(rel):
    """The script's kind and its registration target, from its path below the quests root (legacy lookup rules)."""
    parts = rel.replace("\\", "/").split("/")
    stem = re.sub(r"\.pl$", "", parts[-1])
    dirs = parts[:-1]
    zone = dirs[0] if dirs and dirs[0] != "global" else None
    version = None
    rest = dirs[1:]
    if rest and re.fullmatch(r"v\d+", rest[0]):
        version = int(rest[0][1:])
        rest = rest[1:]
    sub = rest[0] if rest else None
    target = {}
    if zone:
        target["zone"] = zone
    if version is not None:
        target["version"] = version
    if sub == "items":
        kind = "item"
    elif sub == "spells":
        kind = "spell"
    elif sub == "encounters":
        kind = "encounter"
    elif sub == "bots":
        kind = "bot"
    elif stem == "global_npc" and not zone:
        return "global_npc", {}
    elif stem == "global_player" and not zone:
        return "global_player", {}
    elif stem == "global_bot" and not zone:
        return "global_bot", {}
    elif stem == "global_merc" and not zone:
        return "global_merc", {}
    elif stem == "global_zone" and not zone:
        return "global_zone", {}
    elif re.fullmatch(r"player(_v\d+)?", stem):
        kind = "player"
        m = re.fullmatch(r"player_v(\d+)", stem)
        if m:
            target["version"] = int(m.group(1))
            target["file"] = stem
        return kind, target
    elif stem in ("bot", "merc", "zone"):
        return stem, target
    else:
        kind = "npc"
    target["file"] = stem
    return kind, target


def lua_str(s):
    """A Lua string literal for s (bytes kept; Latin-1 text stays as it is)."""
    if "\n" not in s and "\\" not in s:
        if '"' not in s:
            return '"' + s + '"'
        if "'" not in s:
            return "'" + s + "'"
    out = []
    for ch in s:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "\r":
            out.append("\\r")
        elif ord(ch) < 32:
            out.append("\\%d" % ord(ch))
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


def lua_long(s):
    """A long-bracket literal (for regexes: no escape processing)."""
    level = 0
    while ("]" + "=" * level + "]") in s:
        level += 1
    if s.endswith("]") or s.startswith("\n"):
        return lua_str(s)
    return "[" + "=" * level + "[" + s + "]" + "=" * level + "]"


# Lua operator precedence (higher binds tighter)
PREC = {"or": 1, "and": 2, "cmp": 3, "|": 4, "~": 5, "&": 6, "shift": 7, "..": 8, "+": 9, "*": 10, "unary": 11, "^": 12, "atom": 13}


class Expr:
    __slots__ = ("code", "prec", "kind")

    def __init__(self, code, prec=13, kind="any"):
        self.code, self.prec, self.kind = code, prec, kind

    def at(self, prec):
        return self.code if self.prec >= prec else "(" + self.code + ")"


class Emitter:
    def __init__(self, rel, ast, comments, plugin_mode=False):
        self.rel = rel
        self.ast = ast
        self.comments = comments
        self.plugin_mode = plugin_mode
        if plugin_mode:
            self.kind, self.target = "plugin", {}
        else:
            self.kind, self.target = script_kind(rel)
        self.lines = []
        self.todo = []
        self.scopes = [set()]
        self.in_event = None
        self.in_sub = None
        self.loop_labels = []
        self.label_counter = 0
        self.subs = set()
        self.uses_args = False
        self.names = {"$": set(), "@": set(), "%": set()}
        self.file_locals = set()
        self.package_tables = set()
        self.called_events = set()
        self.collect(ast)
        self.event_names = {st[2] for st in ast if st[0] == "sub" and (st[2] in EVENTS or st[2].startswith("EVENT_"))}

        def find_calls(node):
            if isinstance(node, list):
                for x in node:
                    find_calls(x)
            elif isinstance(node, tuple) and node:
                if node[0] in ("call", "bareword") and node[1] in self.event_names:
                    self.called_events.add(node[1])
                for x in (node[1:] if isinstance(node[0], str) else node):
                    find_calls(x)
        find_calls(ast)

    # names ----------------------------------------------------------------------------------------------------
    def collect(self, node):
        if isinstance(node, tuple):
            if node and node[0] == "sub":
                self.subs.add(node[2])
            if node and node[0] == "var":
                self.names.setdefault(node[1] if node[1] in "$@%" else "$", set()).add(node[2])
            if node and node[0] == "my":
                for sig, nm in node[2]:
                    if nm:
                        self.names.setdefault(sig if sig in "$@%" else "$", set()).add(nm)
            for x in node:
                self.collect(x)
        elif isinstance(node, list):
            for x in node:
                self.collect(x)

    def mangle(self, sigil, name):
        base = name.replace("::", "_").replace("'", "_")
        if sigil == "@" and base in self.names["$"]:
            base += "_list"
        elif sigil == "%" and (base in self.names["$"] or base in self.names["@"]):
            base += "_hash"
        if base in LUA_RESERVED or not re.match(r"[A-Za-z_]\w*$", base):
            base = re.sub(r"\W", "_", base) + "_"
        return base

    def declared(self, sigil, name):
        key = sigil + name
        return any(key in s for s in self.scopes)

    def declare(self, sigil, name):
        self.scopes[-1].add(sigil + name)

    def todo_mark(self, line, what):
        self.todo.append(f"line {line}: {what}")
        return f"--[[ TODO(pl2lua): {what} ]]"

    # output ---------------------------------------------------------------------------------------------------
    def out(self, depth, text):
        self.lines.append("\t" * depth + text)

    def comments_before(self, line, depth):
        for ln in sorted(list(self.comments)):
            if ln < line:
                text, own = self.comments.pop(ln)
                if own:
                    self.out(depth, ("--" + text) if text.startswith(" ") or not text else "-- " + text)

    def trailing_comment(self, line):
        c = self.comments.get(line)
        if c and not c[1]:
            del self.comments[line]
            return "  --" + (c[0] if c[0].startswith(" ") else " " + c[0])
        return ""

    # variables ------------------------------------------------------------------------------------------------
    def ev(self):
        if self.in_event:
            return "e"
        if self.in_sub is None and not self.plugin_mode:
            return "P.NOEVENT"  # file-level code runs while the file loads, outside any event (always nil)
        return "P.E"

    def client_expr(self):
        e = self.ev()
        if self.plugin_mode:
            return "P.client()"
        if self.kind in ("player", "global_player"):
            return f"{e}.self"
        if self.kind == "item":
            return f"{e}.owner"
        if self.kind in ("spell",):
            return f"{e}.target"
        return f"{e}.other"

    def npc_expr(self):
        e = self.ev()
        if self.plugin_mode:
            return "P.npc()"
        if self.kind in ("player", "global_player", "item", "spell"):
            return f"{e}.other"
        return f"{e}.self"

    def magic(self, name):
        if name in COMMON_VARS:
            code, kind = COMMON_VARS[name]
            return Expr(code, 13, kind)
        if name in MOB_VARS:
            code, kind = MOB_VARS[name]
            return Expr(code.format(c=self.client_expr()), 13, kind)
        if name in NPC_VARS:
            code, kind = NPC_VARS[name]
            return Expr(code.format(n=self.npc_expr()), 13, kind)
        if name == "text" and self.in_event != "say":
            return Expr(f"P.s({self.ev()}.message)", 13, "str")
        if name in EVENT_VARS:
            code, kind = EVENT_VARS[name]
            own = EVENT_OF_VAR.get(name)
            if own is not None and self.in_event not in own:
                kind = "any"  # not set in this event: undef in Perl, nil here
            return Expr(code.format(e=self.ev()), 13, kind)
        return None

    def var(self, sigil, name, line=0):
        if sigil == "$" and name.isdigit():
            if name == "0":
                return Expr(lua_str(self.rel), 13, "str")
            return Expr(f"P.c[{int(name)}]", 13, "any")
        if sigil == "$" and name == "_" and not self.declared("$", "_"):
            return Expr("it", 13, "any")
        if sigil == "@" and name == "_" and self.in_event:
            return Expr("{}", 13, "list")  # an event handler gets no arguments
        if sigil == "@" and name == "_":
            self.uses_args = True
            return Expr("args", 13, "list")
        if not self.declared(sigil, name):
            if sigil == "%" and name == "itemcount":
                return Expr(f"P.itemcount({self.ev()})", 13, "hash")
            if sigil == "%" and name == "qglobals":
                return Expr(f"P.qglobals({self.ev()}{', \"player\"' if self.kind in ('player', 'global_player') else ''})", 13, "hash")
            if sigil == "$" and not self.plugin_mode:
                m = self.magic(name)
                if m is not None:
                    return m
        kind = {"$": "any", "@": "list", "%": "hash"}.get(sigil, "any")
        if sigil in "@%" and not self.declared(sigil, name):
            self.package_tables.add(self.mangle(sigil, name))
        return Expr(self.mangle(sigil, name), 13, kind)

    # conversions ----------------------------------------------------------------------------------------------
    def value(self, x):
        """A value as Perl has it: a comparison gives 1 or "" (0 here, the same in every use quests make of it)."""
        if x.kind == "bool":
            return Expr(f"({x.at(2)} and 1 or 0)", 13, "num")
        return x

    def as_num(self, x):
        if x.kind == "num":
            return x
        if x.kind == "bool":
            return Expr(f"({x.code} and 1 or 0)", 13, "num")
        if x.kind == "list":
            return Expr("#" + x.at(11), 11, "num")
        return Expr(f"P.n({x.code})", 13, "num")

    def as_str(self, x):
        if x.kind in ("str", "num"):
            return x
        if x.kind == "list":
            return Expr(f"P.s(#{x.at(11)})", 13, "str")
        return Expr(f"P.s({x.code})", 13, "str")

    def as_bool(self, x):
        if x.kind == "bool":
            return x
        if x.kind == "list":
            return Expr(f"#{x.at(11)} > 0", 3, "bool")
        if x.kind == "num" and re.fullmatch(r"-?\d+(\.\d+)?", x.code):
            return Expr("true" if float(x.code) != 0 else "false", 13, "bool")
        return Expr(f"P.t({x.code})", 13, "bool")

    def as_key(self, node):
        if node[0] == "str" and not node[2]:
            return lua_str(node[1])
        if node[0] == "num":
            v = node[1]
            return lua_str(str(int(v)) if float(v).is_integer() else repr(v))
        x = self.expr(node)
        if x.kind == "str" and node[0] == "str":
            return x.code
        return f"P.k({x.code})"

    def table_of(self, node):
        """A node holding an array or hash (a variable, or a reference in a scalar), as a Lua expression."""
        if node[0] == "var" and node[1] in "@%":
            return self.var(node[1], node[2])
        if node[0] == "deref":
            return self.expr(node[2])
        if node[0] == "var" and node[1] == "$" and not self.declared("$", node[2]) and \
                (self.plugin_mode or self.magic(node[2]) is None) and not node[2].isdigit() and node[2] != "_":
            # $ref->{key} on a variable never set: Perl makes the table on first use
            self.package_tables.add(self.mangle("$", node[2]))
        return self.expr(node)

    # string interpolation ---------------------------------------------------------------------------------------
    def interpolate(self, raw, line=0):
        parts = []  # Expr
        buf = []
        i = 0
        n = len(raw)
        esc = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", "a": "\a", "e": "\x1b", "f": "\f"}

        def flush():
            if buf:
                parts.append(Expr(lua_str("".join(buf)), 13, "str"))
                buf.clear()

        while i < n:
            c = raw[i]
            if c == "\\" and i + 1 < n:
                d = raw[i + 1]
                if d in esc:
                    buf.append(esc[d])
                    i += 2
                    continue
                if d == "x":
                    m = re.match(r"\\x\{?([0-9a-fA-F]{1,4})\}?", raw[i:])
                    if m:
                        buf.append(chr(int(m.group(1), 16)))
                        i += len(m.group(0))
                        continue
                buf.append(d)
                i += 2
                continue
            if c == "$" and i + 1 < n:
                m = re.match(r"\$(?:\{(\w+)\}|(\w+(?:::\w+)*))", raw[i:])
                if m:
                    name = m.group(1) or m.group(2)
                    j = i + len(m.group(0))
                    node = ("var", "$", name)
                    # subscripts: $h{key}, $a[1], ->{..}, ->[..]
                    while j < n:
                        mm = re.match(r"(->)?\{([^{}\s]+)\}", raw[j:])
                        if mm and (mm.group(1) or node[0] == "var"):
                            key = mm.group(2)
                            if node[0] == "var" and not mm.group(1):
                                node = ("helem", ("var", "%", name), self.key_node(key))
                            else:
                                node = ("helem", node, self.key_node(key))
                            j += len(mm.group(0))
                            continue
                        mm = re.match(r"(->)?\[([^\[\]\s]+)\]", raw[j:])
                        if mm and (mm.group(1) or node[0] == "var") and re.fullmatch(r"-?\$?\w+", mm.group(2)):
                            idx = mm.group(2)
                            idx_node = ("num", int(idx)) if re.fullmatch(r"-?\d+", idx) else ("var", "$", idx.lstrip("$"))
                            if node[0] == "var" and not mm.group(1):
                                node = ("elem", ("var", "@", name), idx_node)
                            else:
                                node = ("elem", node, idx_node)
                            j += len(mm.group(0))
                            continue
                        break
                    flush()
                    parts.append(self.as_str(self.expr(node)))
                    i = j
                    continue
            if c == "@" and i + 1 < n:
                m = re.match(r"@(\w+)", raw[i:])
                if m and (m.group(1) in self.names["@"] or self.declared("@", m.group(1))):
                    flush()
                    parts.append(Expr(f"P.join(\" \", {self.var('@', m.group(1)).code})", 13, "str"))
                    i += len(m.group(0))
                    continue
            buf.append(c)
            i += 1
        flush()
        if not parts:
            return Expr('""', 13, "str")
        if len(parts) == 1:
            return parts[0] if parts[0].kind == "str" else Expr(parts[0].code, parts[0].prec, "str")
        return Expr(" .. ".join(p.at(9) for p in parts), 8, "str")

    def key_node(self, key):
        if key.startswith("$"):
            return ("var", "$", key[1:])
        if re.fullmatch(r"-?\d+", key):
            return ("num", int(key))
        return ("str", key.strip("'\""), False)

    # regexes --------------------------------------------------------------------------------------------------
    def regex_source(self, rx, line):
        """A Perl regex body as a Lua expression (variables interpolated, escaped as literal text)."""
        if "$" not in rx.replace("\\$", "").rstrip("$").replace("$)", "").replace("$|", "") and "@" not in rx:
            return lua_long(rx), False
        parts = []
        buf = []
        i = 0
        while i < len(rx):
            c = rx[i]
            if c == "\\" and i + 1 < len(rx):
                buf.append(rx[i:i + 2])
                i += 2
                continue
            m = re.match(r"\$(\w+)", rx[i:]) if c == "$" else None
            if m and i + len(m.group(0)) <= len(rx) and m.group(1) != "":
                if buf:
                    parts.append(lua_long("".join(buf)))
                    buf = []
                parts.append(f"P.s({self.expr(('var', '$', m.group(1))).code})")
                i += len(m.group(0))
                continue
            buf.append(c)
            i += 1
        if buf:
            parts.append(lua_long("".join(buf)))
        return " .. ".join(parts), True

    PLAIN_WORD = re.compile(r"[A-Za-z0-9 ',!\-]+")

    def match_expr(self, target, rx, flags, negate, line):
        t = self.expr(target)
        if self.PLAIN_WORD.fullmatch(rx) and "-" not in rx and "x" not in flags.replace("i", "") and "i" in flags and t.kind == "str":
            code = f"{t.at(13)}:findi({lua_str(rx)})"
            if t.code.startswith("e.") or t.code.startswith("P.E."):
                code = f"{t.code}:findi({lua_str(rx)})"
            res = Expr(code, 13, "bool")
            res = Expr(f"{code} ~= nil", 3, "bool")
        else:
            src, _ = self.regex_source(rx, line)
            fl = "".join(ch for ch in flags if ch in "isxmg")
            args = f"{self.as_str(t).code}, {src}" + (f", {lua_str(fl)}" if fl else "")
            res = Expr(f"P.m({args})", 13, "bool")
        if negate:
            return Expr(f"not {res.at(11)}", 11, "bool")
        return res

    def repl_source(self, repl, flags, line):
        """A substitution's replacement: Perl interpolation, $1 kept for the regex engine, other $ literal."""
        if "e" in flags:
            return None
        parts, buf = [], []
        i = 0
        while i < len(repl):
            c = repl[i]
            if c == "\\" and i + 1 < len(repl):
                d = repl[i + 1]
                if d.isdigit():
                    buf.append("$" + d)
                elif d == "n":
                    buf.append("\n")
                elif d == "t":
                    buf.append("\t")
                elif d == "$":
                    buf.append("$$")
                else:
                    buf.append(d)
                i += 2
                continue
            if c == "$":
                m = re.match(r"\$(\{(\d+)\}|(\d+)|\{(\w+)\}|(\w+))", repl[i:])
                if m:
                    num = m.group(2) or m.group(3)
                    if num:
                        buf.append("$" + num)
                    else:
                        if buf:
                            parts.append(lua_str("".join(buf)))
                            buf = []
                        nm = m.group(4) or m.group(5)
                        parts.append(f"P.rx_lit({self.expr(('var', '$', nm)).code})")
                    i += len(m.group(0))
                    continue
                buf.append("$$")
                i += 1
                continue
            buf.append(c)
            i += 1
        if buf or not parts:
            parts.append(lua_str("".join(buf)))
        return " .. ".join(parts)

    # expressions ----------------------------------------------------------------------------------------------
    def expr(self, node, line=0):
        k = node[0]
        h = getattr(self, "x_" + k, None)
        if h is None:
            return Expr(self.todo_mark(line, f"expression {k}") + " nil", 13, "any")
        return h(node, line)

    def x_num(self, n, line):
        v = n[1]
        if isinstance(v, float) and v.is_integer() and abs(v) < 1e15:
            code = repr(v)
        else:
            code = str(v)
        return Expr(code, 13, "num") if not code.startswith("-") else Expr(code, 11, "num")

    def x_str(self, n, line):
        if n[2]:
            return self.interpolate(n[1], line)
        return Expr(lua_str(n[1]), 13, "str")

    def x_paren(self, n, line):
        x = self.expr(n[1], line)
        return Expr(x.code, x.prec, x.kind)

    def x_var(self, n, line):
        return self.var(n[1], n[2], line)

    def x_bareword(self, n, line):
        w = n[1]
        if self.plugin_mode and w in self.subs:
            return Expr(f"plugin.{w}()", 13, "any")
        if w in self.subs and w in self.event_names:
            self.called_events.add(w)
            return Expr(f"{w}({self.ev()})", 13, "any")
        if w in self.subs:
            return Expr(f"{self.mangle('$', w)}()", 13, "any")
        if w in ("STDERR", "STDOUT", "STDIN"):
            return Expr("nil", 13, "any")
        return Expr(lua_str(w), 13, "str")

    def x_class(self, n, line):
        return Expr(n[1], 13, "obj")

    def x_undef(self, n, line):
        if n[1] is None:
            return Expr("nil", 13, "any")
        return Expr(self.todo_mark(line, "undef(expr)") + " nil", 13, "any")

    def x_ref(self, n, line):
        inner = n[1]
        if inner[0] == "var" and inner[1] in "@%":
            return self.var(inner[1], inner[2])
        if inner[0] == "call" and inner[1] in self.subs:
            return Expr(self.mangle("$", inner[1]), 13, "any")
        if inner[0] == "my":
            return self.expr(inner, line)
        return self.expr(inner, line)

    def x_deref(self, n, line):
        sig, inner = n[1], n[2]
        x = self.expr(inner, line)
        if sig == "@":
            return Expr(x.code, x.prec, "list")
        if sig == "%":
            return Expr(x.code, x.prec, "hash")
        return x

    def x_elem(self, n, line):
        t = self.table_of(n[1])
        idx = n[2]
        if idx[0] == "num" and isinstance(idx[1], int):
            if idx[1] >= 0:
                return Expr(f"{t.at(13)}[{idx[1] + 1}]", 13, "any")
            return Expr(f"{t.at(13)}[#{t.at(13)} - {-idx[1] - 1}]" if idx[1] != -1 else f"{t.at(13)}[#{t.at(13)}]", 13, "any")
        i = self.as_num(self.expr(idx, line))
        return Expr(f"{t.at(13)}[{i.at(9)} + 1]", 13, "any")

    def x_helem(self, n, line):
        t = self.table_of(n[1])
        return Expr(f"{t.at(13)}[{self.as_key(n[2])}]", 13, "any")

    def x_lastidx(self, n, line):
        t = self.table_of(n[1])
        return Expr(f"#{t.at(13)} - 1", 9, "num")

    def x_slice(self, n, line):
        t = self.table_of(n[1])
        idxs = n[2][1] if n[2][0] == "list" else [n[2]]
        if len(idxs) == 1:
            return self.x_elem(("elem", n[1], idxs[0]), line)  # @a[1] is one element
        items = [self.x_elem(("elem", n[1], i), line).code for i in idxs]
        return Expr("{" + ", ".join(items) + "}", 13, "list")

    def x_hslice(self, n, line):
        t = self.table_of(n[1])
        keys = n[2][1] if n[2][0] == "list" else [n[2]]
        return Expr("{" + ", ".join(f"{t.at(13)}[{self.as_key(k)}]" for k in keys) + "}", 13, "list")

    def x_lslice(self, n, line):
        lst = self.list_table(n[1], line)
        idx = n[2]
        if idx[0] == "num":
            return Expr(f"({lst})[{int(idx[1]) + 1}]", 13, "any")
        return Expr(f"({lst})[{self.as_num(self.expr(idx, line)).at(9)} + 1]", 13, "any")

    def x_anonarray(self, n, line):
        return Expr(self.list_table(("list", n[1]), line), 13, "list")

    def x_anonhash(self, n, line):
        return Expr(self.hash_table(n[1], line), 13, "hash")

    def hash_table(self, items, line):
        out = []
        flat = []
        for it in items:
            if it[0] == "list":
                flat.extend(it[1])
            else:
                flat.append(it)
        if len(flat) % 2:
            return self.todo_mark(line, "odd hash list") + " {}"
        for kk, vv in zip(flat[0::2], flat[1::2]):
            key = self.as_key(kk)
            out.append(f"[{key}] = {self.value(self.expr(vv, line)).code}")
        return "{" + ", ".join(out) + "}"

    def list_items(self, node):
        if node[0] == "list":
            out = []
            for it in node[1]:
                out.extend(self.list_items(it))
            return out
        if node[0] == "paren":
            return self.list_items(node[1])
        return [node]

    def list_table(self, node, line):
        """A Perl list as a Lua table expression (arrays and ranges flattened)."""
        items = self.list_items(node)
        if len(items) == 1:
            it = items[0]
            if it[0] == "var" and it[1] == "@":
                return "{table.unpack(" + self.var("@", it[2]).code + ")}"
            if it[0] == "range":
                return f"P.range({self.as_num(self.expr(it[1], line)).code}, {self.as_num(self.expr(it[2], line)).code})"
            if it[0] == "call" and it[1] in ("split", "keys", "values", "sort", "reverse", "grep", "map", "localtime"):
                return self.expr(it, line).code
            if it[0] in ("sort", "grep", "map"):
                return self.expr(it, line).code
            if it[0] in ("method", "call"):
                x = self.expr(it, line)
                if x.kind == "list":
                    return x.code
                return "{" + self.value(x).code + "}"
        parts = []
        for idx, it in enumerate(items):
            last = idx == len(items) - 1
            if it[0] == "var" and it[1] == "@" or it[0] == "deref" and it[1] == "@":
                parts.append(("spread", self.table_of(it).code))
            elif it[0] == "range":
                parts.append(("spread", f"P.range({self.as_num(self.expr(it[1], line)).code}, {self.as_num(self.expr(it[2], line)).code})"))
            elif it[0] == "var" and it[1] == "%":
                parts.append(("spreadhash", self.var("%", it[2]).code))
            else:
                x = self.expr(it, line)
                if x.kind == "list" and it[0] in ("method", "call"):
                    parts.append(("spread", x.code))
                else:
                    parts.append(("one", self.value(x).code))
        if all(p[0] == "one" for p in parts):
            return "{" + ", ".join(p[1] for p in parts) + "}"
        if len(parts) == 1 and parts[0][0] == "spread":
            return "{table.unpack(" + parts[0][1] + ")}"
        if parts[-1][0] == "spread" and all(p[0] == "one" for p in parts[:-1]):
            return "{" + ", ".join([p[1] for p in parts[:-1]] + [f"table.unpack({parts[-1][1]})"]) + "}"
        segs = []
        for kind, code in parts:
            if kind == "one":
                segs.append("{" + code + "}")
            elif kind == "spreadhash":
                segs.append(f"P.hash_list({code})")
            else:
                segs.append(code)
        return "P.concat_lists(" + ", ".join(segs) + ")"

    def coerce(self, x, kind):
        """An argument converted to what the binding takes."""
        if kind == "num":
            if x.kind == "num":
                return x.code
            if re.fullmatch(r'"-?\d+(\.\d+)?"', x.code):
                return x.code[1:-1]
            if x.kind == "bool":
                return f"({x.code} and 1 or 0)"
            return f"P.n({x.code})"
        if kind == "str":
            if x.kind == "str" and (x.code.startswith('"') or x.code.startswith("'") or x.code.startswith("P.s(")
                                    or ".." in x.code):
                return x.code
            if re.fullmatch(r"-?\d+(\.\d+)?", x.code):
                return '"' + x.code + '"'
            return f"P.s({x.code})"
        if kind == "bool":
            if x.kind == "bool":
                return x.code
            if re.fullmatch(r"-?\d+(\.\d+)?", x.code):
                return "false" if float(x.code) == 0 else "true"
            return f"P.t({x.code})"
        return self.value(x).code

    def typed_args_code(self, args, line, overloads):
        """Arguments for a binding: converted to its parameter types when the count is known (no list spread)."""
        flat = []
        for a in args:
            flat.extend(self.list_items(a))
        def spreads(it):
            if it[0] in ("var", "deref") and it[1] in ("@", "%"):
                return True
            if it[0] == "range":
                return True
            return it[0] == "call" and it[1] in ("split", "keys", "values", "sort", "reverse", "localtime")
        spread = any(spreads(it) for it in flat)
        kinds = None if spread else arg_kinds(overloads, len(flat))
        if not kinds:
            return self.call_args_code(args, line)
        return ", ".join(self.coerce(self.expr(it, line), k) for it, k in zip(flat, kinds))

    def call_args_code(self, args, line):
        """Arguments of a call: Perl flattens arrays into the list; Lua does that only for the last argument."""
        out = []
        for idx, a in enumerate(args):
            for it in self.list_items(a):
                if (it[0] == "var" and it[1] == "@") or (it[0] == "deref" and it[1] == "@"):
                    out.append(("spread", f"table.unpack({self.table_of(it).code})"))
                elif it[0] == "var" and it[1] == "%" and not (it[2] in ("itemcount", "qglobals")):
                    out.append(("spread", f"table.unpack(P.hash_list({self.var('%', it[2]).code}))"))
                elif it[0] == "range":
                    out.append(("spread", f"table.unpack(P.range({self.as_num(self.expr(it[1], line)).code}, {self.as_num(self.expr(it[2], line)).code}))"))
                else:
                    out.append(("one", self.value(self.expr(it, line)).code))
        if any(k == "spread" for k, _ in out[:-1]):
            # a spread before the end: build the list first
            segs = []
            for k, c in out:
                segs.append("{" + c + "}" if k == "one" else "{" + c + "}")
            return "table.unpack(P.concat_lists(" + ", ".join(segs) + "))"
        return ", ".join(c for _, c in out)

    def x_list(self, n, line):
        items = n[1]
        if len(items) == 0:
            return Expr("nil", 13, "any")
        # in scalar context Perl's comma gives the last value
        return Expr(self.list_table(n, line), 13, "list")

    def x_range(self, n, line):
        return Expr(f"P.range({self.as_num(self.expr(n[1], line)).code}, {self.as_num(self.expr(n[2], line)).code})", 13, "list")

    def x_qr(self, n, line):
        src, _ = self.regex_source(n[1], line)
        return Expr(src, 13, "str")

    def x_not(self, n, line):
        b = self.as_bool(self.expr(n[1], line))
        return Expr(f"not {b.at(11)}", 11, "bool")

    def x_neg(self, n, line):
        x = self.as_num(self.expr(n[1], line))
        return Expr(f"-{x.at(11)}", 11, "num")

    def x_bnot(self, n, line):
        return Expr(f"bit.bnot({self.as_num(self.expr(n[1], line)).code})", 13, "num")

    def logic(self, op, a, b, line):
        if op in ("&&", "and"):
            return Expr(f"{a.at(2)} and {b.at(3)}", 2, "bool")
        return Expr(f"{a.at(1)} or {b.at(2)}", 1, "bool")

    def x_and(self, n, line):
        return self.value_logic("&&", n[1], n[2], line)

    def x_or(self, n, line):
        return self.value_logic("||", n[1], n[2], line)

    def x_xor(self, n, line):
        a = self.as_bool(self.expr(n[1], line))
        b = self.as_bool(self.expr(n[2], line))
        return Expr(f"{a.at(3)} ~= {b.at(4)}", 3, "bool")

    def value_logic(self, op, a_node, b_node, line):
        a = self.expr(a_node, line)
        b = self.expr(b_node, line)
        if a.kind == "bool" and b.kind == "bool":
            return self.logic(op, a, b, line)
        # Perl returns the deciding value; in a condition only its truth matters (the caller uses as_bool)
        return Expr(f"P.{'or_' if op == '||' else 'and_'}({a.code}, {b.code})", 13, "any") if not self.cond_context \
            else self.logic(op, self.as_bool(a), self.as_bool(b), line)

    cond_context = False
    uses_plugin = False

    def cond(self, node, line=0):
        save = self.cond_context
        self.cond_context = True
        try:
            if node[0] in ("&&", "||", "and", "or"):
                op = "&&" if node[0] in ("&&", "and") else "||"
                a = self.cond(node[1], line)
                b = self.cond(node[2], line)
                return self.logic(op, a, b, line)
            if node[0] == "not":
                return Expr(f"not {self.cond(node[1], line).at(11)}", 11, "bool")
            if node[0] == "paren":
                return self.cond(node[1], line)
            if node[0] == "list" and node[1]:
                return self.cond(node[1][-1], line)  # the comma operator: the last value
            return self.as_bool(self.expr(node, line))
        finally:
            self.cond_context = save

    def x_bool_op(self, n, line):
        op = n[0]
        if op == "//":
            a = self.expr(n[1], line)
            b = self.expr(n[2], line)
            return Expr(f"P.defined_or({a.code}, {b.code})", 13, "any")
        return self.value_logic(op, n[1], n[2], line)

    x_and_and = None

    def x_cond(self, n, line):
        c = self.cond(n[1], line)
        a = self.expr(n[2], line)
        b = self.expr(n[3], line)
        if a.kind in ("str", "num") and re.fullmatch(r'"[^"]*"|\'[^\']*\'|-?\d+(\.\d+)?', a.code) and a.code not in ('""',):
            return Expr(f"{c.at(2)} and {a.at(3)} or {b.at(2)}", 1, a.kind if a.kind == b.kind else "any")
        if "(" in a.code or "(" in b.code:
            return Expr(f"(function() if {c.code} then return {a.code} else return {b.code} end end)()", 13,
                        a.kind if a.kind == b.kind else "any")
        return Expr(f"P.if_({c.code}, {a.code}, {b.code})", 13, a.kind if a.kind == b.kind else "any")

    def x_cmp(self, n, line):
        op, a_node, b_node = n[1], n[2], n[3]
        a, b = self.expr(a_node, line), self.expr(b_node, line)
        if op in ("==", "!=", "<", ">", "<=", ">="):
            a, b = self.as_num(a), self.as_num(b)
            lop = {"!=": "~="}.get(op, op)
            return Expr(f"{a.at(4)} {lop} {b.at(4)}", 3, "bool")
        if op == "<=>":
            return Expr(f"P.ncmp({a.code}, {b.code})", 13, "num")
        if op == "cmp":
            return Expr(f"P.cmp({a.code}, {b.code})", 13, "num")
        a, b = self.as_str(a), self.as_str(b)
        if a.kind == "num" and not re.fullmatch(r"-?\d+", a.code):
            a = Expr(f"P.s({a.code})", 13, "str")
        if b.kind == "num" and not re.fullmatch(r"-?\d+", b.code):
            b = Expr(f"P.s({b.code})", 13, "str")
        if a.kind == "num":
            a = Expr(lua_str(a.code), 13, "str")
        if b.kind == "num":
            b = Expr(lua_str(b.code), 13, "str")
        lop = {"eq": "==", "ne": "~=", "lt": "<", "gt": ">", "le": "<=", "ge": ">="}[op]
        return Expr(f"{a.at(4)} {lop} {b.at(4)}", 3, "bool")

    def x_bin(self, n, line):
        op, a_node, b_node = n[1], n[2], n[3]
        a, b = self.expr(a_node, line), self.expr(b_node, line)
        if op == ".":
            a, b = self.as_str(a), self.as_str(b)
            return Expr(f"{a.at(9)} .. {b.at(8)}", 8, "str")
        if op == "x":
            if a_node[0] in ("list", "paren") and a_node[0] == "list":
                return Expr(self.todo_mark(line, "list repetition") + " {}", 13, "list")
            return Expr(f"P.rep({a.code}, {b.code})", 13, "str")
        a, b = self.as_num(a), self.as_num(b)
        if op in ("+", "-"):
            return Expr(f"{a.at(9)} {op} {b.at(10)}", 9, "num")
        if op in ("*", "/"):
            return Expr(f"{a.at(10)} {op} {b.at(11)}", 10, "num")
        if op == "%":
            return Expr(f"P.mod({a.code}, {b.code})", 13, "num")
        if op == "**":
            return Expr(f"{a.at(13)} ^ {b.at(12)}", 12, "num")
        fn = {"&": "band", "|": "bor", "^": "bxor", "<<": "lshift", ">>": "rshift"}[op]
        return Expr(f"bit.{fn}({a.code}, {b.code})", 13, "num")

    def x_match(self, n, line):
        return self.match_expr(n[1], n[2], n[3], n[4], line)

    def x_match_dyn(self, n, line):
        t = self.as_str(self.expr(n[1], line))
        rx = self.expr(n[2], line)
        res = Expr(f"P.m({t.code}, {rx.code})", 13, "bool")
        return Expr(f"not {res.code}", 11, "bool") if n[3] else res

    def x_subst(self, n, line):
        return Expr(self.todo_mark(line, "s/// used as a value") + " 0", 13, "num")

    def x_trans(self, n, line):
        t = self.as_str(self.expr(n[1], line))
        if "r" in n[4]:
            return Expr(f"(P.tr({t.code}, {lua_str(n[2])}, {lua_str(n[3])}))", 13, "str")
        return Expr(f"select(2, P.tr({t.code}, {lua_str(n[2])}, {lua_str(n[3])}))", 13, "num")

    def x_my(self, n, line):
        # a declaration used as a value: "my $x" on its own
        names = []
        for sig, nm in n[2]:
            if nm:
                self.declare(sig, nm)
                names.append(self.mangle(sig, nm))
        return Expr(", ".join(names) or "_", 13, "any")

    def x_assign(self, n, line):
        op, lhs, rhs = n[1], n[2], n[3]
        target = self.assign_target(lhs, line) if lhs[0] != "my" else None
        if op == "=" and target is not None and lhs[0] != "list":
            # ($x = 5) as a value: assign, then the value
            sig = lhs[1] if lhs[0] == "var" else "$"
            return Expr(f"(function() {target} = {self.assign_value(sig, rhs, line)} return {target} end)()", 13, "any")
        return Expr(self.todo_mark(line, "assignment used as a value") + " nil", 13, "any")

    def x_preinc(self, n, line):
        return Expr(self.todo_mark(line, "++/-- used as a value") + " 0", 13, "num")

    def x_postinc(self, n, line):
        return self.x_preinc(n, line)

    def x_anonsub(self, n, line):
        lines = self.function_body(n[1], "", line, anonymous=True)
        return Expr("function(...)\n" + "\n".join(lines) + "\nend", 13, "any")

    def x_doblock(self, n, line):
        return Expr(self.todo_mark(line, "do { } as a value") + " nil", 13, "any")

    def x_callref(self, n, line):
        f = self.expr(n[1], line)
        return Expr(f"{f.at(13)}({self.call_args_code(n[2], line)})", 13, "any")

    def x_dynmethod(self, n, line):
        obj = self.expr(n[1], line)
        m = self.expr(n[2], line)
        args = self.call_args_code(n[3], line)
        return Expr(f"{obj.at(13)}[{m.code}]({obj.code}{', ' + args if args else ''})", 13, "any")

    def x_method(self, n, line):
        obj_node, name, args = n[1], n[2], n[3]
        if obj_node[0] == "class":
            cls = obj_node[1]
            if name == "new":
                if cls in ("Client",):
                    return Expr(self.client_expr(), 13, "obj")
                if cls in ("NPC", "Mob"):
                    return Expr(self.npc_expr(), 13, "obj")
                if cls == "EntityList":
                    return Expr("eq.get_entity_list()", 13, "obj")
            return Expr(f"{cls}.{name}({self.call_args_code(args, line)})", 13, "any")
        obj = self.expr(obj_node, line)
        if name in METHOD_RENAMES:
            name = METHOD_RENAMES[name]
        if name in HATE_ENTRY_FIELDS and not args:
            return Expr(f"{obj.at(13)}.{HATE_ENTRY_FIELDS[name]}", 13, "any")
        if name == "SendIllusion":
            flat = []
            for x in args:
                flat.extend(self.list_items(x))
            if len(flat) <= len(ILLUSION_FIELDS):
                fields = ", ".join(f"{k} = {self.value(self.expr(v, line)).code}" for k, v in zip(ILLUSION_FIELDS, flat))
                return Expr(f"{obj.at(13)}:SendIllusionPacket({{{fields}}})", 13, "any")
        if name == "CheckHandin" and len(args) >= 3:
            flat = []
            for x in args:
                flat.extend(self.list_items(x))
            head = ", ".join(self.expr(x, line).code for x in flat[:3])
            rest = self.list_table(("list", flat[3:]), line) if flat[3:] else "{}"
            return Expr(f"{obj.at(13)}:CheckHandin({head}, {rest})", 13, "bool")
        a = self.typed_args_code(args, line, METHOD_SIGS.get(name))
        if name in LIST_METHODS:
            return Expr(f"P.entries({obj.at(13)}:{name}({a}))", 13, "list")
        kind = "any"
        if re.match(r"(Is|Has|Can)[A-Z]", name):
            kind = "bool"
        elif re.match(r"Get(Name|CleanName|RaceName|ClassName|LastName|Surname|Title)$", name):
            kind = "str"
        elif re.match(r"(Get(Level|ID|X|Y|Z|Heading|HP|MaxHP|HPRatio|Race|Class|Gender|Deity|NPCTypeID|SpawnPointID|ItemID|Charges|Skill.*)|CharacterID|AccountID|Admin|GuildID|GuildRank|CountItem|GetItemIDAt)$", name):
            kind = "num"
        if name in ("CastToNPC", "CastToClient", "CastToMob", "CastToBot", "CastToMerc", "CastToCorpse"):
            return Expr(f"{obj.at(13)}:{name}()", 13, "obj")
        if name in LUA_KEYWORDS:
            return Expr(f"{obj.at(13)}[{lua_str(name)}]({obj.code}{', ' + a if a else ''})", 13, kind)
        return Expr(f"{obj.at(13)}:{name}({a})", 13, kind)

    # functions ------------------------------------------------------------------------------------------------
    BUILTIN = {
        "lc": ("P.lc", "str"), "uc": ("P.uc", "str"), "lcfirst": ("P.lcfirst", "str"), "ucfirst": ("P.ucfirst", "str"),
        "length": ("P.length", "num"), "int": ("P.int", "num"), "abs": ("math.abs", "num"), "sqrt": ("math.sqrt", "num"),
        "sin": ("math.sin", "num"), "cos": ("math.cos", "num"), "exp": ("math.exp", "num"), "log": ("math.log", "num"),
        "chr": ("string.char", "str"), "ord": ("P.ord", "num"), "hex": ("P.hex", "num"), "oct": ("P.oct", "num"),
        "sprintf": ("P.sprintf", "str"), "substr": ("P.substr", "str"), "index": ("P.index", "num"),
        "rindex": ("P.rindex", "num"), "time": ("os.time", "num"), "atan2": ("P.atan2", "num"),
        "quotemeta": ("P.quotemeta", "str"), "fc": ("P.lc", "str"),
    }

    def x_call(self, n, line):
        name, args = n[1], n[2]
        if name.startswith("quest::") and name[7:] in QUEST_LIST_FUNCTIONS:
            return Expr(f"P.entries(quest.{name[7:]}({self.typed_args_code(args, line, QUEST_SIGS.get(name[7:]))}))", 13, "list")
        if name.startswith("quest::"):
            return Expr(f"quest.{name[7:]}({self.typed_args_code(args, line, QUEST_SIGS.get(name[7:]))})", 13,
                        "str" if name[7:] in ("saylink", "silent_saylink", "varlink", "getitemname", "GetZoneLongName", "getcharnamebyid") else "any")
        if name.startswith("plugin::"):
            pname = name[8:]
            if pname == "val" and len(args) == 1:
                a = args[0]
                lit = None
                if a[0] == "str" and (not a[2] or "$" not in a[1].replace("\\$", "")):
                    lit = a[1].replace("\\$", "$").lstrip("$")
                if lit is not None and lit not in ("itemcount", "qglobals"):
                    m = self.magic(lit)
                    if m is not None:
                        return m
                return Expr(f"P.val({self.expr(a, line).code})", 13, "any")
            if pname == "var" and len(args) == 1 and args[0][0] == "str":
                lit = args[0][1].lstrip("$%@")
                if lit == "itemcount":
                    return Expr(f"P.itemcount({self.ev()})", 13, "hash")
                if lit == "qglobals":
                    return Expr(f"P.val(\"qglobals\")", 13, "hash")
                return Expr(f"P.val({lua_str(lit)})", 13, "any")
            self.uses_plugin = True
            return Expr(f"plugin.{pname}({self.call_args_code(args, line)})", 13, "any")
        if name.startswith("main::"):
            name = name[6:]
        if name in self.BUILTIN:
            fn, kind = self.BUILTIN[name]
            if name in ("lc", "uc", "lcfirst", "ucfirst", "length", "int", "abs", "sqrt", "ord", "quotemeta", "fc") and not args:
                args = [("var", "$", "_")]
            if name == "chr":
                return Expr(f"string.char({self.as_num(self.expr(args[0], line)).code})", 13, "str")
            if name in ("abs", "sqrt", "sin", "cos", "exp", "log"):
                return Expr(f"{fn}({self.as_num(self.expr(args[0], line)).code})", 13, "num")
            return Expr(f"{fn}({self.call_args_code(args, line)})", 13, kind)
        if name == "defined":
            if not args:
                return Expr("it ~= nil", 3, "bool")
            a = args[0]
            if a[0] == "var" and a[1] == "@":
                return Expr(f"#{self.var('@', a[2]).code} > 0", 3, "bool")
            if a[0] == "call" and a[1] in self.subs:
                return Expr("true", 13, "bool")
            if a[0] in ("anonhash", "anonarray"):
                return Expr("true", 13, "bool")  # defined{...}: a new table, always defined
            if a[0] == "deref" and a[1] == "&":
                return Expr(f"{self.expr(a[2], line).code} ~= nil", 3, "bool")
            x = self.expr(a, line)
            return Expr(f"{x.at(4)} ~= nil", 3, "bool")
        if name == "exists":
            a = args[0]
            if a[0] == "call" and a[1].startswith("&"):
                return Expr("true", 13, "bool")
            return Expr(f"{self.expr(a, line).at(4)} ~= nil", 3, "bool")
        if name == "delete":
            return Expr(self.todo_mark(line, "delete used as a value") + " nil", 13, "any")
        if name == "scalar":
            a = args[0]
            x = self.expr(a, line)
            if x.kind in ("list",) or (a[0] == "var" and a[1] == "@"):
                return Expr(f"#{x.at(11)}", 11, "num")
            if x.kind == "hash":
                return Expr(f"#P.keys({x.code})", 11, "num")
            if a[0] == "call" and a[1] == "localtime":
                return Expr(f"P.scalar_localtime({self.call_args_code(a[2], line)})", 13, "str")
            return x
        if name == "rand":
            return Expr(f"P.rand({self.as_num(self.expr(args[0], line)).code if args else ''})", 13, "num")
        if name == "srand":
            return Expr("0", 13, "num")
        if name == "shift" or name == "pop":
            if not args:
                self.uses_args = True
                return Expr(f"P.{name}(args)", 13, "any")
            return Expr(f"P.{name}({self.table_of(args[0]).code})", 13, "any")
        if name in ("push", "unshift"):
            t = self.table_of(args[0])
            rest = args[1:]
            return Expr(f"P.{name}({t.code}{', ' + self.call_args_code(rest, line) if rest else ''})", 13, "num")
        if name == "keys":
            return Expr(f"P.keys({self.table_of(args[0]).code})", 13, "list")
        if name == "values":
            return Expr(f"P.values({self.table_of(args[0]).code})", 13, "list")
        if name == "each":
            return Expr(self.todo_mark(line, "each") + " nil", 13, "any")
        if name == "join":
            sep = self.expr(args[0], line)
            rest = args[1:]
            if len(rest) == 1 and (rest[0][0] in ("var", "deref") and rest[0][1] == "@"):
                return Expr(f"P.join({sep.code}, {self.table_of(rest[0]).code})", 13, "str")
            return Expr(f"P.join({sep.code}, {self.list_table(('list', rest), line)})", 13, "str")
        if name == "split":
            pat = args[0]
            if pat[0] == "match":
                src, _ = self.regex_source(pat[2], line)
            elif pat[0] == "str" and not pat[2]:
                src = lua_str(pat[1]) if pat[1] == " " else lua_long(re.escape(pat[1]).replace("\\ ", " "))
            elif pat[0] == "str":
                src = self.expr(pat, line).code
            else:
                src = self.expr(pat, line).code
            s = self.as_str(self.expr(args[1], line)).code if len(args) > 1 else "P.s(it)"
            lim = f", {self.as_num(self.expr(args[2], line)).code}" if len(args) > 2 else ""
            return Expr(f"P.split({src}, {s}{lim})", 13, "list")
        if name == "reverse":
            return Expr(f"P.reverse({self.list_table(('list', args), line)})", 13, "list")
        if name == "localtime" or name == "gmtime":
            return Expr(f"P.localtime({self.call_args_code(args, line)})", 13, "list")
        if name in ("print", "printf", "warn"):
            return Expr(f"eq.debug({self.call_args_code(args, line) or '\"\"'})", 13, "any")
        if name == "die":
            return Expr(f"error({self.call_args_code(args, line) or '\"died\"'})", 13, "any")
        if name == "exit":
            return Expr("error(\"exit\")", 13, "any")
        if name == "sleep":
            return Expr("nil", 13, "any")
        if name == "ref":
            return Expr(f"P.ref({self.call_args_code(args, line)})", 13, "str")
        if name in ("chomp", "chop"):
            return Expr(self.todo_mark(line, f"{name} used as a value") + " nil", 13, "any")
        if name == "wantarray":
            return Expr("false", 13, "bool")
        if name == "return":
            return Expr(self.todo_mark(line, "return in an expression") + " nil", 13, "any")
        if self.plugin_mode and "::" not in name and name not in ("splice", "pack", "unpack", "open", "close", "binmode", "system", "exec",
                                             "kill", "select", "bless", "caller", "lock", "chdir", "rmdir", "readline", "each"):
            return Expr(f"plugin.{name}({self.call_args_code(args, line)})", 13, "any")
        if name in self.subs and name in self.event_names:
            self.called_events.add(name)
            return Expr(f"{name}({self.ev()})", 13, "any")
        if name in self.subs:
            return Expr(f"{self.mangle('$', name)}({self.call_args_code(args, line)})", 13, "any")
        if name == "splice" and args:
            t = self.table_of(self.list_items(args[0])[0])
            rest = []
            for a in args[1:]:
                rest.extend(self.list_items(a))
            more = ", ".join(self.value(self.expr(x, line)).code for x in rest)
            return Expr(f"P.splice({t.code}{', ' + more if more else ''})", 13, "list")
        if name in ("splice", "pack", "unpack", "open", "close", "binmode", "system", "exec", "kill", "select", "bless", "caller", "lock", "chdir", "rmdir", "readline", "each"):
            return Expr(self.todo_mark(line, f"{name}()") + " nil", 13, "any")
        # a sub defined elsewhere (another package): call it by name
        return Expr(f"{self.mangle('$', name)}({self.call_args_code(args, line)})", 13, "any")

    def x_sort(self, n, line):
        block, rest = n[1], n[2]
        lst = self.list_table(rest, line) if rest[0] != "var" or rest[1] != "@" else "{table.unpack(" + self.var("@", rest[2]).code + ")}"
        if block is None:
            return Expr(f"P.sort({lst})", 13, "list")
        cmp = self.block_expr(block, line, ("a", "b"))
        if cmp is None:
            return Expr(self.todo_mark(line, "sort block") + " {}", 13, "list")
        return Expr(f"P.sort({lst}, function(a, b) return {cmp} end)", 13, "list")

    def x_grep(self, n, line):
        block, rest = n[1], n[2]
        lst = self.list_table(rest, line)
        if block is None:
            items = self.list_items(rest)
            if items and items[0][0] == "match":
                # grep(/re/, @list)
                lst = self.list_table(("list", items[1:]), line)
                self.scopes.append(set())
                self.declare("$", "_")
                try:
                    test = self.as_bool(self.expr(items[0], line)).code
                finally:
                    self.scopes.pop()
                return Expr(f"P.grep({lst}, function(it) return {test} end)", 13, "list")
            return Expr(self.todo_mark(line, "grep without a block") + " {}", 13, "list")
        body = self.block_expr(block, line, ())
        if body is None:
            return Expr(self.todo_mark(line, "grep block") + " {}", 13, "list")
        return Expr(f"P.grep({lst}, function(it) return {body} end)", 13, "list")

    def x_map(self, n, line):
        block, rest = n[1], n[2]
        lst = self.list_table(rest, line)
        if block is None:
            return Expr(self.todo_mark(line, "map without a block") + " {}", 13, "list")
        body = self.block_expr(block, line, (), value=True)
        if body is None:
            return Expr(self.todo_mark(line, "map block") + " {}", 13, "list")
        return Expr(f"P.map({lst}, function(it) return {body} end)", 13, "list")

    def block_expr(self, block, line, names, value=False):
        if len(block) != 1 or block[0][0] != "expr":
            return None
        self.scopes.append(set())
        for nm in names:
            self.declare("$", nm)
        try:
            node = block[0][2]
            if value:
                return self.expr(node, line).code
            x = self.expr(node, line)
            if names == ("a", "b"):
                return f"{x.at(4)} < 0"
            return self.as_bool(x).code
        finally:
            self.scopes.pop()

    x_sort_ = None

    # statements -----------------------------------------------------------------------------------------------
    def block(self, stmts, depth):
        self.scopes.append(set())
        try:
            for st in stmts:
                self.statement(st, depth)
        finally:
            self.scopes.pop()

    def statement(self, st, depth):
        kind, line = st[0], st[1]
        self.comments_before(line, depth)
        h = getattr(self, "s_" + kind)
        h(st, depth)

    def s_block(self, st, depth):
        self.out(depth, "do")
        self.block(st[2], depth + 1)
        self.out(depth, "end")

    def s_sub(self, st, depth):
        self.out(depth, self.todo_mark(st[1], f"nested sub {st[2]}"))

    def s_if(self, st, depth):
        line = st[1]
        first = True
        for cond, body in st[2]:
            c = self.cond(cond, line)
            self.out(depth, f"{'if' if first else 'elseif'} {c.code} then" + (self.trailing_comment(line) if first else ""))
            self.block(body, depth + 1)
            first = False
        if st[3] is not None:
            self.out(depth, "else")
            self.block(st[3], depth + 1)
        self.out(depth, "end")

    def loop_body(self, body, depth, pre=None):
        label = None
        uses_next = self.contains(body, "next")
        if uses_next:
            self.label_counter += 1
            label = f"continue_{self.label_counter}" if self.label_counter > 1 else "continue"
        self.loop_labels.append(label)
        try:
            if pre:
                for p in pre:
                    self.out(depth, p)
            if uses_next:
                self.out(depth, "do")
                self.block(body, depth + 1)
                self.out(depth, "end")
                self.out(depth, f"::{label}::")
            else:
                self.block(body, depth)
        finally:
            self.loop_labels.pop()

    def contains(self, node, what):
        """Whether a loop body has a next/last of its own (not inside an inner loop)."""
        if isinstance(node, list):
            return any(self.contains(x, what) for x in node)
        if isinstance(node, tuple) and node:
            if node[0] in ("while", "foreach", "cfor", "dowhile"):
                return False
            if node[0] == "call" and node[1] == what:
                return True
            if node[0] == "expr" and isinstance(node[2], tuple) and node[2][0] == "bareword" and node[2][1] == what:
                return True
            if node[0] == "bareword" and node[1] == what:
                return True
            return any(self.contains(x, what) for x in (node[1:] if isinstance(node[0], str) else node))
        return False

    def s_while(self, st, depth):
        cond = st[2]
        if cond[0] == "assign" or (cond[0] == "paren" and cond[1][0] == "assign"):
            # while (my @row = f()): assign, then test what was assigned
            a = cond if cond[0] == "assign" else cond[1]
            lhs = a[2]
            if lhs[0] == "my":
                sig, nm = lhs[2][0]
                self.declare(sig, nm)
                self.out(depth, f"local {self.mangle(sig, nm)}")
                lhs = ("var", sig, nm)
                a = ("assign", a[1], lhs, a[3])
            self.out(depth, "while true do")
            self.assignment(a, st[1], depth + 1, "")
            t = self.assign_target(self.list_items(lhs)[0], st[1])
            test = f"#{t} > 0" if self.list_items(lhs)[0][1] == "@" else f"P.t({t})"
            self.out(depth + 1, f"if not ({test}) then break end")
            self.loop_body(st[3], depth + 1)
            self.out(depth, "end")
            return
        c = self.cond(st[2], st[1])
        self.out(depth, f"while {c.code} do")
        self.loop_body(st[3], depth + 1)
        self.out(depth, "end")

    def s_dowhile(self, st, depth):
        c = self.cond(st[3], st[1])
        self.out(depth, "repeat")
        self.loop_body(st[2], depth + 1)
        self.out(depth, f"until not ({c.code})")

    def s_cfor(self, st, depth):
        line, init, cond, step, body = st[1], st[2], st[3], st[4], st[5]
        self.scopes.append(set())
        self.out(depth, "do")
        if init is not None:
            self.expr_statement(init, line, depth + 1)
        c = self.cond(cond, line).code if cond is not None else "true"
        self.out(depth + 1, f"while {c} do")
        label = None
        uses_next = self.contains(body, "next")
        self.label_counter += 1
        label = f"continue_{self.label_counter}"
        self.loop_labels.append(label if uses_next else None)
        self.out(depth + 2, "do")
        self.block(body, depth + 3)
        self.out(depth + 2, "end")
        self.loop_labels.pop()
        if uses_next:
            self.out(depth + 2, f"::{label}::")
        if step is not None:
            self.expr_statement(step, line, depth + 2)
        self.out(depth + 1, "end")
        self.out(depth, "end")
        self.scopes.pop()

    def s_foreach(self, st, depth):
        line, var, lst, body = st[1], st[2], st[3], st[4]
        name = "it" if var == "_" else self.mangle("$", var)
        items = self.list_items(lst)
        self.scopes.append(set())
        if var != "_":
            self.declare("$", var)
        else:
            self.declare("$", "_")
        try:
            if len(items) == 1 and items[0][0] == "range":
                a = self.as_num(self.expr(items[0][1], line)).code
                b = self.as_num(self.expr(items[0][2], line)).code
                self.out(depth, f"for {name} = {a}, {b} do")
            else:
                if len(items) == 1 and ((items[0][0] in ("var", "deref") and items[0][1] == "@")):
                    src = self.table_of(items[0]).code
                elif len(items) == 1 and items[0][0] == "call" and items[0][1] in ("keys", "values", "split", "sort", "reverse"):
                    src = self.expr(items[0], line).code
                elif len(items) == 1 and items[0][0] in ("sort", "grep", "map"):
                    src = self.expr(items[0], line).code
                else:
                    src = self.list_table(lst, line)
                self.out(depth, f"for _, {name} in ipairs({src}) do")
            self.loop_body(body, depth + 1)
            self.out(depth, "end")
        finally:
            self.scopes.pop()

    def s_expr(self, st, depth):
        self.expr_statement(st[2], st[1], depth)

    def assign_target(self, lhs, line):
        """Code for an assignment target."""
        if lhs[0] == "var":
            return self.var(lhs[1], lhs[2], line).code
        if lhs[0] in ("elem", "helem"):
            return self.expr(lhs, line).code
        if lhs[0] == "paren":
            return self.assign_target(lhs[1], line)
        if lhs[0] == "deref":
            return self.expr(lhs[2], line).code
        return None

    def expr_statement(self, node, line, depth):
        tc = self.trailing_comment(line)
        k = node[0]
        if k == "assign":
            self.assignment(node, line, depth, tc)
            return
        if k in ("postinc", "preinc"):
            op, target = node[1], node[2]
            t = self.assign_target(target, line)
            if t is None:
                self.out(depth, self.todo_mark(line, "++ on this") + tc)
                return
            self.out(depth, f"{t} = P.n({t}) {'+' if op == '++' else '-'} 1" + tc)
            return
        if k in ("and", "&&"):
            c = self.cond(node[1], line)
            self.out(depth, f"if {c.code} then" + tc)
            self.expr_statement(node[2], line, depth + 1)
            self.out(depth, "end")
            return
        if k in ("or", "||"):
            c = self.cond(node[1], line)
            self.out(depth, f"if not {c.at(11)} then" + tc)
            self.expr_statement(node[2], line, depth + 1)
            self.out(depth, "end")
            return
        if k == "cond":
            c = self.cond(node[1], line)
            self.out(depth, f"if {c.code} then" + tc)
            self.expr_statement(node[2], line, depth + 1)
            self.out(depth, "else")
            self.expr_statement(node[3], line, depth + 1)
            self.out(depth, "end")
            return
        if k == "bareword" and node[1] in ("last", "next", "redo"):
            self.loop_control(node[1], line, depth, tc)
            return
        if k == "call" and node[1] in ("last", "next"):
            self.loop_control(node[1], line, depth, tc)
            return
        if k == "call" and node[1] == "return" and self.in_sub is None and self.in_event is None:
            return  # "return 1;" at the end of a Perl file
        if k == "call" and node[1] == "return":
            args = node[2]
            if not args:
                self.out(depth, "do return end" + tc)
            else:
                vals = []
                if len(args) == 1 and args[0][0] in ("var", "deref") and args[0][1] == "%":
                    self.out(depth, f"do return {self.table_of(args[0]).code} end" + tc)
                    return
                for a in args:
                    for it in self.list_items(a):
                        if it[0] in ("var", "deref") and it[1] == "@":
                            # a list is returned as values, as Perl's caller sees them
                            vals.append(f"table.unpack({self.table_of(it).code})")
                            continue
                        if it[0] == "range":
                            vals.append(f"table.unpack({self.list_table(it, line)})")
                            continue
                        x = self.expr(it, line)
                        if x.kind == "list" and it[0] in ("call", "method", "sort", "grep", "map"):
                            vals.append(f"table.unpack({x.code})")
                            continue
                        vals.append(self.value(x).code)
                self.out(depth, f"do return {', '.join(vals)} end" + tc)
            return
        if k == "subst":
            target, rx, repl, flags = node[1], node[2], node[3], node[4]
            t = self.assign_target(target, line) if target != ("var", "$", "_") else "it"
            src, _ = self.regex_source(rx, line)
            r = self.repl_source(repl, flags, line)
            if t is None or r is None:
                self.out(depth, self.todo_mark(line, "s/// here") + tc)
                return
            fl = "".join(ch for ch in flags if ch in "igsxm")
            self.out(depth, f"{t} = P.subst({t}, {src}, {r}{', ' + lua_str(fl) if fl else ''})" + tc)
            return
        if k == "trans":
            target = node[1]
            t = self.assign_target(target, line) if target != ("var", "$", "_") else "it"
            self.out(depth, f"{t} = (P.tr({t}, {lua_str(node[2])}, {lua_str(node[3])}))" + tc)
            return
        if k == "call" and node[1] in ("chomp", "chop"):
            arg = node[2][0] if node[2] else ("var", "$", "_")
            t = self.assign_target(arg, line) or "it"
            fn = "P.chomp" if node[1] == "chomp" else "P.chop"
            self.out(depth, f"{t} = {fn}({t})" + tc)
            return
        if k == "call" and node[1] == "delete":
            a = node[2][0]
            self.out(depth, f"{self.expr(a, line).code} = nil" + tc)
            return
        if k == "call" and node[1] == "undef" or k == "undef":
            a = node[1] if k == "undef" else (node[2][0] if node[2] else None)
            if a is not None:
                t = self.assign_target(a, line)
                empty = "{}" if a[0] == "var" and a[1] in "@%" else "nil"
                self.out(depth, f"{t} = {empty}" + tc)
            return
        if k == "my":
            names = []
            for sig, nm in node[2]:
                if nm:
                    self.declare(sig, nm)
                    names.append(self.mangle(sig, nm))
                    if depth == 0 and self.in_event is None and self.in_sub is None:
                        self.file_locals.add(self.mangle(sig, nm))
            inits = ["{}" if sig in "@%" else "nil" for sig, nm in node[2] if nm]
            if depth == 0 and self.in_event is None and self.in_sub is None:
                self.out(depth, f"{', '.join(names)} = {', '.join(inits)}" + tc)
            else:
                if all(i == "nil" for i in inits):
                    self.out(depth, f"local {', '.join(names)}" + tc)
                else:
                    self.out(depth, f"local {', '.join(names)} = {', '.join(inits)}" + tc)
            return
        if k in ("str", "num", "var", "bareword") and node != ("bareword", "last"):
            if k == "bareword" and node[1] in self.subs:
                self.out(depth, f"{self.mangle('$', node[1])}()" + tc)
            return  # a value on its own does nothing ("1;")
        if k == "paren":
            self.expr_statement(node[1], line, depth)
            return
        if k == "list":
            for it in node[1]:
                self.expr_statement(it, line, depth)
            return
        x = self.expr(node, line)
        code = x.code
        if re.match(r"^[\w.:\[\]\"'(), ]*\(.*\)$", code, re.S) or code.endswith(")") and "(" in code and x.kind != "bool":
            self.out(depth, code + tc)
        else:
            self.out(depth, f"local _ = {code}" + tc)

    def loop_control(self, what, line, depth, tc):
        if what == "last":
            self.out(depth, "break" + tc if self.loop_labels else self.todo_mark(line, "last outside a loop"))
            return
        if what == "next":
            if self.loop_labels and self.loop_labels[-1]:
                self.out(depth, f"goto {self.loop_labels[-1]}" + tc)
            else:
                self.out(depth, self.todo_mark(line, "next outside a loop"))
            return
        self.out(depth, self.todo_mark(line, what))

    def assignment(self, node, line, depth, tc):
        op, lhs, rhs = node[1], node[2], node[3]
        if op == "=" and rhs[0] == "subst" and "r" not in rhs[4]:
            # $n = ($s =~ s/a/b/g): do the substitution, keep its count
            target, rx, repl, flags = rhs[1], rhs[2], rhs[3], rhs[4]
            t = self.assign_target(target, line) if target != ("var", "$", "_") else "it"
            r = self.repl_source(repl, flags, line)
            if t is not None and r is not None:
                src, _ = self.regex_source(rx, line)
                fl = "".join(ch for ch in flags if ch in "igsxm")
                if lhs[0] == "my":
                    vs = [(sg, nm) for sg, nm in lhs[2] if nm]
                    for sg, nm in vs:
                        self.declare(sg, nm)
                    name = self.mangle(vs[0][0], vs[0][1]) if vs else "_"
                    if depth > 0 or self.in_event or self.in_sub:
                        self.out(depth, f"local {name}")
                    else:
                        self.file_locals.add(name)
                else:
                    name = self.assign_target(self.list_items(lhs)[0], line)
                self.out(depth, f"{t}, {name} = P.subst({t}, {src}, {r}{', ' + lua_str(fl) if fl else ''})" + tc)
                return
        local = False
        decl_vars = None
        file_level = depth == 0 and self.in_event is None and self.in_sub is None
        if lhs[0] == "my":
            decl_vars = [(s, nm) for s, nm in lhs[2]]
            local = not file_level
            is_list = lhs[3]
            # the value is computed before the names exist (my $x = $x)
            if not is_list and len(decl_vars) == 1:
                sig, nm = decl_vars[0]
                value = self.assign_value(sig, rhs, line)
                self.declare(sig, nm)
                name = self.mangle(sig, nm)
                if file_level:
                    self.file_locals.add(name)
                self.out(depth, f"{'local ' if local else ''}{name} = {value}" + tc)
                return
            values = self.list_assign_values(decl_vars, rhs, line)
            for sig, nm in decl_vars:
                if nm:
                    self.declare(sig, nm)
            names = [self.mangle(s, nm) if nm else "_" for s, nm in decl_vars]
            if file_level:
                self.file_locals.update(n for n in names if n != "_")
            self.out(depth, f"{'local ' if local else ''}{', '.join(names)} = {values}" + tc)
            return
        if op == "=":
            if lhs[0] == "list" or (lhs[0] == "paren" and lhs[1][0] == "list"):
                targets = self.list_items(lhs)
                ts = []
                for t in targets:
                    if t[0] == "undef":
                        ts.append(("$", "_"))
                    else:
                        ts.append(t)
                codes = [self.assign_target(t, line) if isinstance(t, tuple) and t[0] != "$" else "_" for t in ts]
                if any(c is None for c in codes):
                    self.out(depth, self.todo_mark(line, "list assignment") + tc)
                    return
                sigs = [(t[1] if t[0] == "var" else "$", None) for t in ts]
                values = self.list_assign_values(sigs, rhs, line)
                self.out(depth, f"{', '.join(codes)} = {values}" + tc)
                return
            target = self.assign_target(lhs, line)
            if target is None:
                self.out(depth, self.todo_mark(line, "assignment target") + tc)
                return
            sig = lhs[1] if lhs[0] == "var" else ("@" if lhs[0] == "deref" and lhs[1] == "@" else ("%" if lhs[0] == "deref" and lhs[1] == "%" else "$"))
            self.out(depth, f"{target} = {self.assign_value(sig, rhs, line)}" + tc)
            return
        target = self.assign_target(lhs, line)
        if target is None:
            self.out(depth, self.todo_mark(line, f"{op} target") + tc)
            return
        cur = self.expr(lhs, line)
        val = self.expr(rhs, line)
        if op == ".=":
            self.out(depth, f"{target} = {self.as_str(cur).at(9)} .. {self.as_str(val).at(8)}" + tc)
        elif op in ("+=", "-=", "*=", "/="):
            self.out(depth, f"{target} = {self.as_num(cur).at(10)} {op[0]} {self.as_num(val).at(11)}" + tc)
        elif op == "%=":
            self.out(depth, f"{target} = P.mod({cur.code}, {val.code})" + tc)
        elif op == "**=":
            self.out(depth, f"{target} = {self.as_num(cur).at(13)} ^ {self.as_num(val).at(12)}" + tc)
        elif op == "x=":
            self.out(depth, f"{target} = P.rep({cur.code}, {val.code})" + tc)
        elif op == "||=":
            self.out(depth, f"if not P.t({target}) then {target} = {val.code} end" + tc)
        elif op == "&&=":
            self.out(depth, f"if P.t({target}) then {target} = {val.code} end" + tc)
        elif op == "//=":
            self.out(depth, f"if {target} == nil then {target} = {val.code} end" + tc)
        elif op in ("|=", "&=", "^=", "<<=", ">>="):
            fn = {"|=": "bor", "&=": "band", "^=": "bxor", "<<=": "lshift", ">>=": "rshift"}[op]
            self.out(depth, f"{target} = bit.{fn}({self.as_num(cur).code}, {self.as_num(val).code})" + tc)
        else:
            self.out(depth, self.todo_mark(line, f"operator {op}") + tc)

    def assign_value(self, sig, rhs, line):
        if sig == "@":
            if rhs[0] in ("anonarray",):
                return self.expr(rhs, line).code
            if rhs[0] == "match" and not rhs[4]:
                return self.mlist(rhs, line)
            return self.list_table(rhs, line)
        if sig == "%":
            items = self.list_items(rhs)
            if len(items) == 1 and items[0][0] in ("var", "deref") and items[0][1] == "%":
                return f"P.copy({self.table_of(items[0]).code})"
            if len(items) == 1 and items[0][0] in ("anonhash",):
                return self.expr(items[0], line).code
            if not items:
                return "{}"
            if len(items) == 1 and items[0][0] in ("call", "method", "callref"):
                return f"P.as_hash({self.expr(items[0], line).code})"
            if len(items) == 1 and items[0][0] in ("var", "deref") and items[0][1] == "@":
                return f"P.list_hash({self.list_table(rhs, line)})"
            return self.hash_table(items, line)
        x = self.value(self.expr(rhs, line))
        if rhs[0] == "list" and rhs[1]:
            # scalar = (a, b): the last value
            return self.value(self.expr(rhs[1][-1], line)).code
        if x.kind == "list" and rhs[0] in ("var",) and rhs[1] == "@":
            return f"#{x.code}"
        return x.code

    def mlist(self, node, line):
        t = self.as_str(self.expr(node[1], line))
        src, _ = self.regex_source(node[2], line)
        fl = "".join(ch for ch in node[3] if ch in "isxmg")
        return f"P.mlist({t.code}, {src}" + (f", {lua_str(fl)})" if fl else ")")

    def list_assign_values(self, decl_vars, rhs, line):
        items = self.list_items(rhs)
        if len(items) == 1 and items[0][0] == "match" and not items[0][4]:
            if len(decl_vars) == 1 and decl_vars[0][0] == "@":
                return self.mlist(items[0], line)
            return f"table.unpack({self.mlist(items[0], line)})"
        if len(items) == 1 and items[0][0] == "var" and items[0][1] == "@" and items[0][2] == "_":
            self.uses_args = True
            return "table.unpack(args)"
        if len(decl_vars) == 1 and decl_vars[0][0] in "@%":
            return self.assign_value(decl_vars[0][0], rhs, line)
        if len(items) == len(decl_vars) and all(not (it[0] == "var" and it[1] in "@%") for it in items):
            return ", ".join(self.value(self.expr(it, line)).code for it in items)
        return f"table.unpack({self.list_table(rhs, line)})"

    # top level ------------------------------------------------------------------------------------------------
    def function_body(self, body, name, line, anonymous=False, event=None):
        """Lines of a function's body (without the function line and the end)."""
        save = (self.lines, self.uses_args, self.in_event, self.in_sub, self.loop_labels)
        self.lines = []
        self.uses_args = False
        self.in_event = event
        self.in_sub = name or "anon"
        self.loop_labels = []
        self.scopes.append(set())
        try:
            shadows = self.shadow_magic(body, 2 if event else 1)
            self.block(body, 1 if not event else 2)
            body_lines = shadows + self.lines
            pre = []
            if self.uses_args:
                pre.append(("\t\t" if event else "\t") + "local args = {...}")
            return pre + body_lines
        finally:
            self.scopes.pop()
            self.lines, self.uses_args, self.in_event, self.in_sub, self.loop_labels = save

    def assigned_scalars(self, node, out):
        if isinstance(node, list):
            for x in node:
                self.assigned_scalars(x, out)
        elif isinstance(node, tuple) and node:
            if node[0] == "assign":
                for t in self.list_items(node[2]):
                    if t[0] == "var" and t[1] == "$":
                        out.add(t[2])
            if node[0] in ("postinc", "preinc") and node[2][0] == "var":
                out.add(node[2][2])
            if node[0] in ("subst", "trans") and node[1][0] == "var" and node[1][1] == "$":
                out.add(node[1][2])
            for x in (node[1:] if isinstance(node[0], str) else node):
                self.assigned_scalars(x, out)

    def shadow_magic(self, body, depth):
        """Perl's exported variables can be assigned; a function that does gets a local copy of each."""
        if self.plugin_mode:
            return []
        names = set()
        self.assigned_scalars(body, names)
        lines = []
        for nm in sorted(names):
            if self.declared("$", nm):
                continue
            m = self.magic(nm)
            if m is None or nm in ("client", "npc", "entity_list"):
                continue
            # skip when the function itself declares it with my (then it is an ordinary local)
            if self.declares(body, nm):
                continue
            self.declare("$", nm)
            lines.append("\t" * depth + f"local {self.mangle('$', nm)} = {m.code}")
        return lines

    def declares(self, node, nm):
        if isinstance(node, list):
            return any(self.declares(x, nm) for x in node)
        if isinstance(node, tuple) and node:
            if node[0] == "my" and any(n == nm for _, n in node[2]):
                return True
            if node[0] == "foreach" and node[2] == nm:
                return True
            return any(self.declares(x, nm) for x in (node[1:] if isinstance(node[0], str) else node))
        return False

    def convert(self):
        events, helpers, top = [], [], []
        for st in self.ast:
            if st[0] == "sub":
                if st[2] in EVENTS or st[2].startswith("EVENT_"):
                    events.append(st)
                else:
                    helpers.append(st)
            else:
                top.append(st)

        # file-level code first (its my variables become file locals the functions can see)
        self.lines = []
        for st in top:
            if st[0] == "expr" and st[2][0] == "call" and st[2][1] == "return":
                break  # a file-level return ends the file (its subs are still defined)
            start = len(self.lines)
            self.statement(st, 0)
            if not self.plugin_mode and any("P.NOEVENT" in l for l in self.lines[start:]):
                # file-level code reading the event's variables: there is no event while the file loads (in Perl
                # this failed the same way); keep the load going
                body = ["\t" + l for l in self.lines[start:]]
                self.lines[start:] = ["pcall(function()"] + body + ["end)"]
        top_lines = self.lines
        file_locals = sorted(self.file_locals)

        out = []
        out.append(f"-- {self.rel}: converted from Perl by utils/quests/convert/pl2lua.py")
        out.append('local P = require("hs_perl")')
        out.append("")
        if file_locals:
            out.append("local " + ", ".join(file_locals))
            out.append("")

        helper_out = []
        for st in helpers:
            if self.plugin_mode and st[2] in PLUGIN_BY_HAND:
                continue
            name = ("plugin." + st[2]) if self.plugin_mode else self.mangle("$", st[2])
            self.lines = []
            self.comments_before(st[1], 0)
            pre_comments = self.lines
            self.lines = []
            body = self.function_body(st[3], st[2], st[1])
            helper_out.extend(pre_comments)
            helper_out.append(f"function {name}(...)")
            helper_out.extend(body)
            helper_out.append("end")
            helper_out.append("")
        self.lines = []

        event_out = []
        local_events = []
        if not self.plugin_mode:
            for st in events:
                perl_name = st[2]
                lua_name = EVENTS.get(perl_name)
                if lua_name is None:
                    self.todo.append(f"line {st[1]}: no Lua event for {perl_name}")
                    lua_name = "event_" + perl_name[6:].lower()
                short = lua_name[6:]
                self.lines = []
                self.comments_before(st[1], 1)
                pre_comments = self.lines
                self.lines = []
                body = self.function_body(st[3], perl_name, st[1], event=short)
                if perl_name in self.called_events:
                    local_events.extend(l[1:] if l.startswith("\t") else l for l in pre_comments)
                    local_events.append(f"local function {perl_name}(e)")
                    local_events.extend(l[1:] if l.startswith("\t") else l for l in body)
                    local_events.append("end")
                    local_events.append("")
                    event_out.append(f"\t{short} = {perl_name},")
                    continue
                event_out.extend(pre_comments)
                event_out.append(f"\t{short} = function(e)")
                event_out.extend(body)
                event_out.append("\tend,")

        # Perl's package arrays and hashes (used without my) start empty
        package_tables = sorted(t for t in self.package_tables if t not in self.file_locals)
        for name in package_tables:
            out.append(f"{name} = {name} or {{}}")
        if package_tables:
            out.append("")
        out.extend(helper_out)
        out.extend(top_lines)
        if top_lines:
            out.append("")
        out.extend(local_events)

        if self.plugin_mode:
            out.insert(2, 'local plugin = require("plugin")')
            for ln in sorted(self.comments):
                text, own = self.comments[ln]
                if own:
                    out.append("--" + (text if text.startswith(" ") or not text else " " + text))
            return "\n".join(out) + "\n"
        if self.uses_plugin:
            out.insert(2, 'local plugin = require("plugin")')

        target = self.target_code()
        kind_arg = "" if self.kind == "npc" else f"{lua_str(self.kind)}, "
        out.append(f"quest.{self.kind}({target}, P.handlers({kind_arg}{{")
        out.extend(event_out)
        out.append("}))")
        # comments left at the end
        for ln in sorted(self.comments):
            text, own = self.comments[ln]
            if own:
                out.append("--" + (text if text.startswith(" ") or not text else " " + text))
        return "\n".join(out) + "\n"

    def is_package_table(self, sig, nm):
        """An array or hash used without my somewhere (a package variable)."""
        return True

    def target_code(self):
        parts = []
        for k in ("zone", "version", "file"):
            if k in self.target:
                v = self.target[k]
                parts.append(f"{k} = {v}" if isinstance(v, int) else f"{k} = {lua_str(v)}")
        return "{" + ", ".join(parts) + "}"


# bind the logical operators (node kinds "&&", "||", "//")
setattr(Emitter, "x_&&", Emitter.x_bool_op)
setattr(Emitter, "x_||", Emitter.x_bool_op)
setattr(Emitter, "x_//", Emitter.x_bool_op)


def convert(rel, src, plugin_mode=False):
    lx = Lexer(src)
    toks = lx.run()
    ast = Parser(toks).program()
    em = Emitter(rel, ast, lx.comments, plugin_mode)
    lua = em.convert()
    return lua, em.todo


def main():
    args = sys.argv[1:]
    to_stdout = False
    if args and args[0] == "--stdout":
        to_stdout = True
        args = args[1:]
    if len(args) < 2:
        sys.exit(__doc__)
    root = args[0]
    failed = 0
    for rel in args[1:]:
        src = open(os.path.join(root, rel), encoding="latin-1").read()
        plugin_mode = rel.replace("\\", "/").startswith("plugins/")
        try:
            lua, todo = convert(rel, src, plugin_mode)
        except ConvertError as e:
            print(f"FAIL {rel}: {e}", file=sys.stderr)
            failed += 1
            continue
        if to_stdout:
            sys.stdout.write(lua)
        else:
            if plugin_mode:
                out = os.path.join(root, "lua_modules", "plugins", re.sub(r"\.pl$", ".lua", os.path.basename(rel)))
                os.makedirs(os.path.dirname(out), exist_ok=True)
            else:
                out = os.path.join(root, re.sub(r"\.pl$", ".lua", rel))
            with open(out, "w", encoding="latin-1") as f:
                f.write(lua)
        for t in todo:
            print(f"TODO {rel}: {t}", file=sys.stderr)
    if any(r.replace("\\", "/").startswith("plugins/") for r in args[1:]) and not to_stdout:
        write_plugin_loader(root)
    sys.exit(1 if failed else 0)


PLUGIN_LOADER = """-- plugin: the Perl plugins (plugins/*.pl), converted to Lua by utils/quests/convert/pl2lua.py. Each file in
-- lua_modules/plugins adds its functions to this table; plugin.val and plugin.var read the event's variables as
-- Perl's plugin::val and plugin::var did.
local P = require("hs_perl")
local plugin = {}
package.loaded.plugin = plugin

function plugin.val(name)
	return P.val(name)
end

function plugin.var(name)
	return P.val(name)
end

function plugin.setval(name, value)
	eq.debug("plugin.setval(" .. P.s(name) .. ") is not supported in Lua")
end

for _, name in ipairs({
%s
}) do
	require("plugins." .. name)
end

return plugin
"""


HAND_PLUGINS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "plugins")


def write_plugin_loader(root):
    folder = os.path.join(root, "lua_modules", "plugins")
    # plugins written by hand (Perl-only machinery: DBI, pack): they load after the converted ones of the same name
    for fn in sorted(os.listdir(HAND_PLUGINS)):
        if fn.endswith(".lua"):
            with open(os.path.join(HAND_PLUGINS, fn)) as src, open(os.path.join(folder, fn), "w") as dst:
                dst.write(src.read())
    names = sorted(f[:-4] for f in os.listdir(folder) if f.endswith(".lua"))
    with open(os.path.join(root, "lua_modules", "plugin.lua"), "w") as f:
        f.write(PLUGIN_LOADER % "\n".join(f"\t{lua_str(n)}," for n in names))


if __name__ == "__main__":
    main()
