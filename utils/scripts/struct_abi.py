#!/usr/bin/env python3
"""The servertalk ABI check (docs/server/hot-patch-ops.md 4.2 item 4, slice D5-2a).

Two releases talk over servertalk when their version windows overlap (ServerOP_HsPeerHello, common/hs_peer_hello.h).
That is only safe when every struct in common/servertalk.h keeps its layout: structs only grow at the end, a field is
never moved, removed or retyped, and any change at all bumps SERVERTALK_VERSION. This tool checks that between two
commits.

It compiles a probe that includes common/servertalk.h at each commit (g++ -g, unused types kept), reads every struct
and class declared in that header, and the servertalk payloads declared elsewhere (struct_abi_rules.txt), from the DWARF (readelf --debug-dump=info): its size, and the offset, size and type
of each field (anonymous unions and structs flattened, bit-fields with their bit offset), and the ServerOP_ numbers
(#define lines). Then it compares the two and classifies each change:

  breaking  a struct removed or shrunk; a field moved, resized, retyped or removed; a ServerOP renumbered or its number
            reused by another name
  grown     fields added, every old field unchanged (also a struct that changed only its size)
  added     a new struct or ServerOP (old peers never see it)
  removed   a ServerOP gone (a peer of A may still send it)

The verdict, with A the older commit and B the newer:
  * A and B's windows do not overlap (B's SERVERTALK_MIN_PEER > A's SERVERTALK_VERSION, or A has no hello at all):
    B refuses A's processes at hello, so any change passes; the changes are listed.
  * they overlap: a breaking change fails; a grown struct fails unless B bumped SERVERTALK_VERSION; a removed
    ServerOP fails (design rule 3: it stays until min_peer passes it); a lower SERVERTALK_VERSION in B fails. Known
    grown structs (struct_abi_known.txt, struct name and its size in B) and known removed ServerOPs (name and
    "removed") are reported as known and do not fail.
  * frozen structs and ServerOPs (struct_abi_rules.txt: the login link, which is not version-gated because stock
    EQEmu worlds and loginservers send no hello, and ServerOP_HsPeerHello itself) never change at all, whatever the
    windows: any change to one fails, and the known file does not excuse it.

The rules file (struct_abi_rules.txt beside this script), one line each, tab separated, '#' starts a comment:
  payload <header> <struct>   a struct declared in that header (not servertalk.h) that a handler sends over
                              servertalk; the name may be a glob (ServerSharedTask*_Struct)
  frozen  <struct or ServerOP> <reason>

Usage:
  struct_abi.py A B                 compare (each a git ref, or a directory that holds common/servertalk.h)
  struct_abi.py compare A B         the same
  struct_abi.py layout A [--struct NAME ...] [--header PATH]
                                    the probe's JSON for one commit
  struct_abi.py content-layout [A] [--write FILE | --check FILE]
                                    the content layout hash (hot-patch-ops.md 4.5 item 1, slice D5-2b): the same probe
                                    over common/item_data.h and common/spdat.h, every field of EQ::ItemData and
                                    SPDat_Spell_Struct and of every struct they hold (offset, size, type), hashed
                                    (FNV-1a 64) into common/content_layout_hash.h. A defaults to this checkout.
                                    --write FILE writes the header; --check FILE exits 1 when FILE differs from it
Options:
  --repo DIR        the git repository for refs (default: the checkout this script is in)
  --include DIR     an extra include directory (repeatable). By default the first build/vcpkg_installed/*/include of
                    this checkout or of the main checkout (for a worktree) is used, for cereal, glm and fmt
  --cxx CXX         the compiler (default $CXX, else g++)
  --known FILE      the known grown structs and removed ServerOPs (default struct_abi_known.txt beside this script)
  --rules FILE      the payload and frozen lists (default struct_abi_rules.txt beside this script)
  --json            print the comparison as JSON
Exit codes: 0 passed, 1 failed, 2 the tool could not run (no compiler, a ref that does not exist, ...).
"""

import argparse
import fnmatch
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(os.path.dirname(SCRIPT_DIR))
DEFAULT_KNOWN = os.path.join(SCRIPT_DIR, "struct_abi_known.txt")
DEFAULT_RULES = os.path.join(SCRIPT_DIR, "struct_abi_rules.txt")
HEADER = "common/servertalk.h"

DIE = re.compile(r"^\s*<(\d+)><([0-9a-f]+)>: Abbrev Number: (\d+)(?: \((DW_TAG_\w+)\))?")
ATTR = re.compile(r"^\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s?(.*)$")
# newer readelf (and --wide) prints the attribute form first: "(strp) (offset: 0x1f): name", "(data1) 143"
FORM = re.compile(r"^\((?:strp|strx\d?|line_strp|string|data\d+|udata|sdata|ref\w*|flag\w*|sec_offset|exprloc|"
                  r"block\d*|implicit_const|addr\w*|GNU_\w+)\)\s*")
