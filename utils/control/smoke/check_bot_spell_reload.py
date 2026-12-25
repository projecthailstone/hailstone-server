"""Check the five bot spell publication phases in a private game probe log."""

import argparse
from pathlib import Path
import re


def verify(lines):
    expected = [(1, False), (2, True), (2, False), (2, True), (1, False)]
    entity = None
    calls = []
    level = None
    waiting = False
    grouped = finished = False
    for line in lines:
        if "QUEST FAIL" in line:
            raise ValueError("client assertion failed")
        if "QUEST PASS" in line and "group:" in line and "Skyward" in line:
            grouped = True
        if "QUEST SUMMARY:" in line and ", 0 failed," in line:
            finished = True
        marker = re.search(r"chat: BOT_PRESENT_(\d+)", line)
        summary = re.search(r"chat: .*?Cleric \[#2\] - Level (\d+)", line)
        if marker:
            if not grouped or waiting or (entity and entity != marker[1]):
                raise ValueError("missing group or changed bot entity")
            entity = marker[1]
            waiting = True
        elif summary:
            if not waiting or level is not None:
                raise ValueError("unexpected minimum level report")
            level = int(summary[1])
        elif ("chat: Skyward casted [True North] on Skyward." in line or
              "chat: No bots are capable of casting [True North]" in line):
            if level is None:
                raise ValueError("missing minimum level")
            calls.append((level, "Skyward casted" in line))
            waiting = False
            level = None
    if waiting or not finished or calls != expected:
        raise ValueError("incomplete or incorrect bot cast and rollback sequence")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    with parser.parse_args().log.open(errors="replace") as stream:
        verify(stream)
    print("Matched one grouped bot across five spell lists and command summaries")
