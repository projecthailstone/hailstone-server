#!/usr/bin/env python3
"""Checks a test character is in a sane state (step 4 wave 8 slice W7F, docs/server/quest-data.md 11.9).

    char_check.py CHAR [--level=100 | --died-at=100] [--worn=0]

Reads the player tables (and items, rule_values) through MARIADB (the client command for the database that holds
character_data, as one string; default: mariadb; never printed). Prints one PASS, WARN or FAIL line per check and
exits 1 when any check failed:

  - the character exists and is at --level;
  - or, with --died-at=N (the character died once at the start of level N, w7f_death.quest): the level the death
    rules give, printed with the rules (Character:DeathKeepLevel, UseDeathExpLossMult, DeathExpLossMultiplier,
    DeathExpLossLevel, DeathExpLossMaxLevel, Zone:LevelBasedEXPMods): N when it keeps the level or loses nothing,
    N - 1 with the stock loss (level * level / 18 * 12000), and with a percentage loss or level_exp_mods any level
    from 2 to N. Level 1 is always a FAIL (the int32 bug of common/hs_death_exp.h);
  - its experience lies in that level, by Client::GetEXPForLevel's stock curve (float math, with
    Character:UseOldRaceExpPenalties and UseOldClassExpPenalties from rule_values, RULESET, default 1): at least the
    level's start and, below Character:MaxLevel, below the next level's start. An add-on formula "xp.for_level"
    would change the curve: none is loaded on the test server;
  - it wears something (not with --worn=0: a throwaway character), and every worn or carried item exists, is not above its level (reqlevel) and fits its class
    and race;
  - no corpse of it still holds items (WARN: gear left on a corpse; an empty or rezzed corpse is fine).

Read only: it writes nothing. The fix for a level 100 character whose experience is off is `#level 100` in game
(Client::SetLevel with command=true sets the experience to the level's start).
"""
import os
import shlex
import struct
import subprocess
import sys

PLAYER_RACE_BITS = {1: 1, 2: 2, 3: 4, 4: 8, 5: 16, 6: 32, 7: 64, 8: 128, 9: 256, 10: 512, 11: 1024, 12: 2048,
                    128: 4096, 130: 8192, 330: 16384, 522: 32768}
TROLL, OGRE, BARBARIAN, HALFLING, IKSAR = 9, 10, 2, 11, 128
WORN_LAST = 22  # slots 0-22 are worn (charm .. ammo); 23-32 general; bags and bank above


def f32(x):
    """x rounded to a C float, as the zone's float arithmetic does."""
    return struct.unpack("f", struct.pack("f", x))[0]


def exp_for_level(level, race=0, cls=0, race_pen=False, class_pen=False):
    """Client::GetEXPForLevel (zone/exp.cpp) without an add-on formula: the same float steps."""
    lm1 = level - 1
    for top, m in ((31, 1.0), (36, 1.1), (41, 1.2), (46, 1.3), (52, 1.4), (53, 1.5), (54, 1.6), (55, 1.7), (56, 1.9),
                   (57, 2.1), (58, 2.3), (59, 2.5), (60, 2.7), (61, 3.0)):
        if level < top:
            mod = m
            break
    else:
        mod = 3.1
    mod = f32(f32(mod) * 1000)
    base = f32(lm1 * lm1 * lm1)
    final = int(f32(base * mod)) & 0xFFFFFFFF
    if race_pen:
        rm = {TROLL: 1.2, IKSAR: 1.2, OGRE: 1.15, BARBARIAN: 1.05, HALFLING: 0.95}.get(race, 1.0)
        final = int(f32(final * f32(rm)))
    if class_pen:
        # Paladin 3, Shadow Knight 5, Ranger 4, Bard 8; Monk 7; Wizard 12, Enchanter 14, Magician 13, Necromancer 11;
        # Rogue 9; Warrior 1
        cm = {3: 1.4, 5: 1.4, 4: 1.4, 8: 1.4, 7: 1.2, 12: 1.1, 14: 1.1, 13: 1.1, 11: 1.1, 9: 0.91, 1: 0.9}.get(cls, 1.0)
        final = int(f32(final * f32(cm)))
    return final


