#!/usr/bin/env python3
"""Offline verifier for set / replace / clear chat-join playprobe logs."""

import os
import re
import stat
import sys

MAX_BYTES = 1 << 20
JOIN = "MARKET: /join Fixturehall"
FINAL = "final state: disconnected Camped out."
EVENTS = {
    JOIN: "bare",
    "chat: Incorrect password for channel Fixturehall": "reject",
    "chat: Channels: 1=Fixturehall(1)": "channels",
    "chat: Channel Fixturehall(1) members:": "members",
    "chat: Channel Fixturehall op-list: (Owner=*System*)": "ops",
    FINAL: "final",
}
SUCCESS = ["channels", "members", "ops", "final"]
PROTECTED = ["bare", "reject", "keyed", *SUCCESS]
CLEARED = ["bare", *SUCCESS]


def read_log(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as handle:
        if not stat.S_ISREG(os.fstat(handle.fileno()).st_mode):
            raise ValueError
        data = handle.read(MAX_BYTES + 1)
    if len(data) > MAX_BYTES:
        raise ValueError
    return data.decode("utf-8")


def parse(text):
    events, password = [], None
    for raw in text.split("\n"):
        line = raw.strip()
        if line in EVENTS:
            events.append(EVENTS[line])
        elif line.startswith(JOIN + ":"):
            password = line[len(JOIN) + 1:]
            events.append("keyed" if re.fullmatch(r"\S+", password) else "bad")
        elif line.startswith((JOIN + " ", "final state:")):
            events.append("bad")
    return events, password


def verify(paths):
    if len(paths) != 3:
        return False
    logs = [parse(read_log(path)) for path in paths]
    (set_events, set_pw), (new_events, new_pw), (clear_events, _) = logs
    return (
        set_events == PROTECTED
        and new_events == PROTECTED
        and clear_events == CLEARED
        and set_pw != new_pw
    )


def main():
    try:
        ok = verify(sys.argv[1:])
    except Exception:  # Never expose paths or log content in a traceback.
        ok = False
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