STRING_FORM = re.compile(r"^\((?:indirect (?:line )?string|alt indirect string|offset)[^)]*\):\s*")
REF = re.compile(r"<0x([0-9a-f]+)>")
PLUS_UCONST = re.compile(r"DW_OP_plus_uconst:\s*(\d+)")
FILE_TABLE_ROW = re.compile(r"^\s*(\d+)\s+(\d+)\s+\S+\s+\S+\s+(.+?)\s*$")
DIR_TABLE_ROW = re.compile(r"^\s*(\d+)\s+(.+?)\s*$")
DEFINE_INT = r"^\s*#\s*define\s+{}\s+(\d+)\b"
SERVEROP = re.compile(r"^\s*#\s*define\s+(ServerOP_\w+)\s+(0x[0-9A-Fa-f]+|\d+)\b", re.M)

RECORD_TAGS = ("DW_TAG_structure_type", "DW_TAG_class_type", "DW_TAG_union_type")

# The content layout hash (slice D5-2b): the structs whose bytes the content registry's segments hold, and the macro
# each one's size gets in the generated header.
CONTENT_HEADERS = ("common/item_data.h", "common/spdat.h")
CONTENT_ROOTS = (("EQ::ItemData", "ITEM"), ("SPDat_Spell_Struct", "SPELL"))
CONTENT_HEADER_OUT = "common/content_layout_hash.h"


class ToolError(Exception):
    pass


# ---------------------------------------------------------------------------------------------------------------
# DWARF (readelf text) parsing

class Die:
    __slots__ = ("offset", "tag", "attrs", "children", "parent")

    def __init__(self, offset, tag, parent):
        self.offset = offset
        self.tag = tag
        self.attrs = {}
        self.children = []
        self.parent = parent


def _attr_value(name, raw):
    raw = FORM.sub("", raw.strip())
    if name in ("DW_AT_name", "DW_AT_linkage_name"):
        return STRING_FORM.sub("", raw)
    if name in ("DW_AT_type", "DW_AT_sibling", "DW_AT_specification", "DW_AT_abstract_origin"):
        m = REF.search(raw)
        return int(m.group(1), 16) if m else None
    if name == "DW_AT_data_member_location":
        m = PLUS_UCONST.search(raw)
        if m:
            return int(m.group(1))
        try:
            return int(raw.split()[0], 0)
        except (ValueError, IndexError):
            return None
    if name in ("DW_AT_byte_size", "DW_AT_bit_size", "DW_AT_data_bit_offset", "DW_AT_bit_offset", "DW_AT_upper_bound",
                "DW_AT_count", "DW_AT_decl_file"):
        try:
            return int(raw.split()[0], 0)
        except (ValueError, IndexError):
            return None
    if name in ("DW_AT_declaration", "DW_AT_external", "DW_AT_artificial"):
        return True
    return raw


def parse_info(text):
    """Every DIE of the readelf --debug-dump=info text, by offset; the roots (compile units) in order."""
    dies = {}
    roots = []
    stack = []  # stack[d] = the last DIE at depth d
    current = None
    for line in text.splitlines():
        m = DIE.match(line)
        if m:
            depth, off, abbrev, tag = int(m.group(1)), int(m.group(2), 16), int(m.group(3)), m.group(4)
            del stack[depth:]
            if abbrev == 0 or tag is None:  # the end of a sibling list
                current = None
                continue
            parent = stack[depth - 1] if depth > 0 and len(stack) >= depth else None
            die = Die(off, tag, parent)
            dies[off] = die
            if parent is not None:
                parent.children.append(die)
            else:
                roots.append(die)
            stack.append(die)
            current = die
            continue
        if current is None:
            continue
        a = ATTR.match(line)
        if a:
            current.attrs[a.group(1)] = _attr_value(a.group(1), a.group(2))
    return dies, roots


def header_file_indexes(line_text, header_rel):
    """The line-table file numbers that name `header_rel` (e.g. common/servertalk.h), from readelf --debug-dump=line.
    DWARF 4: files are numbered from 1, directory 0 is the compile directory."""
    want_dir, want_name = os.path.split(header_rel)
    indexes = set()
    dirs = {}
    section = None
    for line in line_text.splitlines():
        if "The Directory Table" in line:
            section, dirs = "dirs", {}
            continue
        if "The File Name Table" in line:
            section = "files"
            continue
        if not line.strip():
            if section == "files":
                section = None
            continue
        if section == "dirs":
            m = DIR_TABLE_ROW.match(line)
            if m:
                dirs[int(m.group(1))] = m.group(2)
        elif section == "files":
            m = FILE_TABLE_ROW.match(line)
            if not m:
                continue
            entry, dir_index, name = int(m.group(1)), int(m.group(2)), m.group(3)
            full = os.path.join(dirs.get(dir_index, ""), name)
            norm = os.path.normpath(full).replace("\\", "/")
            if norm.endswith("/" + header_rel) or (os.path.basename(norm) == want_name and
                                                   norm.endswith("/" + want_dir + "/" + want_name)):
                indexes.add(entry)
    return indexes


