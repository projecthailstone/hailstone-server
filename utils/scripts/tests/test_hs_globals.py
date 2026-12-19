"""Tests for utils/scripts/hs_globals.py (zone-hosts.md slices H5-1, H5-3a, H5-3b, H5-3d).

Run: python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'
Needs g++ and objdump (the server container has both); skipped without them. With HS_GLOBALS_BUILD set to a
configured and built build directory, the real build is checked against the checked-in allowlist too.
"""

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT_PATH = Path(__file__).parents[1] / "hs_globals.py"
SPEC = importlib.util.spec_from_file_location("hs_globals", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
HG = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = HG
SPEC.loader.exec_module(HG)

HAVE_TOOLS = shutil.which("g++") is not None and shutil.which("objdump") is not None

BASE_SOURCE = """
int entity_list_count = 0;                 // writable global: .bss
static int file_counter = 7;               // file-scope static: .data
thread_local int per_thread = 0;           // .tbss
const int read_only = 5;                   // .rodata: not writable, not listed
int *Get() { static int inside = 0; return &inside; }   // function-local static
int Use() { return file_counter + read_only + per_thread; }
void Bump() { ++file_counter; }
"""


def compile_object(directory, name, source):
    src = os.path.join(directory, name + ".cpp")
    obj = os.path.join(directory, name + ".cpp.o")
    with open(src, "w") as f:
        f.write(source)
    subprocess.run(["g++", "-std=c++20", "-O2", "-fno-inline", "-c", src, "-o", obj], check=True)
    return obj


def run(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = HG.main(argv)
    return rc, out.getvalue()


@unittest.skipUnless(HAVE_TOOLS, "needs g++ and objdump")
class HsGlobalsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self.allow = os.path.join(self.dir, "allow.txt")

    def tearDown(self):
        self.tmp.cleanup()

    def names(self, obj):
        return set(HG.scan([(obj, "zone")]).keys())

    def test_scan_finds_writable_objects_only(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        names = self.names(obj)
        self.assertIn("entity_list_count", names)
        self.assertIn("file_counter", names)
        self.assertIn("per_thread", names)
        self.assertIn("Get()::inside", names)
        self.assertNotIn("read_only", names)
        found = HG.scan([(obj, "zone")])
        self.assertTrue(found["per_thread"].tls)
        self.assertFalse(found["entity_list_count"].tls)

    def test_check_passes_when_all_listed(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        self.assertEqual(rc, 0)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 0, out)
        self.assertIn("check passed", out)

    def test_new_global_fails_check(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        obj = compile_object(self.dir, "a", BASE_SOURCE + "int g_new_zone_state = 0;\n")
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 1)
        self.assertIn("new writable object", out)
        self.assertIn("g_new_zone_state", out)
        self.assertIn("Suggested line", out)

    def test_elided_ssl_initializer_keeps_its_classification(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        args = ["--objects", obj, "--allow", self.allow]
        run(args + ["--write-allow"])
        with open(self.allow, "a") as f:
            f.write("httplib::detail::sslinit_\tX\tthird-party internals\n")
        self.assertEqual(run(args + ["--check"])[0], 0)
        run(args + ["--write-allow"])
        self.assertIn("httplib::detail::sslinit_", HG.read_allow(self.allow))
        self.assertFalse(HG.optional_storage("httplib::detail::sslinit_", "Z"))

    def test_gone_object_fails_check(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE + "int g_soon_gone = 0;\n")
        run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 1)
        self.assertIn("no longer in the build: g_soon_gone", out)

    def test_write_allow_keeps_hand_classes(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        text = Path(self.allow).read_text()
        text = text.replace("entity_list_count\tR\t", "entity_list_count\tZ\t")
        Path(self.allow).write_text(text)
        run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        allow = HG.read_allow(self.allow)
        self.assertEqual(allow["entity_list_count"][0], "Z")

    def test_header_table_and_rules(self):
        header = "static int header_table[4] = {1, 2, 3, 4};\nint *T%d() { return header_table; }\n"
        objs = [compile_object(self.dir, f"h{i}", header % i) for i in range(3)]
        found = HG.scan([(o, "zone") for o in objs])
        self.assertEqual(HG.suggest(found["header_table"])[0], "HDR")
        # the name rules
        self.assertEqual(HG.suggest(HG.Obj("entity_list", "zone", "x.cpp", ".bss", "global", False, 8))[0], "Z")
        self.assertEqual(HG.suggest(HG.Obj("content_db", "zone", "x.cpp", ".bss", "global", False, 8))[0], "D")
        self.assertEqual(HG.suggest(HG.Obj("fmt::v10::x", "zone", "x.cpp", ".bss", "global", False, 8))[0], "X")
        self.assertEqual(HG.suggest(HG.Obj("unknown_thing", "zone", "x.cpp", ".bss", "global", False, 8))[0], "R")
        # a function-local static is third-party by its own name, not by its function's parameter types
        local = "hs::F(Json::Value const&, fmt::v10::basic_string_view<char>)::cache"
        self.assertNotEqual(HG.suggest(HG.Obj(local, "zone", "x.cpp", ".bss", "local", False, 8))[0], "X")
        self.assertEqual(HG.suggest(HG.Obj("Json::Reader::F(int)::x", "zone", "x.cpp", ".bss", "local", False, 8))[0],
                         "X")

    def test_class_z_must_be_thread_local(self):
        # a per-zone object that is not thread_local fails the check, at file scope (H5-3a) and function-local (H5-3b);
        # a thread_local one passes
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        text = Path(self.allow).read_text()
        text = text.replace("entity_list_count\tR\t", "entity_list_count\tZ\t")
        text = text.replace("per_thread\tR\t", "per_thread\tZ\t")
        text = text.replace("Get()::inside\tR\t", "Get()::inside\tZ\t")
        Path(self.allow).write_text(text)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 1, out)
        self.assertIn("at file scope is not thread_local: entity_list_count", out)
        self.assertIn("function-local is not thread_local: Get()::inside", out)
        self.assertNotIn("not thread_local: per_thread", out)
        self.assertIn("2 class Z not thread_local", out)
        # the file-scope one made thread_local: the function-local one still fails
        source = BASE_SOURCE.replace("int entity_list_count", "thread_local int entity_list_count")
        obj = compile_object(self.dir, "a", source)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 1, out)
        self.assertIn("1 class Z not thread_local", out)
        # both thread_local: passes
        obj = compile_object(self.dir, "a", source.replace("static int inside", "thread_local static int inside"))
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 0, out)
        self.assertIn("class Z not yet thread_local 0", out)

    def test_class_v_must_be_thread_local(self):
        # H5-3d: reloadable shared data (class V) is one copy per zone thread too, at file scope and function-local
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        run(["--objects", obj, "--allow", self.allow, "--write-allow"])
        text = Path(self.allow).read_text()
        text = text.replace("entity_list_count\tR\t", "entity_list_count\tV\t")
        text = text.replace("Get()::inside\tR\t", "Get()::inside\tV\t")
        Path(self.allow).write_text(text)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 1, out)
        self.assertIn("class V object at file scope is not thread_local: entity_list_count", out)
        self.assertIn("class V object function-local is not thread_local: Get()::inside", out)
        self.assertIn("0 class Z not thread_local, 2 class V not thread_local", out)
        source = BASE_SOURCE.replace("int entity_list_count", "thread_local int entity_list_count")
        source = source.replace("static int inside", "thread_local static int inside")
        obj = compile_object(self.dir, "a", source)
        rc, out = run(["--objects", obj, "--allow", self.allow, "--check"])
        self.assertEqual(rc, 0, out)
        self.assertIn("class V not yet thread_local 0", out)

    def test_function_local(self):
        self.assertFalse(HG.function_local("entity_list"))
        self.assertFalse(HG.function_local("HsSession::(anonymous namespace)::g_read_ok"))
        self.assertFalse(HG.function_local("lua_encounters[abi:cxx11]"))
        self.assertTrue(HG.function_local("LuaParser::Instance()::inst"))
        self.assertTrue(HG.function_local("(anonymous namespace)::KitList()::kits"))
        self.assertTrue(HG.function_local("AchievementManager::Rewards(unsigned int) const::empty"))

    def test_bad_allow_line_is_refused(self):
        obj = compile_object(self.dir, "a", BASE_SOURCE)
        Path(self.allow).write_text("entity_list_count\tQ\tnot a class\n")
        with self.assertRaises(SystemExit):
            run(["--objects", obj, "--allow", self.allow, "--check"])

    def test_objects_from_build_ninja(self):
        os.makedirs(os.path.join(self.dir, "zone/CMakeFiles/zone.dir"))
        os.makedirs(os.path.join(self.dir, "common/CMakeFiles/common.dir"))
        compile_object(os.path.join(self.dir, "zone/CMakeFiles/zone.dir"), "z", "int zone_side = 1;\n")
        compile_object(os.path.join(self.dir, "common/CMakeFiles/common.dir"), "c", "int common_side = 1;\n")
        Path(self.dir, "build.ninja").write_text(
            "build zone/CMakeFiles/zone.dir/z.cpp.o: CXX_COMPILER z.cpp\n"
            "build common/CMakeFiles/common.dir/c.cpp.o: CXX_COMPILER c.cpp\n"
        )
        objs = HG.objects_from_ninja(self.dir)
        self.assertEqual([s for _, s in objs], ["zone", "common"])
        found = HG.scan(objs)
        self.assertEqual(found["zone_side"].side, "zone")
        self.assertEqual(found["common_side"].side, "common")


@unittest.skipUnless(HAVE_TOOLS and os.environ.get("HS_GLOBALS_BUILD"), "set HS_GLOBALS_BUILD to a built build dir")
class HsGlobalsRealBuildTest(unittest.TestCase):
    def test_real_build_matches_allowlist(self):
        rc, out = run(["--build", os.environ["HS_GLOBALS_BUILD"], "--check"])
        self.assertEqual(rc, 0, out)


if __name__ == "__main__":
    unittest.main()
