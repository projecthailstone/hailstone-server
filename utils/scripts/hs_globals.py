#!/usr/bin/env python3
"""Writable globals and statics in the zone build, by class (docs/server/zone-hosts.md 3.1, 3.3, slices H5-1, H5-3a-d).

Before many zones share one process (zone hosts), every writable object in the zone program must be known and
classified: per zone (Z, becomes thread_local), scratch buffer (T), database connection (D), shared reloadable data
(V), shared and written at run time (L, needs a lock, an atomic or thread_local), process-wide (H), read-only after
start (R), a header-defined table copied into many objects (HDR), or third-party internals (X).

The scan: the objects build.ninja links into `zone` (targets zone, lua_zone, gm_commands_zone) and into libcommon;
`objdump -tC` of each; data objects (flag O) in writable sections (.data*, .bss*, .tdata, .tbss, not .data.rel.ro), thread-locals (type TLS) included;
without guard variables, vtables, typeinfo and DW.ref personality pointers; names deduplicated. A file-scope static
defined in 3 or more objects of one side (zone or libcommon) is a header table, counted once.

Usage:
  hs_globals.py [--build DIR]                 counts per class (the table of zone-hosts.md 3.3)
  hs_globals.py --check [--build DIR]         compares with the allowlist; exit 1 on an unlisted writable object, a
                                              listed one that is gone, or a class Z object that is not thread_local:
                                              at file scope (H5-3a) or function-local (H5-3b), or a class V object
                                              that is not thread_local (H5-3d) (CI)
  hs_globals.py --list CLASS [--build DIR]    the objects of one class (from the allowlist), tab separated
  hs_globals.py --write-allow [--build DIR]   rewrites the allowlist: keeps every listed class and reason, adds new
                                              objects with the class the name rules suggest (read them by hand!) and
                                              drops the gone ones
  --allow FILE      the allowlist (default utils/scripts/hs_globals_allow.txt beside this script)
  --objects O...    scan these objects instead of build.ninja's (tests; they count as the zone side)

The allowlist has one line per object: name, class and a reason, separated by tabs; '#' starts a comment line.
Objects are keyed by their demangled name: two file-scope statics with the same name in different files are one
entry (a known limit; TSan, H5-5b, is the backstop).
"""

import argparse
import collections
import os
import re
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_ALLOW = os.path.join(SCRIPT_DIR, "hs_globals_allow.txt")
REPO_ROOT = os.path.dirname(os.path.dirname(SCRIPT_DIR))

CLASSES = ("Z", "T", "D", "V", "L", "H", "R", "HDR", "X")
CLASS_NAMES = {
    "Z": "per zone",
    "T": "scratch buffers",
    "D": "database connections",
    "V": "shared data, reloadable",
    "L": "shared, needs a lock, an atomic or thread_local",
    "H": "process-wide, stays",
    "R": "read-only after start",
    "HDR": "header tables (one copy per object)",
    "X": "third-party internals",
}

ZONE_OBJECTS = re.compile(r"zone/CMakeFiles/[a-z_]*zone\.dir/[^ :|]*\.o")
COMMON_OBJECTS = re.compile(r"common/CMakeFiles/common\.dir/[^ :|]*\.o")

# objdump -t: address, 7 flag characters, section, size, [.hidden] name
SYMBOL = re.compile(r"^([0-9a-f]+)\s(.{7})\s(\S+)\s+([0-9a-f]+)\s+(?:\.hidden\s+)?(.*)$")
SKIP_PREFIXES = ("guard variable", "vtable for", "typeinfo", "VTT for", "construction vtable", "DW.ref", "__tls_guard",
                 ".")

THIRD_PARTY = re.compile(
    r"httplib::|std::__detail|regex_traits|fmt::|cereal::|websocketpp::|CLI::|asio::|Json::|glm::|rang::|cron::"
    r"|termcolor|nlohmann|g_is_forced_tty|luabind::detail::registered_class<"
)