class TypeNamer:
    def __init__(self, dies):
        self.dies = dies

    def size(self, ref, depth=0):
        die = self.dies.get(ref)
        if die is None or depth > 32:
            return None
        if "DW_AT_byte_size" in die.attrs:
            return die.attrs["DW_AT_byte_size"]
        if die.tag in ("DW_TAG_typedef", "DW_TAG_const_type", "DW_TAG_volatile_type"):
            return self.size(die.attrs.get("DW_AT_type"), depth + 1)
        if die.tag == "DW_TAG_array_type":
            elem = self.size(die.attrs.get("DW_AT_type"), depth + 1)
            n = 1
            for d in self._dims(die):
                if d is None:
                    return 0
                n *= d
            return None if elem is None else elem * n
        if die.tag in ("DW_TAG_pointer_type", "DW_TAG_reference_type", "DW_TAG_rvalue_reference_type"):
            return 8
        return None

    @staticmethod
    def _dims(die):
        out = []
        for c in die.children:
            if c.tag != "DW_TAG_subrange_type":
                continue
            if "DW_AT_count" in c.attrs:
                out.append(c.attrs["DW_AT_count"])
            elif "DW_AT_upper_bound" in c.attrs and isinstance(c.attrs["DW_AT_upper_bound"], int):
                out.append((c.attrs["DW_AT_upper_bound"] + 1) & 0xFFFFFFFFFFFFFFFF)  # x[0]: upper bound -1
            else:
                out.append(None)  # a flexible array member, char x[0] or x[]
        return out

    def name(self, ref, depth=0):
        if ref is None:
            return "void"
        die = self.dies.get(ref)
        if die is None or depth > 32:
            return "?"
        t, inner = die.tag, die.attrs.get("DW_AT_type")
        if t in ("DW_TAG_base_type", "DW_TAG_typedef", "DW_TAG_enumeration_type") + RECORD_TAGS:
            n = die.attrs.get("DW_AT_name")
            if n:
                return qualified(die)
            if t == "DW_TAG_enumeration_type":
                return "enum <anon>"
            return "{" + "; ".join(f"{f['type']} {f['name']}@{f['offset']}" for f in self.fields(die)) + "}"
        if t == "DW_TAG_const_type":
            return "const " + self.name(inner, depth + 1)
        if t == "DW_TAG_volatile_type":
            return "volatile " + self.name(inner, depth + 1)
        if t == "DW_TAG_pointer_type":
            return self.name(inner, depth + 1) + "*"
        if t == "DW_TAG_reference_type":
            return self.name(inner, depth + 1) + "&"
        if t == "DW_TAG_rvalue_reference_type":
            return self.name(inner, depth + 1) + "&&"
        if t == "DW_TAG_array_type":
            return self.name(inner, depth + 1) + "".join(f"[{'' if d is None else d}]" for d in self._dims(die))
        if t == "DW_TAG_subroutine_type":
            return "fn"
        if t == "DW_TAG_ptr_to_member_type":
            return "memberptr"
        return t.replace("DW_TAG_", "")

    def fields(self, record, base=0, prefix=""):
        """The data members of a struct, class or union: anonymous members flattened, statics left out."""
        out = []
        for c in record.children:
            if c.tag == "DW_TAG_inheritance":
                off = c.attrs.get("DW_AT_data_member_location", 0) or 0
                out.append({"name": prefix + "<base " + self.name(c.attrs.get("DW_AT_type")) + ">",
                            "offset": base + off, "size": self.size(c.attrs.get("DW_AT_type")),
                            "type": self.name(c.attrs.get("DW_AT_type"))})
                continue
            if c.tag != "DW_TAG_member" or c.attrs.get("DW_AT_declaration") or c.attrs.get("DW_AT_external"):
                continue
            off = c.attrs.get("DW_AT_data_member_location")
            bit_off = c.attrs.get("DW_AT_data_bit_offset")
            if off is None and bit_off is None and record.tag != "DW_TAG_union_type":
                continue  # a static member
            if off is None:
                off = 0 if bit_off is None else (bit_off // 8)
            tref = c.attrs.get("DW_AT_type")
            name = c.attrs.get("DW_AT_name")
            tdie = self.dies.get(tref)
            if not name and tdie is not None and tdie.tag in RECORD_TAGS and not tdie.attrs.get("DW_AT_name"):
                out.extend(self.fields(tdie, base + off, prefix))  # an anonymous union or struct
                continue
            f = {"name": prefix + (name or "<anon>"), "offset": base + off, "size": self.size(tref),
                 "type": self.name(tref)}
            if "DW_AT_bit_size" in c.attrs:
                f["bits"] = c.attrs["DW_AT_bit_size"]
                f["bit_offset"] = bit_off if bit_off is not None else c.attrs.get("DW_AT_bit_offset")
            out.append(f)
        return out


def qualified(die):
    parts = [die.attrs.get("DW_AT_name", "<anon>")]
    p = die.parent
    while p is not None and p.tag != "DW_TAG_compile_unit":
        if p.tag in ("DW_TAG_namespace",) + RECORD_TAGS:
            parts.append(p.attrs.get("DW_AT_name", "<anon>"))
        p = p.parent
    return "::".join(reversed(parts))


def layouts_from_dwarf(info_text, line_text, header_rel=HEADER, only=None, payloads=()):
    """{struct name: {"size": n, "fields": [...]}} for every complete struct, class or union declared in the header,
    and those declared in another header whose name matches one of its `payloads` [(header, glob)] (or only those
    named in `only`, declared anywhere). Typedef names of anonymous structs count as their names."""
    dies, _ = parse_info(info_text)
    files = header_file_indexes(line_text, header_rel)
    payload_files = [(header_file_indexes(line_text, h), pattern) for h, pattern in payloads]
    namer = TypeNamer(dies)
    out = {}

    def payload(die):
        name, decl = die.attrs.get("DW_AT_name"), die.attrs.get("DW_AT_decl_file")
        return any(decl in idx and fnmatch.fnmatchcase(name, pattern) for idx, pattern in payload_files)

    def take(name, die):
        if name in out or die.attrs.get("DW_AT_declaration") or "DW_AT_byte_size" not in die.attrs:
            return
        out[name] = {"size": die.attrs["DW_AT_byte_size"], "fields": namer.fields(die)}

    for die in dies.values():
        in_header = die.attrs.get("DW_AT_decl_file") in files
        if only is None and not in_header and die.attrs.get("DW_AT_name") and payload_files and \
                (die.tag in RECORD_TAGS or die.tag == "DW_TAG_typedef") and payload(die):
            in_header = True  # a payload named in the rules, declared in another header
        if die.tag in RECORD_TAGS and die.attrs.get("DW_AT_name"):
            name = qualified(die)
            if (only is None and in_header) or (only is not None and (name in only or die.attrs["DW_AT_name"] in only)):
                take(name if only is None or name in only else die.attrs["DW_AT_name"], die)
        elif die.tag == "DW_TAG_typedef" and die.attrs.get("DW_AT_name"):
            target = dies.get(die.attrs.get("DW_AT_type"))
            if target is not None and target.tag in RECORD_TAGS and not target.attrs.get("DW_AT_name"):
                name = qualified(die)
                if (only is None and in_header) or (only is not None and name in only):
                    take(name, target)
    return dict(sorted(out.items()))


def record_closure(info_text, roots):
    """{struct name: {"size": n, "fields": [...]}} for each named root struct (qualified name) and every named struct,
    class or union its fields hold, directly or through arrays, typedefs and const (pointers are not followed: a
    segment holds no pointer that is read). Raises ToolError for a root the probe does not define."""
    dies, _ = parse_info(info_text)
    namer = TypeNamer(dies)
    complete = {}
    for die in dies.values():
        if die.tag in RECORD_TAGS and die.attrs.get("DW_AT_name") and not die.attrs.get("DW_AT_declaration") \
                and "DW_AT_byte_size" in die.attrs:
            complete.setdefault(qualified(die), die)

    def record_of(ref, depth=0):
        die = dies.get(ref)
        while die is not None and depth < 32 and die.tag in ("DW_TAG_typedef", "DW_TAG_const_type",
                                                             "DW_TAG_volatile_type", "DW_TAG_array_type"):
            die = dies.get(die.attrs.get("DW_AT_type"))
            depth += 1
        if die is None or die.tag not in RECORD_TAGS:
            return None
        if die.attrs.get("DW_AT_declaration") and die.attrs.get("DW_AT_name"):
            return complete.get(qualified(die))
        return die

    out = {}
    todo = []
    for name in roots:
        die = complete.get(name)
        if die is None:
            raise ToolError(f"the probe defines no struct {name}")
        todo.append((name, die))
    while todo:
        name, die = todo.pop()
        if name in out:
            continue
        out[name] = {"size": die.attrs["DW_AT_byte_size"], "fields": namer.fields(die)}
        for c in die.children:
            if c.tag not in ("DW_TAG_member", "DW_TAG_inheritance") or c.attrs.get("DW_AT_external"):
                continue
            inner = record_of(c.attrs.get("DW_AT_type"))
            if inner is not None and inner.attrs.get("DW_AT_name"):
                todo.append((qualified(inner), inner))
            elif inner is not None:  # an anonymous struct or union: its named members' types
                for g in inner.children:
                    deeper = record_of(g.attrs.get("DW_AT_type")) if g.tag == "DW_TAG_member" else None
                    if deeper is not None and deeper.attrs.get("DW_AT_name"):
                        todo.append((qualified(deeper), deeper))
    return dict(sorted(out.items()))


def layout_text(layouts):
    """The canonical text the content layout hash is taken over: one line per struct, then one per field."""
    lines = []
    for name in sorted(layouts):
        lay = layouts[name]
        lines.append(f"struct {name} {lay['size']}")
        for f in lay["fields"]:
            lines.append(f"  {f['name']} {f['offset']} {f['size']} {f['type']} {f.get('bits', '-')} "
                         f"{f.get('bit_offset', '-')}")
    return "\n".join(lines) + "\n"


def fnv1a64(data):
    h = 0xcbf29ce484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def content_layout(layouts, roots=CONTENT_ROOTS):
    """{"hash": int, "sizes": {macro: size}, "structs": {name: (size, field count)}} for the closure's layouts."""
    return {
        "hash": fnv1a64(layout_text(layouts).encode("utf-8")),
        "sizes": {macro: layouts[name]["size"] for name, macro in roots},
        "structs": {name: (lay["size"], len(lay["fields"])) for name, lay in layouts.items()},
    }


def render_content_header(info):
    lines = [
        "// Generated by utils/scripts/struct_abi.py content-layout --write common/content_layout_hash.h: do not edit.",
        "// The content layout hash (docs/server/hot-patch-ops.md 4.5 item 1, slice D5-2b): FNV-1a 64 of the offset,",
        "// size and type of every field of the structs below, as g++ lays them out. hs::content::BuildHash adds it, so",
        "// a field moved or retyped without a size change still gives the segments another build hash. CI regenerates",
        "// this file and fails when it differs; after changing one of these structs, run the command above.",
        "//",
    ]
    for name, (size, count) in sorted(info["structs"].items()):
        lines.append(f"//   {name}: {size} bytes, {count} fields")
    lines += ["", "#pragma once", "", f"#define HS_CONTENT_LAYOUT_HASH 0x{info['hash']:016x}ULL"]
    for macro, size in info["sizes"].items():
        lines.append(f"#define HS_CONTENT_LAYOUT_{macro}_SIZE {size}")
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------------------------------------------
# Getting a commit's sources and compiling the probe

def run(cmd, **kw):
    try:
        return subprocess.run(cmd, check=True, capture_output=True, text=True, **kw).stdout
    except FileNotFoundError as e:
        raise ToolError(f"{cmd[0]} is not installed ({e})")
    except subprocess.CalledProcessError as e:
        raise ToolError(f"{' '.join(cmd[:3])}... failed:\n{(e.stderr or e.stdout or '').strip()[:4000]}")


def default_includes(repo):
    roots = [repo]
    try:
        common = run(["git", "-C", repo, "rev-parse", "--path-format=absolute", "--git-common-dir"]).strip()
        roots.append(os.path.dirname(common))
    except ToolError:
        pass
    d = os.path.abspath(repo)  # a worktree under <main>/.worktrees/ whose git folder is not reachable (a container)
    while os.path.dirname(d) != d:
        d = os.path.dirname(d)
        roots.append(d)
    for root in roots:
        found = sorted(glob.glob(os.path.join(root, "build", "vcpkg_installed", "*", "include")))
        found = [d for d in found if os.path.isdir(os.path.join(d, "cereal"))]
        if found:
            mysql = os.path.join(found[0], "mysql")  # common/shared_tasks.h (a payload header) reaches mysql.h
            return [found[0]] + ([mysql] if os.path.isdir(mysql) else [])
    return []


class Source:
    """A commit's tree (git archive of common/) or a directory, with its servertalk.h's numbers."""

    def __init__(self, spec, repo, tmp):
        self.spec = spec
        if os.path.isfile(os.path.join(spec, HEADER)):
            self.root = os.path.abspath(spec)
            self.label = self.root
            self.sha = None
        else:
            try:
                self.sha = run(["git", "-C", repo, "rev-parse", "--verify", spec + "^{commit}"]).strip()
            except ToolError:
                raise ToolError(f"[{spec}] is neither a directory with {HEADER} nor a commit of {repo}")
            self.root = os.path.join(tmp, self.sha)
            os.makedirs(self.root, exist_ok=True)
            archive = subprocess.Popen(["git", "-C", repo, "archive", self.sha, "common"], stdout=subprocess.PIPE)
            subprocess.run(["tar", "-x", "-C", self.root], stdin=archive.stdout, check=True)
            if archive.wait() != 0:
                raise ToolError(f"git archive {self.sha} common failed")
            self.label = f"{spec} ({self.sha[:12]})"
        with open(os.path.join(self.root, HEADER), encoding="utf-8", errors="replace") as f:
            self.text = f.read()
        self.version = define_int(self.text, "SERVERTALK_VERSION")
        self.min_peer = define_int(self.text, "SERVERTALK_MIN_PEER")
        self.serverops = {m.group(1): int(m.group(2), 0) for m in SERVEROP.finditer(self.text)}

    def probe(self, cxx, includes, tmp, header=HEADER, only=None, payloads=None):
        """`payloads` (load_rules()["payloads"]) adds the servertalk payloads declared in other headers; a payload
        header this commit does not have is left out (its structs then count as added or removed)."""
        payloads = [(h, pat) for h, pat in (payloads or []) if os.path.isfile(os.path.join(self.root, h))]
        extra = []
        for h, _ in payloads:
            if h != header and h not in extra:
                extra.append(h)
        work = tempfile.mkdtemp(dir=tmp)
        cpp = os.path.join(work, "struct_abi_probe.cpp")
        obj = os.path.join(work, "struct_abi_probe.o")
        with open(cpp, "w") as f:
            for h in [header] + extra:
                f.write(f'#include "{h}"\n')
        cmd = [cxx, "-std=c++20", "-c", "-g", "-gdwarf-4", "-O0", "-w", "-fno-eliminate-unused-debug-types",
               "-I", self.root] + [x for d in includes for x in ("-I", d)] + [cpp, "-o", obj]
        run(cmd)
        info = run(["readelf", "--wide", "--debug-dump=info", obj])
        lines = run(["readelf", "--wide", "--debug-dump=line", obj])
        layouts = layouts_from_dwarf(info, lines, header, only, payloads)
        if not layouts:
            raise ToolError(f"the probe of {self.label} found no struct of {header}: is readelf's format new?")
        return layouts


def probe_records(src, cxx, includes, tmp, headers, roots):
    """record_closure over a probe that includes `headers` of the source."""
    work = tempfile.mkdtemp(dir=tmp)
    cpp = os.path.join(work, "content_layout_probe.cpp")
    obj = os.path.join(work, "content_layout_probe.o")
    with open(cpp, "w") as f:
        for h in headers:
            if not os.path.isfile(os.path.join(src.root, h)):
                raise ToolError(f"{src.label} has no {h}")
            f.write(f'#include "{h}"\n')
    run([cxx, "-std=c++20", "-c", "-g", "-gdwarf-4", "-O0", "-w", "-fno-eliminate-unused-debug-types",
         "-I", src.root] + [x for d in includes for x in ("-I", d)] + [cpp, "-o", obj])
    return record_closure(run(["readelf", "--wide", "--debug-dump=info", obj]), roots)


def define_int(text, name):
    m = re.search(DEFINE_INT.format(name), text, re.M)
    return int(m.group(1)) if m else 0


# ---------------------------------------------------------------------------------------------------------------
# Comparing

def load_known(path):
    """{struct: {size: reason}} from lines `name<TAB>size<TAB>reason`, and {ServerOP: {"removed": reason}} from lines
    `ServerOP_name<TAB>removed<TAB>reason`; '#' starts a comment."""
    known = {}
    if not path or not os.path.exists(path):
        return known
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) < 2:
                raise ToolError(f"{path}: [{line}] is not name<TAB>size<TAB>reason")
            key = parts[1].strip()
            if key != "removed":
                try:
                    key = int(key)
                except ValueError:
                    raise ToolError(f"{path}: [{line}]: the second column is a size or \"removed\"")
            known.setdefault(parts[0].strip(), {})[key] = parts[2].strip() if len(parts) > 2 else ""
    return known


