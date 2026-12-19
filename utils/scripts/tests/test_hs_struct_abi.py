"""Tests for utils/scripts/struct_abi.py (hot-patch-ops.md 4.2, slice D5-2a).

Run: python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'

The compare rules run on hand-made layouts. The probe (g++ and readelf on a small servertalk.h in a temporary folder)
runs when both tools are installed: plain fields, an anonymous union, a bit-field, a flexible array, a typedef of an
anonymous struct, a struct from another header (left out unless the rules name it as a payload), and the whole
command line between two folders.
"""

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

SCRIPT_PATH = Path(__file__).parents[1] / "struct_abi.py"
SPEC = importlib.util.spec_from_file_location("struct_abi", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
SA = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = SA
SPEC.loader.exec_module(SA)


def field(name, offset, size, type_):
    return {"name": name, "offset": offset, "size": size, "type": type_}


def snap(version, min_peer, structs, ops=None, label="x"):
    return {"label": label, "version": version, "min_peer": min_peer, "structs": structs,
            "serverops": ops or {}}


BASE = {
    "A_Struct": {"size": 8, "fields": [field("a", 0, 4, "uint32"), field("b", 4, 4, "uint32")]},
    "B_Struct": {"size": 4, "fields": [field("x", 0, 4, "uint32")]},
}
GROWN = {
    "A_Struct": {"size": 12, "fields": BASE["A_Struct"]["fields"] + [field("c", 8, 4, "uint32")]},
    "B_Struct": BASE["B_Struct"],
}


class CompareTest(unittest.TestCase):
    def test_same(self):
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, BASE), {})
        self.assertTrue(r["passed"])
        self.assertTrue(r["overlap"])
        self.assertEqual(r["structs"], [])

    def test_grown_without_bump_fails(self):
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, GROWN), {})
        self.assertFalse(r["passed"])
        self.assertEqual(r["structs"][0]["kind"], "grown")
        self.assertIn("without a SERVERTALK_VERSION bump", r["failures"][0])

    def test_grown_with_bump_passes(self):
        r = SA.compare(snap(1, 1, BASE), snap(2, 1, GROWN), {})
        self.assertTrue(r["passed"])
        self.assertTrue(r["overlap"])
        self.assertTrue(r["bumped"])

    def test_known_grown(self):
        known = {"A_Struct": {12: "a reason"}}
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, GROWN), known)
        self.assertTrue(r["passed"])
        self.assertEqual(r["structs"][0]["known"], "a reason")
        # an entry covers one size only
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, GROWN), {"A_Struct": {16: "older"}})
        self.assertFalse(r["passed"])

    def test_breaking(self):
        moved = {"A_Struct": {"size": 8, "fields": [field("b", 0, 4, "uint32"), field("a", 4, 4, "uint32")]},
                 "B_Struct": BASE["B_Struct"]}
        r = SA.compare(snap(1, 1, BASE), snap(2, 1, moved), {})  # a bump does not excuse it while overlapping
        self.assertFalse(r["passed"])
        self.assertEqual(r["structs"][0]["kind"], "breaking")
        self.assertIn("moved 0 -> 4", " ".join(r["structs"][0]["details"]))

        shrunk = {"A_Struct": {"size": 4, "fields": [field("a", 0, 4, "uint32")]}, "B_Struct": BASE["B_Struct"]}
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, shrunk), {})
        self.assertFalse(r["passed"])
        details = " ".join(r["structs"][0]["details"])
        self.assertIn("field b removed", details)
        self.assertIn("shrank", details)

        retyped = {"A_Struct": {"size": 8, "fields": [field("a", 0, 4, "int32"), field("b", 4, 4, "uint32")]},
                   "B_Struct": BASE["B_Struct"]}
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, retyped), {})
        self.assertFalse(r["passed"])
        self.assertIn("type uint32 -> int32", " ".join(r["structs"][0]["details"]))

        removed = {"A_Struct": BASE["A_Struct"]}
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, removed), {})
        self.assertFalse(r["passed"])
        self.assertEqual(r["structs"][0]["details"], ["struct removed"])

    def test_no_overlap_allows_anything(self):
        shrunk = {"A_Struct": {"size": 4, "fields": [field("a", 0, 4, "uint32")]}}
        r = SA.compare(snap(1, 1, BASE), snap(3, 2, shrunk), {})
        self.assertFalse(r["overlap"])
        self.assertTrue(r["passed"])
        self.assertEqual(len(r["structs"]), 2)  # still listed
        # a commit before the hello (no SERVERTALK_VERSION: 0) never overlaps
        r = SA.compare(snap(0, 0, BASE), snap(1, 1, shrunk), {})
        self.assertFalse(r["overlap"])
        self.assertTrue(r["passed"])

    def test_version_down_fails(self):
        r = SA.compare(snap(2, 1, BASE), snap(1, 1, BASE), {})
        self.assertTrue(r["overlap"])
        self.assertFalse(r["passed"])
        self.assertIn("went down", r["failures"][0])

    def test_added_struct_passes(self):
        more = dict(BASE, C_Struct={"size": 4, "fields": [field("z", 0, 4, "uint32")]})
        r = SA.compare(snap(1, 1, BASE), snap(1, 1, more), {})
        self.assertTrue(r["passed"])
        self.assertEqual(r["structs"][0]["kind"], "added")

    def test_serverops(self):
        a = snap(1, 1, BASE, {"ServerOP_A": 0x10, "ServerOP_B": 0x11})
        r = SA.compare(a, snap(1, 1, BASE, {"ServerOP_A": 0x10, "ServerOP_B": 0x11, "ServerOP_C": 0x12}), {})
        self.assertTrue(r["passed"])
        self.assertEqual(r["serverops"][0]["kind"], "added")
        r = SA.compare(a, snap(1, 1, BASE, {"ServerOP_A": 0x10, "ServerOP_B": 0x13}), {})
        self.assertFalse(r["passed"])
        self.assertIn("renumbered", r["failures"][0])
        r = SA.compare(a, snap(1, 1, BASE, {"ServerOP_A": 0x10, "ServerOP_New": 0x11}), {})
        self.assertFalse(r["passed"])
        self.assertTrue(any("number reused" in f for f in r["failures"]), r["failures"])  # and B removed

    def test_removed_serverop(self):
        a = snap(1, 1, BASE, {"ServerOP_A": 0x10, "ServerOP_B": 0x11})
        gone = snap(2, 1, BASE, {"ServerOP_A": 0x10})
        # design rule 3: kept until min_peer passes it, so removing it while the windows overlap fails, bump or not
        r = SA.compare(a, gone, {})
        self.assertTrue(r["overlap"])
        self.assertFalse(r["passed"])
        self.assertEqual(r["serverops"][0]["kind"], "removed")
        self.assertIn("ServerOP_B: removed while the two windows overlap", r["failures"][0])
        # a known removal passes, and says so
        r = SA.compare(a, gone, {"ServerOP_B": {"removed": "unused since stock"}})
        self.assertTrue(r["passed"])
        self.assertIn("known removed ServerOP_B", SA.describe(r))
        # once min_peer passes A, it may go
        r = SA.compare(a, snap(3, 2, BASE, {"ServerOP_A": 0x10}), {})
        self.assertFalse(r["overlap"])
        self.assertTrue(r["passed"])

    def test_frozen(self):
        frozen = {"A_Struct": "login link", "ServerOP_A": "login link"}
        a = snap(1, 1, BASE, {"ServerOP_A": 0x10})
        # a frozen struct may not grow, even with a bump, a known entry, or windows that do not overlap
        for b, known in ((snap(2, 1, GROWN, {"ServerOP_A": 0x10}), {}),
                         (snap(1, 1, GROWN, {"ServerOP_A": 0x10}), {"A_Struct": {12: "excuse"}}),
                         (snap(3, 2, GROWN, {"ServerOP_A": 0x10}), {})):
            r = SA.compare(a, b, known, frozen)
            self.assertFalse(r["passed"], r)
            self.assertTrue(any("A_Struct: frozen (login link)" in f for f in r["failures"]), r["failures"])
            self.assertIn("FROZEN", SA.describe(r))
        # nor a frozen ServerOP be renumbered across releases that do not overlap
        r = SA.compare(a, snap(3, 2, BASE, {"ServerOP_A": 0x20}), {}, frozen)
        self.assertFalse(r["passed"])
        self.assertIn("ServerOP_A: frozen", r["failures"][0])
        # unchanged frozen names pass; other structs are judged as usual
        r = SA.compare(a, snap(1, 1, BASE, {"ServerOP_A": 0x10}), {}, frozen)
        self.assertTrue(r["passed"])
        # a frozen name neither commit has is a stale rule
        r = SA.compare(a, a, {}, {"No_Such_Struct": "typo"})
        self.assertFalse(r["passed"])
        self.assertIn("neither commit has it", r["failures"][0])
        # so is a payload rule that matches nothing
        r = SA.compare(a, a, {}, {}, [("common/x.h", "A_*"), ("common/x.h", "Nope_*")])
        self.assertEqual(r["failures"], ["payload Nope_* of common/x.h in the rules matches no struct of either commit"])

    def test_rules_file(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "rules.txt")
            Path(p).write_text("# c\npayload\tcommon/a.h\tA*_Struct\npayload\tcommon/b.h\tX_Struct\nfrozen\tY_Struct\tlogin\n")
            r = SA.load_rules(p)
            self.assertEqual(r, {"payloads": [("common/a.h", "A*_Struct"), ("common/b.h", "X_Struct")],
                                 "frozen": {"Y_Struct": "login"}})
            Path(p).write_text("nonsense\n")
            with self.assertRaises(SA.ToolError):
                SA.load_rules(p)
            Path(p).write_text("X_Struct\tremoved\twhy\nY_Struct\tbig\twhy\n")
            with self.assertRaises(SA.ToolError):
                SA.load_known(p)
        # the checked-in rules read: the shared task payloads, the login link frozen, the hello frozen
        r = SA.load_rules(SA.DEFAULT_RULES)
        self.assertIn(("common/shared_tasks.h", "ServerSharedTask*_Struct"), r["payloads"])
        self.assertIn(("common/eq_packet_structs.h", "GroupInvite_Struct"), r["payloads"])
        self.assertIn("ServerOP_HsPeerHello", r["frozen"])
        self.assertIn("LoginserverNewWorldRequest", r["frozen"])
        self.assertIn("ServerOP_UsertoWorldReq", r["frozen"])

    def test_describe(self):
        text = SA.describe(SA.compare(snap(0, 0, BASE, label="old"), snap(1, 1, GROWN, label="new"),
                                      {"A_Struct": {12: "why"}}))
        self.assertIn("window none (no hello: servertalk 0)", text)
        self.assertIn("known grown A_Struct", text)
        self.assertTrue(text.endswith("PASSED"))

    def test_known_file(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "known.txt")
            Path(p).write_text("# comment\n\nX_Struct\t143\tC5-1 grew it\nX_Struct\t150\tlater\n")
            k = SA.load_known(p)
            self.assertEqual(k, {"X_Struct": {143: "C5-1 grew it", 150: "later"}})
            Path(p).write_text("bad line\n")
            with self.assertRaises(SA.ToolError):
                SA.load_known(p)
        # the checked-in file reads, and lists C5-1's grown struct (step5-plan.md 1.3)
        self.assertIn("ServerZoneIncomingClient_Struct", SA.load_known(SA.DEFAULT_KNOWN))