# Name rules that suggest a class for a new object (the first match wins, else R). They are how zone-hosts.md 3.3
# was first sorted; every suggestion is read by hand before it goes into the allowlist.
RULES = [
    (r"^(entity_list|worldserver|zone|is_zone_loaded|parse|quest_manager|QServ|numclients|frame_time|GuildBanks"
     r"|guild_mgr|g_scan_bench_timer|errorname|Config)$", "Z", "zone globals"),
    (r"LuaParser::Instance|lua_encounter|ZoneEventScheduler::Instance|PetitionList::Instance|MobMovementManager::Get"
     r"|ZoneQuests::Instance|WorldContentService::Instance|RuleManager::Instance|g_data_bucket_cache|DataBucket",
     "Z", "per-zone singletons and caches"),
    (r"housing\.cpp|fellowship|guild_war|marketplace|merc_transfer|trophy_tribute|first_use|guild_banner"
     r"|find_locations|hailstone_|HsZoneLinks|HsSession|HsServerPolicy|HsQuestNpcs|HailstoneGuildInvites"
     r"|ZoneContentFeed|ZoneContentRegistry|addon_host|g_calling|g_graveyard|MobProcess|Tracers|achievement",
     "Z", "Hailstorm feature state"),
    (r"::p$|::packet$|::cu$|::outapp$|::pack$|::name$|itoa\(|::temp$|MakeLowerString|::ret_str$|::str$"
     r"|bot_spawn_message", "T", "scratch buffers"),
    (r"^(database|content_db)$", "D", "DB connections"),
    (r"ZoneConfig::_zone_config|EQEmuConfig::_config|ConfigFile|PathManager|exe_platform|DatabaseUpdate"
     r"|authorization_key|RunLoops|process_log|crash_in_progress|EQDB::s_EQDB|ProcLauncher", "H", "process-wide"),
    (r"EQEmuLogSys|PlayerEventLogs|OutputMutex|send_buffer_pool|tcp_write_pool|content_registry\.cpp|g_now"
     r"|g_live_mappings|Registry::Instance|Sink|SinkMutex|g_mutex|g_factory|ScriptStore::Instance|g_audit|g_report"
     r"|g_prepared|next_item_serial_number|^guids$|ContentFeedToken|g_frozen|current_time|last_time|RDTSC"
     r"|g_spell_table|Feed::Instance|g_runtime_schema|g_logs_schema|ProcessBatchQueue|profanity|update_originator"
     r"|s_database|g_cached_saylinks|g_timed|g_last_ms|g_last_quests|retired_spells|RetiredSpells|s_buff_component"
     r"|s_message_component|NextItemInstSerialNumber|MaxInstances|rnd_hash|dirty_inst|inventory_dictionary_init"
     r"|ItemParse", "L", "shared, needs a lock, atomic or thread_local"),
    (r"TaskManager|SkillCaps|EvolvingItems|ZoneStore|title_manager|tribute_list|npc_scale_manager"
     r"|npcCorpseDecayTimes|horse_types|spell_casting_chances|skill_max_level|skill_cap_max_level"
     r"|command_subsettings|default_rank_names|default_permissions|AchievementManager", "V", "shared data, reloadable"),
]


class Obj:
    """One distinct writable object."""

    __slots__ = ("name", "side", "source", "section", "scope", "tls", "size", "copies")

    def __init__(self, name, side, source, section, scope, tls, size):
        self.name = name
        self.side = side
        self.source = source
        self.section = section
        self.scope = scope
        self.tls = tls
        self.size = size
        self.copies = set()  # (side, object path)

    def max_copies(self):
        """The most objects of one side (zone or common) that define this name."""
        per_side = collections.Counter(side for side, _ in self.copies)
        return max(per_side.values()) if per_side else 0


def qualified_name(name):
    """The object's own qualified name: a function-local static's name without its enclosing function's parameter
    list (`ns::F(Json::Value const&)::cache` -> `ns::F`), so a parameter type does not make the object third-party."""
    return name.split("(", 1)[0]


def function_local(name):
    """True for a function-local static (`F()::x`, `C::F(int) const::x`), false for one at file or namespace scope
    (`x`, `ns::(anonymous namespace)::x`)."""
    return "(" in name.replace("(anonymous namespace)", "")


def suggest(obj):
    """The class and reason the name rules give a new object."""
    if THIRD_PARTY.search(qualified_name(obj.name)):
        return "X", "third-party internals"
    if obj.scope == "local" and obj.max_copies() >= 3:
        return "HDR", "header-defined static, one copy per object"
    for rx, cls, why in RULES:
        if re.search(rx, obj.name) or re.search(rx, obj.source):
            return cls, why
    return "R", "read-only after start (by default: check by hand)"


def objects_from_ninja(build):
    path = os.path.join(build, "build.ninja")
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError as e:
        sys.exit(f"hs_globals: cannot read {path}: {e} (configure the build first)")
    zone = sorted(set(ZONE_OBJECTS.findall(text)))
    common = sorted(set(COMMON_OBJECTS.findall(text)))
    if not zone or not common:
        sys.exit(f"hs_globals: {path} names no zone or no libcommon objects")
    return [(os.path.join(build, o), "zone") for o in zone] + [(os.path.join(build, o), "common") for o in common]