def load_rules(path):
    """{"payloads": [(header, struct glob), ...], "frozen": {name: reason}} from the rules file."""
    rules = {"payloads": [], "frozen": {}}
    if not path or not os.path.exists(path):
        return rules
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            parts = [x.strip() for x in line.split("\t")]
            if parts[0] == "payload" and len(parts) >= 3 and parts[1] and parts[2]:
                rules["payloads"].append((parts[1], parts[2]))
            elif parts[0] == "frozen" and len(parts) >= 2:
                rules["frozen"][parts[1]] = parts[2] if len(parts) > 2 else ""
            else:
                raise ToolError(f"{path}: [{line}] is not payload<TAB>header<TAB>struct or frozen<TAB>name<TAB>reason")
    return rules


def field_key(f):
    return (f["offset"], f["size"], f["type"], f.get("bits"), f.get("bit_offset"))


def compare_struct(name, a, b):
    """(kind, [details]) for one struct present in both: None, 'grown' or 'breaking'."""
    details = []
    breaking = False
    a_fields = {f["name"]: f for f in a["fields"]}
    b_fields = {f["name"]: f for f in b["fields"]}
    for fname, fa in a_fields.items():
        fb = b_fields.get(fname)
        if fb is None:
            details.append(f"field {fname} removed (was {fa['type']} at {fa['offset']})")
            breaking = True
        elif field_key(fa) != field_key(fb):
            what = []
            if fa["offset"] != fb["offset"] or fa.get("bit_offset") != fb.get("bit_offset"):
                what.append(f"moved {fa['offset']} -> {fb['offset']}")
            if fa["size"] != fb["size"] or fa.get("bits") != fb.get("bits"):
                what.append(f"size {fa['size']} -> {fb['size']}")
            if fa["type"] != fb["type"]:
                what.append(f"type {fa['type']} -> {fb['type']}")
            details.append(f"field {fname}: " + ", ".join(what))
            breaking = True
    added = [f for n, f in b_fields.items() if n not in a_fields]
    for f in added:
        where = "" if f["offset"] >= a["size"] else f" (inside the old size {a['size']})"
        details.append(f"field {f['name']} added: {f['type']} at {f['offset']}{where}")
    if b["size"] < a["size"]:
        details.append(f"size {a['size']} -> {b['size']} (shrank)")
        breaking = True
    elif b["size"] != a["size"]:
        details.append(f"size {a['size']} -> {b['size']}")
    if breaking:
        return "breaking", details
    if details:
        return "grown", details
    return None, []


