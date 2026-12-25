"""Check the spell list probe described in gui.md against a private client log."""

import argparse
from pathlib import Path
import re


def verify(lines):
    baseline = [(12, 2, 4), (9, 2, 2)]
    original = [(12, 2, 4), (6, 256, 3), (9, 2, 2)]
    revised = [(6, 256, 7), *baseline]
    expected = [("Amberwisp", baseline), ("Cedarwisp", original),
                ("Amberwisp", revised), ("Cedarwisp", revised),
                ("Amberwisp", baseline), ("Cedarwisp", original)]
    groups = []
    pending = None
    for line in lines:
        header = re.search(r"chat: (Amberwisp|Cedarwisp) has (\d+) AI spells\.", line)
        spell = re.search(r"chat: Spell (\d+) \| Name: .* \((\d+)\) Type: (\d+) Mana Cost:", line)
        priority = re.search(r"chat: Spell (\d+) \| Priority: (-?\d+) Recast Delay:", line)
        if header:
            if pending or len(groups) >= len(expected) or int(header[2]) != len(expected[len(groups)][1]):
                raise ValueError("unexpected NPC spell count")
            groups.append((header[1], []))
        elif spell:
            if pending or not groups or int(spell[1]) != len(groups[-1][1]) + 1:
                raise ValueError("unexpected spell slot")
            pending = spell
        elif priority:
            if not pending or pending[1] != priority[1]:
                raise ValueError("unmatched priority")
            groups[-1][1].append((int(pending[2]), int(pending[3]), int(priority[2])))
            pending = None
    if pending or groups != expected:
        raise ValueError("unexpected spell list, order, type or priority")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    with parser.parse_args().log.open(errors="replace") as stream:
        verify(stream)
    print("Matched six NPC lists before publication, after reload and after revert")
