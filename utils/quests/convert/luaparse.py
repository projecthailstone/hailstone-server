"""A Lua 5.4 parser for the quest converter (lua2data.py, docs/server/quest-data.md section 7).

Parses a whole Lua chunk into a small AST of tuples-with-names (the Node class below), keeping each node's byte span
in the source and every comment with its position, so the converter can recognise handler bodies and cut converted
handlers out of a script without touching the rest of it. Python standard library only, as pl2lua.py.

Strings are Python str holding the bytes of the Lua string as code points 0-255 (the scripts are read as Latin-1),
so a string's bytes are exactly what Lua would have.
"""


class LuaSyntaxError(Exception):
    pass


class Node:
    """An AST node: kind, its fields, and its span [start, end) in the source."""
    __slots__ = ("kind", "f", "start", "end")

    def __init__(self, kind, start, end, **fields):
        self.kind = kind
        self.f = fields
        self.start = start
        self.end = end

    def __getattr__(self, name):
        try:
            return self.f[name]
        except KeyError:
            raise AttributeError(name)

    def __repr__(self):
        return "%s(%s)" % (self.kind, ", ".join("%s=%r" % kv for kv in self.f.items()))


KEYWORDS = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local", "nil",
    "not", "or", "repeat", "return", "then", "true", "until", "while",
}

SYMBOLS = [
    "...", "..", "==", "~=", "<=", ">=", "<<", ">>", "//", "::",
    "+", "-", "*", "/", "%", "^", "#", "&", "~", "|", "<", ">", "=", "(", ")", "{", "}", "[", "]", ";", ":", ",", ".",
]


class Token:
    __slots__ = ("type", "value", "start", "end")

    def __init__(self, type_, value, start, end):
        self.type = type_    # name, keyword, number, string, symbol, eof
        self.value = value
        self.start = start
        self.end = end

    def __repr__(self):
        return "Token(%s, %r)" % (self.type, self.value)


def _long_bracket(src, i):
    """At src[i] == '[': the level of a long bracket opening there, or -1."""
    j = i + 1
    level = 0
    while j < len(src) and src[j] == "=":
        level += 1
        j += 1
    if j < len(src) and src[j] == "[":
        return level
    return -1


def _read_long(src, i, level):
    """Read a long string/comment starting at src[i] ('[' of the opening bracket). Returns (text, end)."""
    open_len = level + 2
    close = "]" + "=" * level + "]"
    j = src.find(close, i + open_len)
    if j < 0:
        raise LuaSyntaxError("unfinished long string or comment at %d" % i)
    text = src[i + open_len:j]
    # a newline right after the opening bracket is skipped
    if text.startswith("\r\n") or text.startswith("\n\r"):
        text = text[2:]
    elif text.startswith("\n") or text.startswith("\r"):
        text = text[1:]
    return text, j + len(close)


_ESC = {"a": "\a", "b": "\b", "f": "\f", "n": "\n", "r": "\r", "t": "\t", "v": "\v", "\\": "\\", '"': '"', "'": "'",
        "\n": "\n", "\r": "\n"}


def _utf8(code):
    return "".join(chr(b) for b in chr(code).encode("utf-8", "surrogatepass")) if code < 0x110000 else None


def _read_short(src, i):
    q = src[i]
    j = i + 1
    out = []
    n = len(src)
    while True:
        if j >= n:
            raise LuaSyntaxError("unfinished string at %d" % i)
        c = src[j]
        if c == q:
            return "".join(out), j + 1
        if c in "\r\n":
            raise LuaSyntaxError("unfinished string at %d" % i)
        if c != "\\":
            out.append(c)
            j += 1
            continue
        j += 1
        if j >= n:
            raise LuaSyntaxError("unfinished string at %d" % i)
        e = src[j]
        if e in _ESC:
            out.append(_ESC[e])
            j += 1
            if e == "\r" and j < n and src[j] == "\n" or e == "\n" and j < n and src[j] == "\r":
                j += 1
        elif e == "x":
            h = src[j + 1:j + 3]
            if len(h) != 2 or any(ch not in "0123456789abcdefABCDEF" for ch in h):
                raise LuaSyntaxError("bad \\x escape at %d" % j)
            out.append(chr(int(h, 16)))
            j += 3
        elif e == "z":
            j += 1
            while j < n and src[j] in " \t\r\n\f\v":
                j += 1
        elif e.isdigit():
            k = j
            while k < n and k < j + 3 and src[k].isdigit():
                k += 1
            v = int(src[j:k])
            if v > 255:
                raise LuaSyntaxError("decimal escape too large at %d" % j)
            out.append(chr(v))
            j = k
        elif e == "u":
            if j + 1 >= n or src[j + 1] != "{":
                raise LuaSyntaxError("bad \\u escape at %d" % j)
            k = src.find("}", j + 2)
            if k < 0:
                raise LuaSyntaxError("bad \\u escape at %d" % j)
            enc = _utf8(int(src[j + 2:k], 16))
            if enc is None:
                raise LuaSyntaxError("bad \\u escape at %d" % j)
            out.append(enc)
            j = k + 1
        else:
            raise LuaSyntaxError("invalid escape \\%s at %d" % (e, j))


