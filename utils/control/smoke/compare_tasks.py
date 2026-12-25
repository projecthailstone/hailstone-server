"""Compare complete private beta task snapshots with HS Control offline.

Beta keys: tasks, task_activities, tasksets and restrictions (class support).
Control keys: all (flattened pages), details (task ID to full GET response)
and searches (URL query to page). Reports contain no task data.
"""

import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
from urllib.parse import parse_qsl


TASK = """id type duration duration_code title description reward_text reward_id_list
cash_reward exp_reward reward_method reward_points reward_point_type min_level max_level
level_spread min_players max_players repeatable faction_reward completion_emote
replay_timer_group replay_timer_seconds request_timer_group request_timer_seconds
dz_template_id lock_activity_id faction_amount enabled""".split()
ACTIVITY = """taskid activityid req_activity_id step activitytype target_name goalmethod
goalcount description_override npc_match_list item_id_list item_list dz_switch_id
min_x min_y min_z max_x max_y max_z skill_list spell_list zones zone_version optional
list_group""".split()
SET = ["id", "taskid"]
COORDS = {"min_x", "min_y", "min_z", "max_x", "max_y", "max_z"}


class Mismatch(ValueError):
    """Diagnostics must be static or use only known schema field names."""


def check(condition, message):
    if not condition:
        raise Mismatch(message)


def compare_row(row, actual, fields, label):
    check(set(row) == set(actual) == set(fields), f"{label} columns differ")
    for field in fields:
        value, got = row[field], actual[field]
        if field in COORDS and value is not None:
            # Beta returns numeric JSON while the DB driver returns FLOAT text.
            matches = (isinstance(got, str) and math.isfinite(value) and
                       math.isclose(value, float(got), rel_tol=5e-6, abs_tol=1e-7))
        else:
            matches = got == (None if value is None else str(value))
        check(matches, f"{label} {field} differs")


def children(rows, key, tasks):
    result = defaultdict(list)
    seen = set()
    for row in rows:
        task = int(row["taskid"])
        if not task and key == "id":
            # A taskset marker enables all its tasks. It has no task detail.
            continue
        check(task in tasks, "Unmatched child in beta export")
        pair = (task, int(row[key]))
        check(pair not in seen, "Duplicate task child key")
        seen.add(pair)
        result[task].append(row)
    for group in result.values():
        group.sort(key=lambda row: int(row[key]))
    return result


def compare(beta, control):
    tasks = {int(r["id"]): r for r in beta["tasks"] if int(r["id"]) > 0}
    check(tasks and len(tasks) == len(beta["tasks"]), "Empty or invalid task directory")
    check(beta["restrictions"]["supported"] is False and beta["restrictions"]["allowed_classes"] == 0,
          "Class restrictions require engine support")
    acts = children(beta["task_activities"], "activityid", tasks)
    sets = children(beta["tasksets"], "id", tasks)
    expected = []
    for key in sorted(tasks):
        row = tasks[key]
        expected.append({field: "" if row[field] is None else str(row[field])
                         for field in ("id", "title", "type", "enabled")} |
                        {"activities": str(len(acts[key]))})
    check(control["all"] == expected, "Task directory order, fields or counts differ")
    check(set(control["details"]) == {str(key) for key in tasks}, "Task detail coverage differs")
    for key, row in tasks.items():
        detail = control["details"][str(key)]
        check(set(detail) == {"row", "activities", "sets", "classRestrictions"} and
              detail["classRestrictions"] is False, "Task detail contract differs")
        compare_row(row, detail["row"], TASK, "Task")
        for field, group, columns in (("activities", acts[key], ACTIVITY), ("sets", sets[key], SET)):
            check(len(group) == len(detail[field]), f"Task {field} count differs")
            for src, got in zip(group, detail[field]):
                compare_row(src, got, columns, field)

    check(control["searches"], "Missing task search pages")
    next_id = "" if max(tasks) >= 2147483647 else str(max(tasks) + 1)
    for query, page in control["searches"].items():
        params = dict(parse_qsl(query.split("?", 1)[-1]))
        q = params.get("q", "").casefold()
        numeric = str(int(q)) if q.isascii() and q.isdigit() else ""
        found = [r for r in expected if q in r["title"].casefold() or r["id"] == numeric]
        offset, limit = int(params.get("offset", 0)), int(params.get("limit", 25))
        check(page == {"total": len(found), "nextId": next_id, "items": found[offset:offset + limit]},
              "Filtered task page or ID suggestion differs")
    return len(tasks), sum(map(len, acts.values())), sum(map(len, sets.values())), len(control["searches"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("beta", type=Path)
    parser.add_argument("control", type=Path)
    args = parser.parse_args()
    try:
        counts = compare(json.loads(args.beta.read_bytes()), json.loads(args.control.read_bytes()))
    except Mismatch as error:
        parser.exit(1, f"{error}\n")
    except (ValueError, KeyError, TypeError, AttributeError, OSError, OverflowError, RecursionError):
        parser.exit(1, "Missing or malformed task snapshot\n")
    print("Matched %d tasks, %d activities, %d taskset links and %d filtered pages" % counts)


if __name__ == "__main__":
    main()