def query(sql):
    cmd = shlex.split(os.environ.get("MARIADB", "mariadb")) + ["--batch", "--skip-column-names"]
    r = subprocess.run(cmd, input=sql, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit("FAIL mariadb: " + (r.stderr.strip().splitlines() or ["exit %d" % r.returncode])[-1])
    return [line.split("\t") for line in r.stdout.splitlines() if line]


def q(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "\\'") + "'"


def rule(name, default, ruleset):
    rows = query("SELECT rule_value FROM rule_values WHERE ruleset_id = %d AND rule_name = %s;" % (ruleset, q(name)))
    return rows[0][0] if rows else default


def truthy(v):
    return v.lower() in ("true", "1")


def death_levels(n, ruleset):
    """The levels (lowest, highest, why) a character at the start of level n can be at after one death (not a GM;
    zone/attack.cpp Client::Death), by the rule values."""
    keep = truthy(rule("Character:DeathKeepLevel", "false", ruleset))
    mult = truthy(rule("Character:UseDeathExpLossMult", "false", ruleset))
    mult_v = rule("Character:DeathExpLossMultiplier", "3", ruleset)
    loss_lo = int(rule("Character:DeathExpLossLevel", "10", ruleset))
    loss_hi = int(rule("Character:DeathExpLossMaxLevel", "255", ruleset))
    mods = truthy(rule("Zone:LevelBasedEXPMods", "false", ruleset))
    rules = "DeathKeepLevel=%s UseDeathExpLossMult=%s DeathExpLossMultiplier=%s DeathExpLossLevel=%d " \
            "DeathExpLossMaxLevel=%d LevelBasedEXPMods=%s" % (keep, mult, mult_v, loss_lo, loss_hi, mods)
    print("INFO death rules (ruleset %d): %s" % (ruleset, rules))
    if n < loss_lo or n > loss_hi:
        return n, n, "no loss at this level"
    if keep:
        return n, n, "DeathKeepLevel: the loss stops at the level's start"
    if mult or mods:
        return 2, n, "percentage loss or level_exp_mods: any level but 1"
    return n - 1, n - 1, "stock loss from the level's start"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
    if len(args) != 1:
        sys.exit(__doc__)
    name, want_level = args[0], int(opts.get("level", "100"))
    died_at = int(opts["died-at"]) if "died-at" in opts else None
    ruleset = int(os.environ.get("RULESET", "1"))
    failed = False

    def ok(msg):
        print("PASS " + msg)

    def bad(msg):
        nonlocal failed
        failed = True
        print("FAIL " + msg)

    rows = query("SELECT id, level, race, class, exp, aa_exp FROM character_data WHERE name = %s AND deleted_at IS NULL;"
                 % q(name))
    if not rows:
        bad("%s: no such character" % name)
        return 1
    cid, level, race, cls, exp, aa_exp = (int(v) for v in rows[0])

    if died_at is None:
        (ok if level == want_level else bad)("%s level %d (want %d)" % (name, level, want_level))
    else:
        lo_level, hi_level, why = death_levels(died_at, ruleset)
        (ok if lo_level <= level <= hi_level and level > 1 else bad)("%s level %d after a death at %d (want %s: %s)" % (
            name, level, died_at, str(lo_level) if lo_level == hi_level else "%d-%d" % (lo_level, hi_level), why))

    race_pen = rule("Character:UseOldRaceExpPenalties", "false", ruleset).lower() in ("true", "1")
    class_pen = rule("Character:UseOldClassExpPenalties", "false", ruleset).lower() in ("true", "1")
    max_level = int(rule("Character:MaxLevel", "65", ruleset))
    lo = exp_for_level(level, race, cls, race_pen, class_pen)
    hi = exp_for_level(level + 1, race, cls, race_pen, class_pen)
    at_max = level >= max_level
    inside = exp >= lo and (at_max or exp < hi)
    (ok if inside else bad)("exp %d in level %d: [%d, %s)%s (aa_exp %d)" % (
        exp, level, lo, "-" if at_max else str(hi), " at Character:MaxLevel %d" % max_level if at_max else "", aa_exp))
    if exp > 0x7FFFFFFF:
        print("INFO exp is above INT32_MAX: a death before the W7F fix (common/hs_death_exp.h) set it to level 1")

    items = query("""SELECT i.slot_id, i.item_id, IFNULL(t.Name, ''), IFNULL(t.reqlevel, -1), IFNULL(t.classes, -1),
        IFNULL(t.races, -1) FROM inventory i LEFT JOIN items t ON t.id = i.item_id
        WHERE i.character_id = %d AND i.item_id > 0 ORDER BY i.slot_id;""" % cid)
    worn = [r for r in items if int(r[0]) <= WORN_LAST]
    need_worn = opts.get("worn", "1") != "0"
    (ok if worn or not need_worn else bad)("%d worn items, %d items in all" % (len(worn), len(items)))
    race_bit = PLAYER_RACE_BITS.get(race, 0)
    unusable = []
    for slot, item, iname, req, classes, races in items:
        slot, req, classes, races = int(slot), int(req), int(classes), int(races)
        if req < 0:
            unusable.append("slot %d item %s: not in items" % (slot, item))
            continue
        if slot > WORN_LAST:
            continue  # carried: only its existence matters
        why = []
        if req > level:
            why.append("reqlevel %d" % req)
        if cls and classes != 65535 and not (classes >> (cls - 1)) & 1:
            why.append("class %d not in %d" % (cls, classes))
        if race_bit and races != 65535 and not races & race_bit:
            why.append("race %d not in %d" % (race, races))
        if why:
            unusable.append("slot %d %s (%s): %s" % (slot, iname, item, ", ".join(why)))
    if unusable:
        bad("unusable gear:\n  " + "\n  ".join(unusable))
    else:
        ok("every worn item fits level %d, class and race; every item exists" % level)

    corpses = query("""SELECT c.id, c.zone_id, c.is_rezzed, c.is_buried, c.time_of_death, COUNT(ci.item_id)
        FROM character_corpses c LEFT JOIN character_corpse_items ci ON ci.corpse_id = c.id
        WHERE c.charid = %d GROUP BY c.id ORDER BY c.id;""" % cid)
    full = [r for r in corpses if int(r[5]) > 0]
    if full:
        print("WARN corpses still holding items (gear left behind; #corpse or a summon gets it back):")
        for c in full:
            print("  corpse %s zone %s rezzed %s buried %s died %s: %s items" % tuple(c))
    else:
        ok("%d corpses, none holding items" % len(corpses))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