def compare(a, b, known, frozen=None, payloads=None):
    """The report: a dict with the changes, the windows and the verdict. `frozen`: {struct or ServerOP: reason};
    `payloads`: the rules' [(header, glob)], each of which must match a struct of A or B."""
    frozen = frozen or {}
    changes = []
    for name in sorted(set(a["structs"]) | set(b["structs"])):
        sa, sb = a["structs"].get(name), b["structs"].get(name)
        if sb is None:
            changes.append({"struct": name, "kind": "breaking", "details": ["struct removed"]})
        elif sa is None:
            changes.append({"struct": name, "kind": "added", "details": [f"new struct, {sb['size']} bytes"]})
        else:
            kind, details = compare_struct(name, sa, sb)
            if kind:
                c = {"struct": name, "kind": kind, "details": details}
                reason = known.get(name, {}).get(sb["size"])
                if kind == "grown" and reason is not None:
                    c["known"] = reason
                changes.append(c)
    ops = []
    a_by_value = {}
    for n, v in a["serverops"].items():
        a_by_value.setdefault(v, set()).add(n)
    for n in sorted(set(a["serverops"]) | set(b["serverops"])):
        va, vb = a["serverops"].get(n), b["serverops"].get(n)
        if va is not None and vb is not None and va != vb:
            ops.append({"serverop": n, "kind": "breaking", "details": [f"renumbered {va:#06x} -> {vb:#06x}"]})
        elif va is None:
            olds = a_by_value.get(vb, set()) - set(b["serverops"])
            if olds:
                ops.append({"serverop": n, "kind": "breaking",
                            "details": [f"{vb:#06x} was {', '.join(sorted(olds))}, which is gone: number reused"]})
            else:
                ops.append({"serverop": n, "kind": "added", "details": [f"{vb:#06x}"]})
        elif vb is None:
            c = {"serverop": n, "kind": "removed", "details": [f"was {va:#06x}"]}
            reason = known.get(n, {}).get("removed")
            if reason is not None:
                c["known"] = reason
            ops.append(c)

    overlap = (a["version"] > 0 and b["version"] > 0 and b["min_peer"] <= a["version"] and a["min_peer"] <= b["version"])
    bumped = b["version"] > a["version"]
    failures = []
    if overlap:
        if b["version"] < a["version"]:
            failures.append(f"SERVERTALK_VERSION went down: {a['version']} -> {b['version']}")
        for c in changes + ops:
            what = c.get("struct") or c.get("serverop")
            if c["kind"] == "breaking":
                failures.append(f"{what}: breaking change while the two windows overlap ({'; '.join(c['details'])})")
            elif c["kind"] == "grown" and "known" not in c and not bumped:
                failures.append(f"{what}: changed without a SERVERTALK_VERSION bump ({'; '.join(c['details'])})")
            elif c["kind"] == "removed" and "known" not in c:
                failures.append(f"{what}: removed while the two windows overlap; a peer of A may still send it, so it "
                                f"stays until SERVERTALK_MIN_PEER passes A ({'; '.join(c['details'])})")
    for c in changes + ops:
        what = c.get("struct") or c.get("serverop")
        if what in frozen and c["kind"] != "added":
            c["frozen"] = frozen[what]
            failures.append(f"{what}: frozen ({frozen[what]}), so it never changes, whatever the windows "
                            f"({c['kind']}: {'; '.join(c['details'])})")
    present = set(a["structs"]) | set(b["structs"]) | set(a["serverops"]) | set(b["serverops"])
    for name in sorted(set(frozen) - present):
        failures.append(f"{name}: frozen in the rules, but neither commit has it (a typo, or the rules are stale)")
    names = set(a["structs"]) | set(b["structs"])
    for header, pattern in payloads or []:
        if not any(fnmatch.fnmatchcase(n, pattern) for n in names):
            failures.append(f"payload {pattern} of {header} in the rules matches no struct of either commit")
    return {
        "a": {"label": a["label"], "servertalk": a["version"], "min_peer": a["min_peer"], "structs": len(a["structs"])},
        "b": {"label": b["label"], "servertalk": b["version"], "min_peer": b["min_peer"], "structs": len(b["structs"])},
        "overlap": overlap,
        "bumped": bumped,
        "structs": changes,
        "serverops": ops,
        "failures": failures,
        "passed": not failures,
    }


