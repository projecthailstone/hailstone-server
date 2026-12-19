#!/usr/bin/env python3
"""Prints the SQL for the quest store live test's probe scripts (utils/quests/smoke/store_v*.quest).

    probe.py v1 | mariadb <content db>     # write them, marked v1 (then v2 for the edit check)
    probe.py remove | mariadb <content db> # delete them

The scripts exist only in quest_scripts: a Lua player script for Qeynos Hills that requires a module from
lua_modules and the stock items module, and a Lua player script for North Qeynos that checks the converted plugins
load from lua_modules (plugin.lua and lua_modules/plugins).
"""
import sys

PATHS = ["qeytoqrg/player.lua", "lua_modules/hs_store_probe.lua", "qeynos2/v0/player.lua"]


def q(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "\\'") + "'"


def bodies(v):
    return {
        "lua_modules/hs_store_probe.lua": "return { version = '%s' }\n" % v,
        "qeytoqrg/player.lua": (
            "local probe = require('hs_store_probe')\n"
            "local items = require('items')\n"
            "function event_say(e)\n"
            "  if e.message:find('dbquest') then\n"
            "    e.self:Message(15, 'db-lua ' .. probe.version .. ' items=' .. tostring(type(items.check_turn_in)))\n"
            "  end\n"
            "end\n"),
        "qeynos2/v0/player.lua": (
            "local plugin = require('plugin')\n"
            "function event_say(e)\n"
            "  if e.message:find('dbplugin') then\n"
            "    e.self:Message(15, 'db-plugin %s ' .. (type(plugin.check_handin) == 'function' and 'plugins' or 'noplugins'))\n"
            "  end\n"
            "end\n" % v),
    }


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if sys.argv[1] == "remove":
        print("DELETE FROM quest_scripts WHERE path IN (%s);" % ",".join(q(p) for p in PATHS))
        return
    for p, b in bodies(sys.argv[1]).items():
        print("REPLACE INTO quest_scripts (path, body, checksum, updated_by) VALUES (%s, %s, MD5(%s), 'probe');"
              % (q(p), q(b), q(b)))


if __name__ == "__main__":
    main()