def symbols(path):
    """Writable data objects of one object file: (section, scope, tls, size, name)."""
    if not os.path.exists(path):
        sys.exit(f"hs_globals: {path} is missing (build the zone target first)")
    out = subprocess.run(["objdump", "-tC", path], capture_output=True, text=True, check=False)
    if out.returncode != 0:
        sys.exit(f"hs_globals: objdump failed on {path}: {out.stderr.strip()}")
    for line in out.stdout.splitlines():
        m = SYMBOL.match(line)
        if not m:
            continue
        flags, section, size, name = m.group(2), m.group(3), int(m.group(4), 16), m.group(5)
        tls = section.startswith((".tbss", ".tdata"))
        # data objects; thread-locals have symbol type TLS, which objdump prints without the O flag
        if not ("O" in flags or (tls and "d" not in flags and "f" not in flags and "F" not in flags)):
            continue
        if not section.startswith((".bss", ".data", ".tbss", ".tdata")) or section.startswith(".data.rel.ro"):
            continue
        if name.startswith(SKIP_PREFIXES):
            continue
        scope = "local" if flags[0] == "l" else ("unique" if flags[0] == "u" else "global")
        yield section, scope, tls, size, name


def scan(objects):
    """Distinct writable objects by name, zone side first."""
    found = {}
    for path, side in objects:
        source = os.path.basename(path).replace(".cpp.o", ".cpp")
        for section, scope, tls, size, name in symbols(path):
            obj = found.get(name)
            if obj is None:
                obj = found[name] = Obj(name, side, source, section, scope, tls, size)
            obj.copies.add((side, path))
    return found