def describe(report):
    a, b = report["a"], report["b"]
    win = lambda s: f"[{s['min_peer']},{s['servertalk']}]" if s["servertalk"] else "none (no hello: servertalk 0)"
    lines = [f"A {a['label']}: window {win(a)}, {a['structs']} structs",
             f"B {b['label']}: window {win(b)}, {b['structs']} structs"]
    if report["overlap"]:
        lines.append("The windows overlap: A and B processes talk to each other, so B must read A's structs.")
    else:
        lines.append("The windows do not overlap: B refuses A's processes at the hello, so any change is allowed.")
    for c in report["structs"]:
        tag = ("known grown" if "known" in c else c["kind"]) + (" FROZEN" if "frozen" in c else "")
        lines.append(f"  {tag:<11} {c['struct']}: {'; '.join(c['details'])}"
                     + (f"  [{c['known']}]" if "known" in c else ""))
    for c in report["serverops"]:
        tag = ("known removed" if "known" in c else c["kind"]) + (" FROZEN" if "frozen" in c else "")
        lines.append(f"  {tag:<11} {c['serverop']}: {'; '.join(c['details'])}"
                     + (f"  [{c['known']}]" if "known" in c else ""))
    if not report["structs"] and not report["serverops"]:
        lines.append("  no struct or ServerOP changed")
    for f in report["failures"]:
        lines.append("FAIL: " + f)
    lines.append("PASSED" if report["passed"] else "FAILED")
    return "\n".join(lines)