HEADER = """#pragma once
#include "common/other.h"
#include <cstdint>
#define SERVERTALK_VERSION {version}
#define SERVERTALK_MIN_PEER 1
#define ServerOP_First 0x0001
#define ServerOP_Second 0x47B4 // a comment
#pragma pack(1)
struct Plain_Struct {{
\tuint32_t a;
\tuint16_t b;
\tchar name[16];
{extra}}};
struct Union_Struct {{
\tchar from[4];
\tunion {{
\t\tchar to[8];
\t\tuint32_t group;
\t}};
\tuint8_t flag : 1;
\tuint8_t rest : 7;
\tchar message[0];
}};
typedef struct {{
\tuint64_t id;
}} Typedef_Struct;
#pragma pack()
"""


@unittest.skipUnless(shutil.which("g++") and shutil.which("readelf"), "needs g++ and readelf")
class ProbeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.inc = os.path.join(self.tmp.name, "inc")
        os.makedirs(self.inc)

    def tearDown(self):
        self.tmp.cleanup()

    def tree(self, name, version=1, extra=""):
        root = os.path.join(self.tmp.name, name)
        os.makedirs(os.path.join(root, "common"))
        Path(root, "common/servertalk.h").write_text(HEADER.format(version=version, extra=extra))
        Path(root, "common/other.h").write_text("#pragma once\nstruct Elsewhere_Struct { int x; };\n")
        return root

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = SA.main(argv)
        return rc, out.getvalue(), err.getvalue()

    def test_probe(self):
        root = self.tree("a")
        src = SA.Source(root, SA.REPO_ROOT, self.tmp.name)
        self.assertEqual((src.version, src.min_peer), (1, 1))
        self.assertEqual(src.serverops, {"ServerOP_First": 1, "ServerOP_Second": 0x47B4})
        lay = src.probe("g++", [self.inc], self.tmp.name)
        self.assertEqual(set(lay), {"Plain_Struct", "Union_Struct", "Typedef_Struct"})  # not Elsewhere_Struct
        self.assertEqual(lay["Plain_Struct"]["size"], 22)
        self.assertEqual([(f["name"], f["offset"], f["size"]) for f in lay["Plain_Struct"]["fields"]],
                         [("a", 0, 4), ("b", 4, 2), ("name", 6, 16)])
        self.assertEqual(lay["Plain_Struct"]["fields"][2]["type"], "char[16]")
        u = {f["name"]: f for f in lay["Union_Struct"]["fields"]}
        self.assertEqual(u["to"]["offset"], 4)       # the anonymous union, flattened
        self.assertEqual(u["group"]["offset"], 4)
        self.assertEqual(u["flag"]["bits"], 1)       # a bit-field
        self.assertEqual(u["rest"]["bits"], 7)
        self.assertEqual(u["message"]["offset"], 13)  # the flexible array
        self.assertEqual(u["message"]["size"], 0)
        self.assertEqual(lay["Typedef_Struct"]["size"], 8)

    def test_probe_payloads(self):
        root = self.tree("a")
        Path(root, "common/third.h").write_text(
            "#pragma once\nstruct Third_Struct { short y; };\nstruct Third_Other_Struct { int w; };\nstruct Fourth { int z; };\n")
        src = SA.Source(root, SA.REPO_ROOT, self.tmp.name)
        payloads = [("common/third.h", "Third*_Struct"), ("common/missing.h", "*"), ("common/other.h", "Elsewhere_Struct"),
                    ("common/third.h", "Elsewhere_Struct")]
        lay = src.probe("g++", [self.inc], self.tmp.name, payloads=payloads)
        # a named payload from another header, a glob over one; a header the commit lacks is skipped; a name matches
        # only in the header the rule gives (Fourth is left out)
        self.assertEqual(set(lay), {"Elsewhere_Struct", "Third_Struct", "Third_Other_Struct", "Plain_Struct",
                                    "Union_Struct", "Typedef_Struct"})
        self.assertEqual(lay["Elsewhere_Struct"]["size"], 4)
        self.assertEqual(lay["Third_Struct"]["size"], 2)

    def test_cli_payload_change(self):
        # a payload declared outside servertalk.h that grows without a bump fails like a servertalk.h struct
        a = self.tree("a")
        b = self.tree("b")
        Path(b, "common/other.h").write_text("#pragma once\nstruct Elsewhere_Struct { int x; int more; };\n")
        known = os.path.join(self.tmp.name, "known.txt")
        Path(known).write_text("")
        rules = os.path.join(self.tmp.name, "rules.txt")
        Path(rules).write_text("payload\tcommon/other.h\tElsewhere_Struct\n")
        rc, out, _ = self.run_main([a, b, "--include", self.inc, "--known", known, "--rules", rules])
        self.assertEqual(rc, 1, out)
        self.assertIn("Elsewhere_Struct: changed without a SERVERTALK_VERSION bump", out)
        empty = os.path.join(self.tmp.name, "empty.txt")
        Path(empty).write_text("")
        rc, out, _ = self.run_main([a, b, "--include", self.inc, "--known", known, "--rules", empty])
        self.assertEqual(rc, 0, out)  # without the rule it is not looked at

    def test_cli(self):
        a = self.tree("a")
        b = self.tree("b", version=1, extra="\tuint32_t more;\n")  # Plain_Struct grows at its end, no bump
        c = self.tree("c", version=2, extra="\tuint32_t more;\n")  # the same with a bump
        d = self.tree("d", version=2, extra="\tuint32_t more;\n")
        Path(d, "common/servertalk.h").write_text(
            Path(d, "common/servertalk.h").read_text().replace("char name[16]", "char name[20]"))
        known = os.path.join(self.tmp.name, "known.txt")
        Path(known).write_text("")
        rules = os.path.join(self.tmp.name, "rules.txt")
        Path(rules).write_text("")
        rc, out, _ = self.run_main([a, b, "--include", self.inc, "--known", known, "--rules", rules])
        self.assertEqual(rc, 1, out)
        self.assertIn("Plain_Struct", out)
        rc, out, _ = self.run_main(["compare", a, c, "--include", self.inc, "--known", known, "--rules", rules])
        self.assertEqual(rc, 0, out)
        rc, out, _ = self.run_main([a, d, "--include", self.inc, "--known", known, "--rules", rules])  # a field resized: breaking
        self.assertEqual(rc, 1, out)
        self.assertIn("breaking", out)
        rc, out, _ = self.run_main([a, a, "--include", self.inc, "--known", known, "--rules", rules])
        self.assertEqual(rc, 0, out)
        self.assertIn("no struct or ServerOP changed", out)
        rc, out, _ = self.run_main(["layout", a, "--include", self.inc, "--struct", "Plain_Struct"])
        self.assertEqual(rc, 0)
        self.assertIn('"Plain_Struct"', out)
        self.assertNotIn('"Union_Struct"', out)
        rc, _, err = self.run_main([a, "no-such-ref-xyz", "--include", self.inc, "--known", known, "--rules", rules])
        self.assertEqual(rc, 2)
        self.assertIn("neither a directory", err)


