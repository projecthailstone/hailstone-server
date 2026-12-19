"""Tests for utils/scripts/migration_lint.py and engine_ddl_lint.py (hot-patch-ops.md 5.3-5.4, slice D5-3b).

Run: python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'

The fixtures (fixtures/migration_lint, fixtures/engine_ddl) are small source trees: a custom manifest with one entry per
rule, the raid_leaders statement as common/database.cpp writes it (a multi-line SQL(...) macro a one-line grep misses),
repositories, and an engine DDL registry with one statement per rule. The real tree must pass both linters and hold a
fresh replaced_tables.txt, as CI checks.
"""

import contextlib
import importlib.util
import io
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
SCRIPTS = HERE.parent
ROOT = SCRIPTS.parents[1]
FIX = HERE / "fixtures" / "migration_lint"
FIX_ENGINE = HERE / "fixtures" / "engine_ddl"


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / f"{name}.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


SQ = _load("hs_sql_source")
ML = _load("migration_lint")
EL = _load("engine_ddl_lint")

# version -> the rules the linter must find (fixtures/migration_lint/.../database_update_manifest_custom.h)
EXPECTED = {
    1: set(), 2: {"phase-missing"}, 3: {"after-first"}, 4: {"replaced-table"}, 5: {"online-alter"}, 6: set(),
    7: {"online-alter"}, 8: {"phase-statement"}, 9: {"phase-statement"}, 10: {"phase-statement"},
    11: {"after-release"}, 12: set(), 13: {"after-release"}, 14: {"data-comment"}, 15: {"batch-where"}, 16: set(),
    17: {"batch-where"}, 18: {"batch-where"}, 19: {"contract-touched"}, 20: {"contract-touched"}, 21: set(),
    22: {"sql-source"}, 23: set(), 24: {"phase-statement"}, 25: {"phase-statement"}, 26: set(),
    27: {"phase-statement"}, 28: set(), 29: {"phase-statement"}, 30: {"phase-statement"}, 31: {"phase-statement"},
    32: set(), 33: set(), 34: {"phase-statement"}, 35: set(), 36: {"phase-statement"}, 37: set(),
}