def _read_number(src, i):
    n = len(src)
    j = i
    if src[j] == "0" and j + 1 < n and src[j + 1] in "xX":
        j += 2
        while j < n and (src[j] in "0123456789abcdefABCDEF.pP" or (src[j] in "+-" and src[j - 1] in "pP")):
            j += 1
        text = src[i:j]
        try:
            if any(c in text[2:] for c in ".pP"):
                value = float.fromhex(text)
            else:
                value = int(text, 16)
                if value >= 2 ** 63:
                    value -= 2 ** 64 * (value // 2 ** 64)
                    if value >= 2 ** 63:
                        value -= 2 ** 64
        except ValueError:
            raise LuaSyntaxError("malformed number %r" % text)
        return value, text, j
    while j < n and (src[j].isdigit() or src[j] == "." or src[j] in "eE" or (src[j] in "+-" and src[j - 1] in "eE")):
        j += 1
    text = src[i:j]
    try:
        if any(c in text for c in ".eE"):
            value = float(text)
        else:
            value = int(text)
            if value >= 2 ** 63:
                value = float(text)
    except ValueError:
        raise LuaSyntaxError("malformed number %r" % text)
    return value, text, j


def tokenize(src):
    """Tokens and comments. Comments are (start, end, text, is_long)."""
    toks, comments = [], []
    i, n = 0, len(src)
    if src.startswith("#"):
        i = src.find("\n")
        i = n if i < 0 else i
    while True:
        while i < n and src[i] in " \t\r\n\f\v":
            i += 1
        if i >= n:
            toks.append(Token("eof", None, n, n))
            return toks, comments
        c = src[i]
        if c == "-" and src.startswith("--", i):
            if i + 2 < n and src[i + 2] == "[" and _long_bracket(src, i + 2) >= 0:
                text, end = _read_long(src, i + 2, _long_bracket(src, i + 2))
                comments.append((i, end, text, True))
                i = end
            else:
                end = src.find("\n", i)
                end = n if end < 0 else end
                comments.append((i, end, src[i + 2:end].rstrip("\r"), False))
                i = end
            continue
        if c.isalpha() or c == "_":
            j = i + 1
            while j < n and (src[j].isalnum() or src[j] == "_"):
                j += 1
            word = src[i:j]
            toks.append(Token("keyword" if word in KEYWORDS else "name", word, i, j))
            i = j
            continue
        if c.isdigit() or (c == "." and i + 1 < n and src[i + 1].isdigit()):
            value, text, j = _read_number(src, i)
            toks.append(Token("number", (value, text), i, j))
            i = j
            continue
        if c in "\"'":
            value, j = _read_short(src, i)
            toks.append(Token("string", value, i, j))
            i = j
            continue
        if c == "[":
            level = _long_bracket(src, i)
            if level >= 0:
                value, j = _read_long(src, i, level)
                toks.append(Token("string", value, i, j))
                i = j
                continue
        for s in SYMBOLS:
            if src.startswith(s, i):
                toks.append(Token("symbol", s, i, i + len(s)))
                i += len(s)
                break
        else:
            raise LuaSyntaxError("unexpected character %r at %d" % (c, i))


# binary operator priorities (left, right), as lparser.c
BINARY = {
    "or": (1, 1), "and": (2, 2),
    "<": (3, 3), ">": (3, 3), "<=": (3, 3), ">=": (3, 3), "~=": (3, 3), "==": (3, 3),
    "|": (4, 4), "~": (5, 5), "&": (6, 6), "<<": (7, 7), ">>": (7, 7),
    "..": (9, 8), "+": (10, 10), "-": (10, 10),
    "*": (11, 11), "/": (11, 11), "//": (11, 11), "%": (11, 11),
    "^": (14, 13),
}
UNARY_PRIORITY = 12


class Parser:
    def __init__(self, src):
        self.src = src
        self.toks, self.comments = tokenize(src)
        self.p = 0

    # --- tokens
    def peek(self, k=0):
        return self.toks[min(self.p + k, len(self.toks) - 1)]

    def next(self):
        t = self.toks[self.p]
        self.p += 1
        return t

    def check(self, value, k=0):
        t = self.peek(k)
        return t.type in ("keyword", "symbol") and t.value == value

    def accept(self, value):
        if self.check(value):
            return self.next()
        return None

    def expect(self, value):
        t = self.peek()
        if not self.check(value):
            raise LuaSyntaxError("expected %r near %r at %d" % (value, t.value, t.start))
        return self.next()

    def name(self):
        t = self.peek()
        if t.type != "name":
            raise LuaSyntaxError("expected a name near %r at %d" % (t.value, t.start))
        return self.next()

    def last_end(self):
        return self.toks[self.p - 1].end

    # --- chunk
    def chunk(self):
        body = self.block()
        t = self.peek()
        if t.type != "eof":
            raise LuaSyntaxError("unexpected %r at %d" % (t.value, t.start))
        return body

    def block_follow(self):
        t = self.peek()
        return t.type == "eof" or (t.type == "keyword" and t.value in ("else", "elseif", "end", "until"))

    def block(self):
        stmts = []
        while not self.block_follow():
            if self.check("return"):
                stmts.append(self.retstat())
                break
            s = self.statement()
            if s is not None:
                stmts.append(s)
        return stmts

    def retstat(self):
        start = self.next().start
        exprs = []
        if not self.block_follow() and not self.check(";"):
            exprs = self.exprlist()
        self.accept(";")
        return Node("Return", start, self.last_end(), exprs=exprs)

    def statement(self):
        t = self.peek()
        start = t.start
        if self.accept(";"):
            return None
        if t.type == "keyword":
            v = t.value
            if v == "if":
                return self.ifstat()
            if v == "while":
                self.next()
                cond = self.expr()
                self.expect("do")
                body = self.block()
                self.expect("end")
                return Node("While", start, self.last_end(), cond=cond, body=body)
            if v == "do":
                self.next()
                body = self.block()
                self.expect("end")
                return Node("Do", start, self.last_end(), body=body)
            if v == "for":
                return self.forstat()
            if v == "repeat":
                self.next()
                body = self.block()
                self.expect("until")
                cond = self.expr()
                return Node("Repeat", start, self.last_end(), body=body, cond=cond)
            if v == "function":
                self.next()
                name = self.funcname()
                func = self.funcbody(start)
                return Node("FunctionStat", start, self.last_end(), name=name, func=func)
            if v == "local":
                self.next()
                if self.accept("function"):
                    n = self.name()
                    func = self.funcbody(start)
                    return Node("LocalFunction", start, self.last_end(), name=n.value, func=func)
                names, attribs = [], []
                while True:
                    names.append(self.name().value)
                    if self.accept("<"):
                        attribs.append(self.name().value)
                        self.expect(">")
                    else:
                        attribs.append(None)
                    if not self.accept(","):
                        break
                exprs = self.exprlist() if self.accept("=") else []
                return Node("Local", start, self.last_end(), names=names, attribs=attribs, exprs=exprs)
            if v == "return":
                return self.retstat()
            if v == "break":
                self.next()
                return Node("Break", start, self.last_end())
            if v == "goto":
                self.next()
                return Node("Goto", start, self.last_end(), label=self.name().value)
        if self.accept("::"):
            label = self.name().value
            self.expect("::")
            return Node("Label", start, self.last_end(), label=label)
        # expression statement: a call or an assignment
        e = self.suffixedexp()
        if self.check("=") or self.check(","):
            targets = [e]
            while self.accept(","):
                targets.append(self.suffixedexp())
            self.expect("=")
            exprs = self.exprlist()
            for x in targets:
                if x.kind not in ("Name", "Index"):
                    raise LuaSyntaxError("cannot assign at %d" % x.start)
            return Node("Assign", start, self.last_end(), targets=targets, exprs=exprs)
        if e.kind not in ("Call", "Method"):
            raise LuaSyntaxError("syntax error near %r at %d" % (self.peek().value, self.peek().start))
        return Node("CallStat", start, self.last_end(), call=e)

    def ifstat(self):
        start = self.next().start
        branches = []
        test = self.expr()
        self.expect("then")
        body = self.block()
        branches.append((test, body))
        orelse = None
        while True:
            if self.accept("elseif"):
                test = self.expr()
                self.expect("then")
                body = self.block()
                branches.append((test, body))
            elif self.accept("else"):
                orelse = self.block()
                self.expect("end")
                break
            else:
                self.expect("end")
                break
        return Node("If", start, self.last_end(), branches=branches, orelse=orelse)

    def forstat(self):
        start = self.next().start
        n1 = self.name().value
        if self.accept("="):
            a = self.expr()
            self.expect(",")
            b = self.expr()
            c = self.expr() if self.accept(",") else None
            self.expect("do")
            body = self.block()
            self.expect("end")
            return Node("NumFor", start, self.last_end(), var=n1, a=a, b=b, c=c, body=body)
        names = [n1]
        while self.accept(","):
            names.append(self.name().value)
        self.expect("in")
        exprs = self.exprlist()
        self.expect("do")
        body = self.block()
        self.expect("end")
        return Node("GenFor", start, self.last_end(), names=names, exprs=exprs, body=body)

    def funcname(self):
        parts = [self.name().value]
        method = None
        while self.accept("."):
            parts.append(self.name().value)
        if self.accept(":"):
            method = self.name().value
        return (parts, method)

    def funcbody(self, start):
        self.expect("(")
        params, vararg = [], False
        if not self.check(")"):
            while True:
                if self.accept("..."):
                    vararg = True
                    break
                params.append(self.name().value)
                if not self.accept(","):
                    break
        self.expect(")")
        body_start = self.peek().start
        body = self.block()
        self.expect("end")
        return Node("Function", start, self.last_end(), params=params, vararg=vararg, body=body, body_start=body_start)

    # --- expressions
    def exprlist(self):
        out = [self.expr()]
        while self.accept(","):
            out.append(self.expr())
        return out

    def expr(self, limit=0):
        t = self.peek()
        start = t.start
        if (t.type == "keyword" and t.value == "not") or (t.type == "symbol" and t.value in ("-", "#", "~")):
            self.next()
            operand = self.expr(UNARY_PRIORITY)
            left = Node("Unop", start, self.last_end(), op=t.value, operand=operand)
        else:
            left = self.simpleexp()
        while True:
            t = self.peek()
            op = t.value if t.type in ("keyword", "symbol") else None
            if op not in BINARY or BINARY[op][0] <= limit:
                break
            self.next()
            right = self.expr(BINARY[op][1])
            left = Node("Binop", start, self.last_end(), op=op, left=left, right=right)
        return left

    def simpleexp(self):
        t = self.peek()
        s = t.start
        if t.type == "number":
            self.next()
            return Node("Number", s, t.end, value=t.value[0], text=t.value[1])
        if t.type == "string":
            self.next()
            return Node("String", s, t.end, value=t.value)
        if t.type == "keyword":
            if t.value == "nil":
                self.next()
                return Node("Nil", s, t.end)
            if t.value == "true":
                self.next()
                return Node("True", s, t.end)
            if t.value == "false":
                self.next()
                return Node("False", s, t.end)
            if t.value == "function":
                self.next()
                return self.funcbody(s)
        if t.type == "symbol":
            if t.value == "...":
                self.next()
                return Node("Vararg", s, t.end)
            if t.value == "{":
                return self.table()
        return self.suffixedexp()

    def primaryexp(self):
        t = self.peek()
        if t.type == "name":
            self.next()
            return Node("Name", t.start, t.end, id=t.value)
        if self.check("("):
            s = self.next().start
            e = self.expr()
            self.expect(")")
            return Node("Paren", s, self.last_end(), expr=e)
        raise LuaSyntaxError("unexpected %r at %d" % (t.value, t.start))

    def suffixedexp(self):
        e = self.primaryexp()
        s = e.start
        while True:
            if self.accept("."):
                n = self.name()
                key = Node("String", n.start, n.end, value=n.value)
                e = Node("Index", s, self.last_end(), obj=e, key=key, dot=True)
            elif self.check("["):
                self.next()
                k = self.expr()
                self.expect("]")
                e = Node("Index", s, self.last_end(), obj=e, key=k, dot=False)
            elif self.accept(":"):
                n = self.name().value
                args = self.callargs()
                e = Node("Method", s, self.last_end(), obj=e, name=n, args=args)
            elif self.check("(") or self.check("{") or self.peek().type == "string":
                args = self.callargs()
                e = Node("Call", s, self.last_end(), func=e, args=args)
            else:
                return e

    def callargs(self):
        t = self.peek()
        if t.type == "string":
            self.next()
            return [Node("String", t.start, t.end, value=t.value)]
        if self.check("{"):
            return [self.table()]
        self.expect("(")
        if self.accept(")"):
            return []
        args = self.exprlist()
        self.expect(")")
        return args

    def table(self):
        s = self.expect("{").start
        fields = []  # (kind, key, value, start): kind "pos" | "named" | "keyed"
        while not self.check("}"):
            fs = self.peek().start
            if self.peek().type == "name" and self.check("=", 1):
                n = self.next()
                self.next()
                fields.append(("named", n.value, self.expr(), fs))
            elif self.check("["):
                self.next()
                k = self.expr()
                self.expect("]")
                self.expect("=")
                fields.append(("keyed", k, self.expr(), fs))
            else:
                fields.append(("pos", None, self.expr(), fs))
            if not (self.accept(",") or self.accept(";")):
                break
        self.expect("}")
        return Node("Table", s, self.last_end(), fields=fields)


def parse(src):
    """(statements, comments) of a chunk. Raises LuaSyntaxError."""
    p = Parser(src)
    return p.chunk(), p.comments