CONTENT_HEADER = """#pragma once
#include <stdint.h>
namespace EQ {{ namespace item {{
struct Effect_Struct {{ int16_t effect; uint8_t type; uint8_t level; }};
}}
struct ItemData {{
{item}
\tEQ::item::Effect_Struct click;
}};
}}
struct Spell_Struct {{ int32_t id; float range; char name[64]; }};
"""


@unittest.skipUnless(shutil.which("g++") and shutil.which("readelf"), "needs g++ and readelf")
class ContentLayoutTest(unittest.TestCase):
    """The content layout hash (hot-patch-ops.md 4.5 item 1, slice D5-2b)."""

    ROOTS = ["EQ::ItemData=ITEM", "Spell_Struct=SPELL"]

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.inc = os.path.join(self.tmp.name, "inc")
        os.makedirs(self.inc)

    def tearDown(self):
        self.tmp.cleanup()

    def tree(self, name, item="\tuint32_t id;\n\tint32_t hp;\n", effect=None):
        root = os.path.join(self.tmp.name, name)
        os.makedirs(os.path.join(root, "common"))
        Path(root, "common/servertalk.h").write_text("#pragma once\n#define SERVERTALK_VERSION 1\n")
        text = CONTENT_HEADER.format(item=item)
        if effect:
            text = text.replace("int16_t effect; uint8_t type; uint8_t level;", effect)
        Path(root, "common/content.h").write_text(text)
        return root

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = SA.main(argv)
        return rc, out.getvalue(), err.getvalue()

    def header(self, root):
        argv = ["content-layout", root, "--include", self.inc, "--header", "common/content.h"]
        for r in self.ROOTS:
            argv += ["--root", r]
        rc, out, err = self.run_main(argv)
        self.assertEqual(rc, 0, err)
        return out

    @staticmethod
    def hash_of(text):
        for line in text.splitlines():
            if line.startswith("#define HS_CONTENT_LAYOUT_HASH "):
                return line.split()[2]
        return None

    def test_closure(self):
        src = SA.Source(self.tree("a"), SA.REPO_ROOT, self.tmp.name)
        lay = SA.probe_records(src, "g++", [self.inc], self.tmp.name, ["common/content.h"], ["EQ::ItemData", "Spell_Struct"])
        # the struct an ItemData field holds is part of it; the roots are found by their qualified names
        self.assertEqual(set(lay), {"EQ::ItemData", "EQ::item::Effect_Struct", "Spell_Struct"})
        self.assertEqual(lay["EQ::ItemData"]["size"], 12)
        with self.assertRaises(SA.ToolError):
            SA.probe_records(src, "g++", [self.inc], self.tmp.name, ["common/content.h"], ["Missing_Struct"])

    def test_header(self):
        text = self.header(self.tree("a"))
        self.assertIn("#pragma once", text)
        self.assertIn("#define HS_CONTENT_LAYOUT_ITEM_SIZE 12", text)
        self.assertIn("#define HS_CONTENT_LAYOUT_SPELL_SIZE 72", text)
        self.assertRegex(self.hash_of(text), r"^0x[0-9a-f]{16}ULL$")
        self.assertEqual(text, self.header(self.tree("b")))  # the same layout, the same file

    def test_reorder_with_equal_size_changes_the_hash(self):
        a = self.header(self.tree("a"))
        swapped = self.header(self.tree("b", item="\tint32_t hp;\n\tuint32_t id;\n"))
        retyped = self.header(self.tree("c", item="\tuint32_t id;\n\tfloat hp;\n"))
        renamed = self.header(self.tree("d", item="\tuint32_t id;\n\tint32_t hit_points;\n"))
        nested = self.header(self.tree("e", effect="uint8_t type; uint8_t level; int16_t effect;"))  # inside the held struct
        for other in (swapped, retyped, renamed, nested):
            self.assertIn("#define HS_CONTENT_LAYOUT_ITEM_SIZE 12", other)  # every size unchanged
            self.assertNotEqual(self.hash_of(a), self.hash_of(other))
        self.assertEqual(len({self.hash_of(x) for x in (a, swapped, retyped, renamed, nested)}), 5)

    def test_write_and_check(self):
        a = self.tree("a")
        out = os.path.join(self.tmp.name, "content_layout_hash.h")
        base = ["--include", self.inc, "--header", "common/content.h"] + [x for r in self.ROOTS for x in ("--root", r)]
        rc, _, err = self.run_main(["content-layout", a, "--write", out] + base)
        self.assertEqual(rc, 0, err)
        rc, text, _ = self.run_main(["content-layout", a, "--check", out] + base)
        self.assertEqual(rc, 0, text)
        self.assertIn("matches", text)
        b = self.tree("b", item="\tint32_t hp;\n\tuint32_t id;\n")
        rc, text, _ = self.run_main(["content-layout", b, "--check", out] + base)
        self.assertEqual(rc, 1)
        self.assertIn("content-layout --write common/content_layout_hash.h", text)
        rc, text, _ = self.run_main(["content-layout", a, "--check", os.path.join(self.tmp.name, "absent.h")] + base)
        self.assertEqual(rc, 1)

    def test_fnv(self):
        self.assertEqual(SA.fnv1a64(b""), 0xcbf29ce484222325)
        self.assertEqual(SA.fnv1a64(b"a"), 0xaf63dc4c8601ec8c)


if __name__ == "__main__":
    unittest.main()