def run(main, argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        code = main(argv)
    return code, out.getvalue()


class LexTest(unittest.TestCase):
    def test_literals(self):
        toks = SQ.lex('a("x" "y"); // c "z"\nR"d(raw\n"q")d", /* "w" */ SQL(CREATE   TABLE\n t (a int)), u8"\\t"')
        strs = [t.text for t in toks if t.kind == "str"]
        self.assertEqual(strs, ["xy", 'raw\n"q"', "CREATE TABLE t (a int)", "\t"])
        self.assertEqual([t.text for t in toks if t.kind == "comment"], [' c "z"', ' "w" '])

    def test_char_and_numbers(self):
        toks = SQ.lex("x = '\"'; y = 1'000; s = \"REPLACE INTO t\";")
        self.assertEqual([t.text for t in toks if t.kind == "str"], ["REPLACE INTO t"])

    def test_statements(self):
        sql = "CREATE TABLE a (b varchar(3) DEFAULT ';'); -- x; y\n# z;\nINSERT INTO a VALUES (';') ;  ;"
        self.assertEqual(SQ.sql_statements(sql), ["CREATE TABLE a (b varchar(3) DEFAULT ';')",
                                                  "INSERT INTO a VALUES (';')"])

    def test_classify(self):
        s = SQ.classify("ALTER TABLE `db`.`t` ADD COLUMN IF NOT EXISTS c int NULL AFTER b, ADD KEY k (c), "
                        "ALGORITHM=INPLACE, LOCK=NONE")
        self.assertEqual((s.kind, s.table, s.algorithm, s.lock), ("alter_table", "t", "INPLACE", "NONE"))
        self.assertEqual([sp.kind for sp in s.specs], ["add_column", "add_index", "option", "option"])
        self.assertEqual(s.specs[0].position, "AFTER b")
        self.assertEqual(SQ.classify("CHANGE").kind, "other")
        self.assertEqual(SQ.classify("RENAME TABLE a TO b, c TO d").tables, ["a", "c"])
        self.assertTrue(SQ.classify("INSERT INTO t VALUES (1) ON DUPLICATE KEY UPDATE a = 1").on_duplicate)
        self.assertEqual(SQ.classify("DELETE FROM `x` WHERE 1").table, "x")


class ReplacedTest(unittest.TestCase):
    def test_fixture_tables(self):
        tables = ML.scan_replaced(FIX)
        # raid_leaders: the multi-line SQL(...) of common/database.cpp; gadgets through its repository's own
        # TableName; widgets through an unqualified ReplaceMany inside its repository
        self.assertEqual(set(tables), {"raid_leaders", "raw_table", "joined_table", "widgets", "gadgets"})
        self.assertEqual(tables["raid_leaders"], {"common/database.cpp"})

    def test_one_line_grep_misses_raid_leaders(self):
        # why the scan reads literals: the table name is not on the line that holds the quote
        lines = (FIX / "common/database.cpp").read_text().splitlines()
        self.assertFalse(any('"REPLACE INTO' in l and "raid_leaders" in l for l in lines))

    def test_write_and_check(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / "replaced.txt"
            code, _ = run(ML.main, ["replaced", "--root", str(FIX), "--replaced", str(out), "--check"])
            self.assertEqual(code, 1)  # missing
            code, _ = run(ML.main, ["replaced", "--root", str(FIX), "--replaced", str(out), "--write"])
            self.assertEqual(code, 0)
            self.assertEqual(ML.read_replaced(out), {"raid_leaders", "raw_table", "joined_table", "widgets", "gadgets"})
            code, text = run(ML.main, ["replaced", "--root", str(FIX), "--replaced", str(out), "--check"])
            self.assertEqual(code, 0, text)
            out.write_text(out.read_text() + "stale_table\n")
            code, text = run(ML.main, ["replaced", "--root", str(FIX), "--replaced", str(out), "--check"])
            self.assertEqual(code, 1)
            self.assertIn("no longer replaced: stale_table", text)


class RulesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.entries = ML.load_entries(FIX, ["custom"], None)
        cls.findings = ML.lint_entries(cls.entries, set(ML.scan_replaced(FIX)), ML.load_roles(FIX))

    def test_each_rule(self):
        got = {}
        for f in self.findings:
            got.setdefault(f.version, set()).add(f.rule)
        for v, rules in EXPECTED.items():
            self.assertEqual(got.get(v, set()), rules, f"entry {v}: {[f.line() for f in self.findings if f.version == v]}")
        self.assertEqual(sorted(e.version for e in self.entries), sorted(EXPECTED))  # the commented-out entry is not one

    def test_constant_resolved(self):
        e = next(e for e in self.entries if e.version == 21)
        self.assertEqual(e.sql_from, "fx::seed::kCreateSql")
        self.assertIn("CREATE TABLE IF NOT EXISTS `fx_seeded`", e.sql)

    def test_roles(self):
        self.assertEqual(ML.load_roles(FIX), {"respawn_times": "runtime", "player_event_logs": "logs"})
        msg = next(f.message for f in self.findings if f.version == 7)
        self.assertIn("runtime schema", msg)

    def test_upstream_unmarked_is_offline(self):
        # the fixture's upstream entry REPLACEs rows and names no phase: offline (owner answer 4.36), not linted
        entries = ML.load_entries(FIX, ["server"], None)
        self.assertEqual(len(entries), 1)
        self.assertEqual(ML.lint_entries(entries, set(), {}), [])
        entries[0].phase = "expand"
        self.assertEqual([f.rule for f in ML.lint_entries(entries, set(), {})], ["phase-statement"])

    def test_allowlist_and_since(self):
        with tempfile.TemporaryDirectory() as d:
            allow = Path(d) / "allow.txt"
            replaced = Path(d) / "replaced.txt"
            replaced.write_text(ML.replaced_text(ML.scan_replaced(FIX)))
            lines = ["# comment"]
            for v, rules in EXPECTED.items():
                for r in rules:
                    lines.append(f"custom\t{v}\t{r}\tfixture")
            allow.write_text("\n".join(lines) + "\n")
            base = ["--root", str(FIX), "--replaced", str(replaced), "--allow", str(allow)]
            code, text = run(ML.main, base)
            self.assertEqual(code, 0, text)
            allow.write_text(allow.read_text() + "custom\t1\tonline-alter\tnothing to excuse\n")
            code, text = run(ML.main, base)
            self.assertEqual(code, 1)
            self.assertIn("excuses nothing", text)
            # --since: only the entries a release adds; the allowlist is not checked for staleness then
            allow.write_text("")
            code, text = run(ML.main, base + ["--since", "25"])
            self.assertEqual(code, 1)
            self.assertIn("custom 27 [upsert]", text)
            self.assertNotIn("custom 25 ", text)
            code, text = run(ML.main, base + ["--since", "36"])
            self.assertEqual(code, 0, text)

    def test_widening(self):
        def why(old, new):
            o = SQ.classify(f"ALTER TABLE t MODIFY c {old}").specs[0]
            n = SQ.classify(f"ALTER TABLE t MODIFY c {new}").specs[0]
            return SQ.column_widens(o, n)

        for old, new in [("int NULL", "bigint NULL"), ("tinyint unsigned NOT NULL DEFAULT 0", "smallint NOT NULL DEFAULT 0"),
                         ("varchar(16)", "varchar(64)"), ("char(4)", "varchar(4)"), ("text", "mediumtext"),
                         ("decimal(6,2)", "decimal(9,3)"), ("float", "double"), ("int(11) NOT NULL", "int(10) NOT NULL"),
                         ("enum('a','b') NOT NULL DEFAULT 'a'", "enum('a','b','c') NOT NULL DEFAULT 'b'"),
                         ("int NOT NULL", "int NULL"), ("varchar(8) NULL", "varchar(8) NULL DEFAULT 'x'"),
                         ("datetime", "datetime(6)"), ("bool", "tinyint(1)")]:
            self.assertEqual(why(old, new), "", f"{old} -> {new}")
        for old, new, part in [("varchar(32) NULL", "varchar(32) NOT NULL", "NULL to NOT NULL"),
                               ("int NOT NULL DEFAULT 0", "int NOT NULL", "DEFAULT"),
                               ("varchar(32)", "varchar(10)", "narrows"), ("int", "smallint", "narrows"),
                               ("int", "int unsigned", "narrows"), ("int unsigned", "int", "narrows"),
                               ("mediumtext", "text", "narrows"), ("decimal(9,2)", "decimal(9,3)", "narrows"),
                               ("double", "float", "narrows"), ("enum('a','b')", "enum('b','a')", "ENUM"),
                               ("varchar(8)", "varchar(8) CHARACTER SET latin1", "character set"),
                               ("varchar(8)", "int", "not a widening"), ("int", "int UNIQUE", "UNIQUE"),
                               ("int NULL", "int NULL AUTO_INCREMENT", "AUTO_INCREMENT")]:
            self.assertIn(part, why(old, new), f"{old} -> {new}")
        # a widening that moves the column still breaks the SELECT * readers
        e = ML.Entry("custom", 1, "x", "", content=True)
        s = SQ.classify("ALTER TABLE t MODIFY c bigint NULL AFTER b")
        old = SQ.classify("ALTER TABLE t MODIFY c int NULL").specs[0]
        rules = [r for r, _ in ML.lint_statement(e, s, set(), set(), {}, "expand", lambda t, c: old)]
        self.assertEqual(rules, ["after-first"])


class RealTreeTest(unittest.TestCase):
    def test_manifests_pass(self):
        code, text = run(ML.main, ["--root", str(ROOT), "--track", "all"])
        self.assertEqual(code, 0, text)

    def test_real_constants(self):
        entries = ML.load_entries(ROOT, ["custom"], None)
        by = {e.sql_from: e for e in entries if e.sql_from}
        self.assertIn("hs::counters::kCreateSql", by)
        self.assertIn("CREATE TABLE IF NOT EXISTS `hs_counters`", by["hs::counters::kCreateSql"].sql)

    def test_replaced_fresh(self):
        code, text = run(ML.main, ["replaced", "--root", str(ROOT), "--check"])
        self.assertEqual(code, 0, text)
        self.assertIn("raid_leaders", ML.read_replaced(ROOT / "utils/scripts/replaced_tables.txt"))

    def test_engine_ddl_passes(self):
        code, text = run(EL.main, ["--root", str(ROOT)])
        self.assertEqual(code, 0, text)


class EngineDdlTest(unittest.TestCase):
    def lint(self, allow_text=None):
        with tempfile.TemporaryDirectory() as d:
            allow = Path(d) / "allow.txt"
            allow.write_text(allow_text if allow_text is not None else (FIX_ENGINE / "allow.txt").read_text())
            return EL.lint(FIX_ENGINE, allow, FIX_ENGINE / "replaced_tables.txt")

    def test_findings(self):
        rep = self.lint()
        text = "\n".join(rep.findings)
        expect = [
            "common/database/engine_ddl.cpp:13: expand: [replaced_t.extra] replaced-table",
            "common/database/engine_ddl.cpp:15: expand: [player_t.copy] online-alter",
            "common/database/engine_ddl.cpp:17: expand: [player_t.after] after-first",
            "common/database/engine_ddl.cpp:19: expand: [player_t.drop] phase-statement",
            "common/database/engine_ddl.cpp:21: not-allowed: [new_table]",
            "common/database/engine_ddl.cpp:21: expand: [new_table] holds 2 statements",
            "zone/raw.cpp:5: outside-registry",
            "zone/raw.cpp:12: outside-registry",
            "zone/user.cpp:4: outside-registry",           # a literal in EnsureDdl is not the registry
            "zone/user.cpp:4: ensure-ddl",
            "zone/user.cpp:5: ensure-ddl",                 # nor is a statement in a variable
            "zone/seed_user.cpp:9: manifest-run",          # code that runs a migration's constant
            "zone/seed_user.cpp:10: outside-registry",     # a copy of a migration's text is not the migration
            "allow.txt:6: stale: entry gone_table",
            "allow.txt:8: stale: outside world/gone.cpp",
        ]
        for e in expect:
            self.assertTrue(any(f.startswith(e) for f in rep.findings), f"{e}\n---\n{text}")
        self.assertEqual(len(rep.findings), len(expect), text)

    def test_covered(self):
        rep = self.lint()
        cover = {(f.file, f.name or f.text.split()[0]): f.cover for f in rep.found}
        self.assertEqual(cover[("common/database/engine_ddl.cpp", "good_table")], "registry")
        self.assertEqual(cover[("common/database/engine_ddl.cpp", "content_t.extra")], "registry")  # content: no ALGORITHM
        self.assertEqual(cover[("common/database/engine_ddl.cpp", "templ_table")], "registry")      # {} filled in
        self.assertEqual(cover[("zone/user.cpp", "inline_table")], "")                             # EnsureDdl(db, name, sql)
        self.assertEqual(cover[("common/seed.cpp", "CREATE")], "manifest")                          # a migration's constant
        self.assertEqual(cover[("zone/seed_user.cpp", "CREATE")], "")                              # its copy
        self.assertEqual(cover[("world/cli/tool.cpp", "DROP")], "outside")
        self.assertFalse(any("Cannot" in f.text for f in rep.found))  # prose that names a table is not DDL

    def test_clean_allow(self):
        rep = self.lint("entry\tgood_table\tx\n")
        self.assertTrue(any("not-allowed: [content_t.extra]" in f for f in rep.findings))

    def test_cli(self):
        code, text = run(EL.main, ["--root", str(FIX_ENGINE), "--allow", str(FIX_ENGINE / "allow.txt"),
                                   "--replaced", str(FIX_ENGINE / "replaced_tables.txt"), "--list"])
        self.assertEqual(code, 1)
        self.assertIn("registry\tgood_table", text)


if __name__ == "__main__":
    unittest.main()
