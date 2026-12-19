#!/usr/bin/env python3
"""Prints the SQL for the quest data live test (docs/server/quest-data.md 11, "Live test (slice 6)").

    data_probe.py v1 QUESTS | mariadb <content db>      # drafts of Tillin and Aenia (marked "(data v1)") and stubs
    data_probe.py v2 QUESTS | mariadb <content db>      # v1, Tillin's 1-fang rule: "Data probe v2", item 13305
    data_probe.py bad QUESTS | mariadb <content db>     # v2, 1-fang reward item 999999999, Aenia "Data probe bad"
    data_probe.py adopt QUESTS | mariadb <content db>   # v2, Tillin's 1-fang reply "Data probe adopt" (data_adopt.sh)
    data_probe.py refuse QUESTS | mariadb <content db>  # scratch faction 99901 and quest qeynos/Data_Probe_Refuse
    data_probe.py refuse_drop QUESTS | mariadb <content db>  # the scratch quest's draft and faction 99901 deleted
    data_probe.py remove QUESTS | mariadb <content db>  # drafts deleted, the original scripts back (and the scratch)

QUESTS is the quests folder the server's quest_scripts came from: the test server's runtime/quests (stock Lua), or
the quests repository (runtime/quests-git) once slice Q8 has converted qeynos and qeynos2; then v1 starts from the
converted drafts and stubs there (lua2data.py's output already), and remove puts them back instead of the Lua. The drafts are
real converter output: utils/quests/convert/lua2data.py --write runs on copies of qeynos/Captain_Tillin.lua and
qeynos2/Aenia_Ghenson.lua (it needs the quest runner's Lua host, QUEST_RUNNER_LUA or build/bin/quest_runner_lua),
then the hand edits above are made on its JSON. refuse and refuse_drop are for the refused undo of slice 7
(quest-data.md 11.6): faction_list is not a content domain, so deleting its scratch row is no unapplied edit, and an
undo that puts back the scratch quest (whose say rule changes faction 99901) is refused by the apply's checks. v1 also writes the converted scripts (the quest.data stubs; Tillin
keeps event_signal in Lua) into quest_scripts; the other stages write only drafts. Nothing is applied: the .quest
files run #content apply.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CONVERT = os.path.normpath(os.path.join(HERE, "..", "convert"))
sys.path.insert(0, CONVERT)
from lua2data import ARG_KEY_ORDER  # noqa: E402

SCRIPTS = ["qeynos/Captain_Tillin.lua", "qeynos2/Aenia_Ghenson.lua"]
TILLIN, AENIA = "qeynos/Captain_Tillin", "qeynos2/Aenia_Ghenson"
_RANK = {k: i for i, k in enumerate(ARG_KEY_ORDER)}
# the refused undo's scratch (slice 7): a faction id no stock content uses, and a quest no script names
SCRATCH, SCRATCH_FACTION, SCRATCH_FACTION_NAME = "qeynos/Data_Probe_Refuse", 99901, "hs_data_probe_refuse"


def q(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "\\'") + "'"


def args_json(obj):
    """A condition's or action's arguments as the store keeps them: compact, in ArgKeyOrder (quest-data.md 11)."""
    keys = sorted((k for k in obj if k != "kind"), key=lambda k: (_RANK.get(k, len(_RANK)), k))
    return "{" + ",".join(json.dumps(k) + ":" + json.dumps(obj[k], ensure_ascii=False, separators=(",", ":"))
                          for k in keys) + "}"


def converted(quests):
    """The two quests as slice Q8 left them in QUESTS (the quests repository after the batch that holds qeynos and
    qeynos2): (documents by name, scripts by path), or None while either is still Lua there."""
    docs, scripts = {}, {}
    for name, p in zip((TILLIN, AENIA), SCRIPTS):
        f = os.path.join(quests, "quest_data", name + ".json")
        s = os.path.join(quests, p)
        if not (os.path.isfile(f) and os.path.isfile(s)):
            return None
        with open(s, encoding="latin-1") as fh:
            scripts[p] = fh.read()
        if "quest.data(" not in scripts[p]:
            return None
        with open(f, encoding="utf-8") as fh:
            docs[name] = json.load(fh)
    return docs, scripts


def convert(quests):
    """lua2data.py --write on copies of the two scripts: (documents by name, converted scripts by path). When QUESTS
    already holds them converted (slice Q8), those are lua2data.py's output already and are used as they are."""
    done = converted(quests)
    if done is not None:
        return done
    work = tempfile.mkdtemp(prefix="data_probe_")
    try:
        # what the runner loads beside a script (the modules and the global folder), as on the server
        for d in ("lua_modules", "plugins", "global"):
            if os.path.isdir(os.path.join(quests, d)):
                shutil.copytree(os.path.join(quests, d), os.path.join(work, d))
        for p in SCRIPTS:
            src = os.path.join(quests, p)
            if not os.path.isfile(src):
                sys.exit("data_probe: %s does not exist" % src)
            os.makedirs(os.path.dirname(os.path.join(work, p)), exist_ok=True)
            shutil.copyfile(src, os.path.join(work, p))
        r = subprocess.run([sys.executable, os.path.join(CONVERT, "lua2data.py"), work] + SCRIPTS + ["--write"],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode != 0:
            sys.exit("data_probe: lua2data.py --write failed:\n" + r.stdout + r.stderr)
        docs, scripts = {}, {}
        for name in (TILLIN, AENIA):
            f = os.path.join(work, "quest_data", name + ".json")
            if not os.path.isfile(f):
                sys.exit("data_probe: lua2data.py did not convert %s:\n%s%s" % (name, r.stdout, r.stderr))
            with open(f, encoding="utf-8") as fh:
                docs[name] = json.load(fh)
        for p in SCRIPTS:
            with open(os.path.join(work, p), encoding="latin-1") as fh:
                scripts[p] = fh.read()
            if "quest.data(" not in scripts[p]:
                sys.exit("data_probe: the converted %s has no quest.data call" % p)
        return docs, scripts
    finally:
        shutil.rmtree(work, ignore_errors=True)


def hail_reply(doc):
    """The first say action of the first say rule that answers "hail"."""
    for rule in doc.get("say", []):
        if any(k.get("text", "").lower() == "hail" for k in rule.get("keywords", [])):
            for a in rule.get("actions", []):
                if a.get("kind") == "say":
                    return a
    sys.exit("data_probe: %s has no hail reply" % doc["name"])


def one_fang(doc):
    for rule in doc.get("trade", []):
        if rule.get("items") == [{"item": 13915, "count": 1}]:
            return rule
    sys.exit("data_probe: %s has no one-fang rule" % doc["name"])


def stage(docs, name):
    tillin, aenia = docs[TILLIN], docs[AENIA]
    for d in (tillin, aenia):
        hail_reply(d)["text"] += " (data v1)"
    if name == "v1":
        return
    fang = one_fang(tillin)
    for a in fang["actions"]:
        if a.get("kind") == "say":
            a["text"] = "Data probe v2"
        elif a.get("kind") == "item" and a.get("item") == 10070:
            a["item"] = 13305
    if name == "v2":
        return
    if name == "adopt":
        for a in fang["actions"]:
            if a.get("kind") == "say":
                a["text"] = "Data probe adopt"
        return
    if name == "bad":
        for a in fang["actions"]:
            if a.get("kind") == "item" and a.get("item") == 13305:
                a["item"] = 999999999
        hail_reply(aenia)["text"] = "Data probe bad"
        return
    sys.exit("data_probe: unknown stage " + name)


def draft_sql(doc):
    name = doc["name"]
    out = ["DELETE FROM hs_quest WHERE name = %s;" % q(name),
           "INSERT INTO hs_quest (name, title, return_items, enabled, notes, updated_by) VALUES (%s, %s, %s, %d, %s, "
           "'data_probe');" % (q(name), q(doc.get("title", "")), q(doc.get("return_items", "rule")),
                               1 if doc.get("enabled", True) else 0, q(doc.get("notes", "")))]
    for event in ("say", "trade"):
        for seq, rule in enumerate(doc.get(event, []), 1):
            money = rule.get("money", {})
            out.append(
                "INSERT INTO hs_quest_rule (quest_id, `event`, seq, `stop`, cond_when, platinum, gold, silver, copper, "
                "note) SELECT id, '%s', %d, %d, %s, %d, %d, %d, %d, %s FROM hs_quest WHERE name = %s;"
                % (event, seq, 1 if rule.get("stop", True) else 0, q(rule.get("conditions_when", "before")),
                   money.get("platinum", 0), money.get("gold", 0), money.get("silver", 0), money.get("copper", 0),
                   q(rule.get("note", "")), q(name)))
            rule_of = ("FROM hs_quest_rule r JOIN hs_quest x ON x.id = r.quest_id WHERE x.name = %s AND r.`event` = "
                       "'%s' AND r.seq = %d" % (q(name), event, seq))
            for k, kw in enumerate(rule.get("keywords", []), 1):
                out.append("INSERT INTO hs_quest_keyword (rule_id, seq, `match`, `text`) SELECT r.id, %d, %s, %s %s;"
                           % (k, q(kw.get("match", "contains")), q(kw["text"]), rule_of))
            for it in rule.get("items", []):
                out.append("INSERT INTO hs_quest_handin (rule_id, item_id, `count`) SELECT r.id, %d, %d %s;"
                           % (it["item"], it.get("count", 1), rule_of))
            for table, key in (("hs_quest_cond", "conditions"), ("hs_quest_action", "actions")):
                for k, c in enumerate(rule.get(key, []), 1):
                    out.append("INSERT INTO %s (rule_id, seq, kind, args) SELECT r.id, %d, %s, %s %s;"
                               % (table, k, q(c["kind"]), q(args_json(c)), rule_of))
    return out


def script_sql(path, body):
    return "REPLACE INTO quest_scripts (path, body, checksum, updated_by) VALUES (%s, %s, MD5(%s), 'data_probe');" % (
        q(path), q(body), q(body))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    name, quests = sys.argv[1], sys.argv[2]
    out = ["START TRANSACTION;"]
    # the scratch faction row, only if it is ours (another row of that id is left alone, and the insert then fails)
    drop_faction = "DELETE FROM faction_list WHERE id = %d AND name = %s;" % (SCRATCH_FACTION, q(SCRATCH_FACTION_NAME))
    if name == "refuse":
        out.append(drop_faction)
        out.append("INSERT INTO faction_list (id, name, base) VALUES (%d, %s, 0);"
                   % (SCRATCH_FACTION, q(SCRATCH_FACTION_NAME)))
        out += draft_sql({
            "name": SCRATCH, "title": "Data probe refuse",
            "say": [{"keywords": [{"match": "contains", "text": "data probe refuse"}],
                     "actions": [{"kind": "faction", "form": "quest", "faction": SCRATCH_FACTION, "value": 1,
                                  "temp": 0}]}],
        })
    elif name == "refuse_drop":
        out.append("DELETE FROM hs_quest WHERE name = %s;" % q(SCRATCH))
        out.append(drop_faction)
    elif name == "remove":
        out.append("DELETE FROM hs_quest WHERE name IN (%s, %s, %s);" % (q(TILLIN), q(AENIA), q(SCRATCH)))
        out.append(drop_faction)
        # QUESTS as it is: the stock Lua, or (after slice Q8 converted them) the converted drafts and stubs
        done = converted(quests)
        if done is not None:
            for n in (TILLIN, AENIA):
                out += draft_sql(done[0][n])
        for p in SCRIPTS:
            with open(os.path.join(quests, p), encoding="latin-1") as fh:
                out.append(script_sql(p, fh.read()))
    else:
        docs, scripts = convert(quests)
        stage(docs, name)
        for n in (TILLIN, AENIA):
            out += draft_sql(docs[n])
        if name == "v1":
            out += [script_sql(p, scripts[p]) for p in SCRIPTS]
    out.append("COMMIT;")
    sys.stdout.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