def read_allow(path):
    allow = collections.OrderedDict()
    try:
        with open(path, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                line = line.rstrip("\n")
                if not line.strip() or line.startswith("#"):
                    continue
                parts = line.split("\t")
                if len(parts) != 3 or parts[1] not in CLASSES or not parts[2].strip():
                    sys.exit(f"hs_globals: {path}:{n}: want 'name<TAB>class<TAB>reason' with a class of "
                             f"{', '.join(CLASSES)}")
                if parts[0] in allow:
                    sys.exit(f"hs_globals: {path}:{n}: {parts[0]!r} is listed twice")
                allow[parts[0]] = (parts[1], parts[2])
    except FileNotFoundError:
        pass
    return allow


ALLOW_HEADER = """\
# Writable globals and statics of the zone program (zone, lua_zone, gm_commands_zone and libcommon), one per line:
# name<TAB>class<TAB>reason. Checked by `utils/scripts/hs_globals.py --check` (CI): a new writable object must be
# added here with its class, and a gone one removed. Classes (docs/server/zone-hosts.md 3.3):
#   Z per zone (thread_local from H5-3a)   T scratch buffer            D database connection
#   V shared data, reloadable              L shared, written at run time (lock, atomic or thread_local)
#   H process-wide, stays                  R read-only after start     HDR header table   X third-party internals
# `hs_globals.py --write-allow` adds new objects with a suggested class: read each one before committing.
"""


def optional_storage(name, cls):
    # GCC 15 can emit the httplib SSL initializer without allocating storage for
    # its empty object. GCC 13 emits both. Keep the classification for either build.
    return cls == "X" and name == "httplib::detail::sslinit_"


def write_allow(path, found, allow):
    rows = []
    for name, obj in found.items():
        if name in allow:
            cls, why = allow[name]
        else:
            cls, why = suggest(obj)
        rows.append((CLASSES.index(cls), name, cls, why))
    for name, (cls, why) in allow.items():
        if name not in found and optional_storage(name, cls):
            rows.append((CLASSES.index(cls), name, cls, why))
    rows.sort()
    with open(path, "w", encoding="utf-8") as f:
        f.write(ALLOW_HEADER)
        for _, name, cls, why in rows:
            f.write(f"{name}\t{cls}\t{why}\n")
    return len(rows)


def summary(found, allow):
    by = collections.defaultdict(lambda: [0, 0])
    tls = 0
    z_not_tls = 0
    v_not_tls = 0
    for name, obj in found.items():
        cls = allow[name][0] if name in allow else suggest(obj)[0]
        by[cls][0 if obj.side == "zone" else 1] += 1
        if obj.tls:
            tls += 1
        elif cls == "Z":
            z_not_tls += 1
        elif cls == "V":
            v_not_tls += 1
    lines = [f"{'class':<5} {'zone':>6} {'common':>7} {'total':>6}  what"]
    classified = 0
    for cls in CLASSES:
        z, c = by.get(cls, [0, 0])
        lines.append(f"{cls:<5} {z:>6} {c:>7} {z + c:>6}  {CLASS_NAMES[cls]}")
        if cls not in ("HDR", "X"):
            classified += z + c
    distinct = sum(sum(v) for k, v in by.items() if k != "HDR")
    lines.append(f"distinct writable objects {distinct} (classified {classified}, third-party "
                 f"{sum(by.get('X', [0, 0]))}), header tables {sum(by.get('HDR', [0, 0]))}")
    lines.append(f"thread_local {tls}; class Z not yet thread_local {z_not_tls}; class V not yet thread_local "
                 f"{v_not_tls}")
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--build", default=os.path.join(REPO_ROOT, "build"))
    ap.add_argument("--allow", default=DEFAULT_ALLOW)
    ap.add_argument("--objects", nargs="+")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--write-allow", action="store_true")
    mode.add_argument("--list", metavar="CLASS", choices=CLASSES)
    args = ap.parse_args(argv)

    objects = [(o, "zone") for o in args.objects] if args.objects else objects_from_ninja(args.build)
    found = scan(objects)
    allow = read_allow(args.allow)

    if args.write_allow:
        added = [n for n in found if n not in allow]
        gone = [n for n in allow if n not in found and not optional_storage(n, allow[n][0])]
        total = write_allow(args.allow, found, allow)
        print(f"hs_globals: wrote {args.allow}: {total} objects, {len(added)} added, {len(gone)} dropped")
        for n in added:
            cls, why = suggest(found[n])
            print(f"  added {cls}: {n} ({why})")
        return 0

    if args.list:
        for name, (cls, why) in allow.items():
            if cls == args.list and name in found:
                obj = found[name]
                print(f"{name}\t{obj.side}\t{obj.source}\t{obj.size}\t{'tls' if obj.tls else '-'}\t{why}")
        return 0

    if args.check:
        unlisted = [n for n in found if n not in allow]
        gone = [n for n in allow if n not in found and not optional_storage(n, allow[n][0])]
        # every per-zone object is thread_local (zone-hosts.md 4.1): at file scope since H5-3a, function-local
        # (the singletons and caches) since H5-3b
        z_not_tls = [n for n, obj in found.items() if n in allow and allow[n][0] == "Z" and not obj.tls]
        # every reloadable shared data object is one copy per zone thread since H5-3d (zone-hosts.md 3.10, treatment
        # V); a host-shared one (treatment S) is class L, behind a snapshot, an atomic or a lock
        v_not_tls = [n for n, obj in found.items() if n in allow and allow[n][0] == "V" and not obj.tls]
        for n in unlisted:
            obj = found[n]
            cls, why = suggest(obj)
            print(f"hs_globals: new writable object, not in {os.path.basename(args.allow)}: {n} "
                  f"({obj.source}, {obj.section}, {obj.size} bytes). Suggested line:\n  {n}\t{cls}\t{why}")
        for n in gone:
            print(f"hs_globals: listed in {os.path.basename(args.allow)} but no longer in the build: {n}")
        for n in z_not_tls:
            obj = found[n]
            where = "function-local" if function_local(n) else "at file scope"
            print(f"hs_globals: class Z object {where} is not thread_local: {n} ({obj.source}, {obj.section}). "
                  f"Make it thread_local (zone-hosts.md 4.1) or classify it again.")
        for n in v_not_tls:
            obj = found[n]
            where = "function-local" if function_local(n) else "at file scope"
            print(f"hs_globals: class V object {where} is not thread_local: {n} ({obj.source}, {obj.section}). "
                  f"Make it thread_local (zone-hosts.md 3.10, treatment V), or host-shared behind a snapshot or a "
                  f"lock (treatment S, class L).")
        if unlisted or gone or z_not_tls or v_not_tls:
            print(f"hs_globals: check FAILED ({len(unlisted)} new, {len(gone)} gone, {len(z_not_tls)} class Z not "
                  f"thread_local, {len(v_not_tls)} class V not thread_local). Classify new objects by zone-hosts.md "
                  f"3.3; a per-zone one must be thread_local or on the zone object.")
            return 1
        print(f"hs_globals: check passed ({len(found)} objects, all listed)")
        print(summary(found, allow))
        return 0

    print(summary(found, allow))
    return 0


if __name__ == "__main__":
    sys.exit(main())