def snapshot(src, cxx, includes, tmp, rules=None):
    return {"label": src.label, "version": src.version, "min_peer": src.min_peer, "serverops": src.serverops,
            "structs": src.probe(cxx, includes, tmp, payloads=(rules or {}).get("payloads"))}


def content_layout_main(args, includes, tmp):
    roots = CONTENT_ROOTS
    if args.roots:
        roots = tuple(tuple(r.split("=", 1)) if "=" in r else (r, r.upper()) for r in args.roots)
    headers = tuple(args.headers) if args.headers else CONTENT_HEADERS
    src = Source(args.a, args.repo, tmp)
    layouts = probe_records(src, args.cxx, includes, tmp, headers, [name for name, _ in roots])
    text = render_content_header(content_layout(layouts, roots))
    if args.write:
        with open(args.write, "w", encoding="utf-8") as f:
            f.write(text)
        print(f"wrote {args.write}")
        return 0
    if args.check:
        try:
            with open(args.check, encoding="utf-8") as f:
                have = f.read()
        except OSError as e:
            have = f"(unreadable: {e})"
        if have != text:
            print(f"FAIL: {args.check} is not the content layout of {src.label}. A content struct changed (or the file "
                  f"was edited): run utils/scripts/struct_abi.py content-layout --write {CONTENT_HEADER_OUT} and commit "
                  f"it. Expected:\n{text}")
            return 1
        print(f"{args.check} matches the content layout of {src.label}")
        return 0
    sys.stdout.write(text)
    return 0


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] not in ("compare", "layout", "content-layout", "-h", "--help"):
        argv.insert(0, "compare")
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    for name in ("compare", "layout"):
        s = sub.add_parser(name)
        s.add_argument("a")
        if name == "compare":
            s.add_argument("b")
            s.add_argument("--known", default=DEFAULT_KNOWN)
            s.add_argument("--rules", default=DEFAULT_RULES)
            s.add_argument("--json", action="store_true")
        else:
            s.add_argument("--struct", action="append", dest="structs")
            s.add_argument("--header", default=HEADER)
        s.add_argument("--repo", default=REPO_ROOT)
        s.add_argument("--include", action="append", default=[])
        s.add_argument("--cxx", default=os.environ.get("CXX") or "g++")
    s = sub.add_parser("content-layout")
    s.add_argument("a", nargs="?", default=REPO_ROOT)
    out = s.add_mutually_exclusive_group()
    out.add_argument("--write", metavar="FILE")
    out.add_argument("--check", metavar="FILE")
    s.add_argument("--header", action="append", dest="headers", help="(tests) a header to probe instead of the defaults")
    s.add_argument("--root", action="append", dest="roots", help="(tests) NAME=MACRO, a root struct instead of the defaults")
    s.add_argument("--repo", default=REPO_ROOT)
    s.add_argument("--include", action="append", default=[])
    s.add_argument("--cxx", default=os.environ.get("CXX") or "g++")
    args = p.parse_args(argv)

    tmp = tempfile.mkdtemp(prefix="struct_abi_")
    try:
        includes = args.include or default_includes(args.repo)
        if not includes:
            raise ToolError("no vcpkg include directory (build/vcpkg_installed/*/include) found; pass --include")
        if args.cmd == "content-layout":
            return content_layout_main(args, includes, tmp)
        if args.cmd == "layout":
            src = Source(args.a, args.repo, tmp)
            only = set(args.structs) if args.structs else None
            print(json.dumps(src.probe(args.cxx, includes, tmp, args.header, only), indent=1, sort_keys=True))
            return 0
        known = load_known(args.known)
        rules = load_rules(args.rules)
        a = snapshot(Source(args.a, args.repo, tmp), args.cxx, includes, tmp, rules)
        b = snapshot(Source(args.b, args.repo, tmp), args.cxx, includes, tmp, rules)
        report = compare(a, b, known, rules["frozen"], rules["payloads"])
        print(json.dumps(report, indent=1) if args.json else describe(report))
        return 0 if report["passed"] else 1
    except ToolError as e:
        print(f"struct_abi: {e}", file=sys.stderr)
        return 2
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
