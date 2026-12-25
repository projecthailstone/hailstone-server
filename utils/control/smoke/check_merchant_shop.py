"""Check one private playprobe --shop transcript without echoing its contents."""

import argparse
from pathlib import Path
import re
import struct
import sys


class Mismatch(Exception):
    """Only fixed, public diagnostics belong here."""


def verify(lines, expected, bought=None):
    opened = False
    stock = {}
    balance = None
    purchase = None
    delivered = received = False
    for line in lines:
        line = line.strip()
        if line.startswith("SHOP: ") and " is open, rate " in line:
            header = re.fullmatch(r"SHOP: .* is open, rate -?\d+\.\d+, tabs -?\d+, (\d+) items:", line)
            if opened or not header or int(header[1]) != len(expected):
                raise Mismatch("unexpected shop header or count")
            opened = True
        elif line.startswith("slot "):
            row = re.fullmatch(r"slot (\d+): (.+) \(id (\d+)\) price (\d+) \(.*\)(?: stock -?\d+)?", line)
            if not opened or not row:
                raise Mismatch("unexpected stock line")
            slot, item, price = int(row[1]), int(row[3]), int(row[4])
            if slot in stock or expected.get(slot) != item or price <= 0:
                raise Mismatch("unexpected slot, item or price")
            stock[slot] = (item, row[2], price)
        elif bought is not None:
            coin = re.fullmatch(r"SHOP: coin (at zone-in|after selling|after buying): .* \((-?\d+) copper\)", line)
            # A fixture quest can grant money after the initial zone-in snapshot.
            if not purchase and line.startswith("SHOP: got MoneyUpdate"):
                update = re.fullmatch(r"SHOP: got MoneyUpdate \(16 bytes\): ((?:[a-fA-F0-9]{2} ){15}[a-fA-F0-9]{2})", line)
                if not update:
                    raise Mismatch("malformed balance update")
                pp, gp, sp, cp = struct.unpack("<4I", bytes.fromhex(update[1]))
                balance = pp * 1000 + gp * 100 + sp * 10 + cp
            elif coin:
                if coin[1] != "after buying":
                    balance = int(coin[2])
                elif not purchase or (balance is not None and balance - int(coin[2]) != purchase[2]):
                    raise Mismatch("unexpected purchase charge")
            elif line.startswith("SHOP: buying "):
                buy = re.fullmatch(r"SHOP: buying (\d+) of (.+) \(slot (\d+)\) for (\d+) copper", line)
                if purchase or not buy or int(buy[3]) not in stock or len(stock) != len(expected):
                    raise Mismatch("unexpected purchase")
                item, name, price = stock[int(buy[3])]
                quantity, total = int(buy[1]), int(buy[4])
                if item != bought or name != buy[2] or quantity < 1 or total != quantity * price:
                    raise Mismatch("unexpected purchase item or price")
                purchase = (name, quantity, total)
            elif purchase:
                packet = re.fullmatch(r"SHOP: item packet type (?:0x[0-9a-f]+|0): (.+) x(\d+) at -?\d+/-?\d+/-?\d+", line)
                receipt = re.fullmatch(r"SHOP: (.+) is in slot -?\d+/-?\d+ \(x(\d+)\)", line)
                if packet and packet[1] == purchase[0] and int(packet[2]) >= purchase[1]:
                    delivered = True
                if delivered and receipt and receipt[1] == purchase[0] and int(receipt[2]) >= purchase[1]:
                    received = True
    if not opened or len(stock) != len(expected):
        raise Mismatch("missing shop or incomplete stock")
    if bought is not None and not received:
        raise Mismatch("purchase or delivery unconfirmed")


class Parser(argparse.ArgumentParser):
    def error(self, message):
        self.exit(2, "Invalid arguments. Use --help for usage.\n")


def main(argv=None):
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("log", type=Path)
    parser.add_argument("slots", metavar="SLOT=ITEMID", nargs="*")
    parser.add_argument("--bought", metavar="ITEM_ID", type=int)
    args = parser.parse_intermixed_args(argv)
    try:
        expected = {}
        for pair in args.slots:
            match = re.fullmatch(r"([0-9]+)=([0-9]+)", pair)
            if not match or int(match[1]) in expected or int(match[2]) == 0:
                raise Mismatch("invalid or duplicate slot argument")
            expected[int(match[1])] = int(match[2])
        if args.bought is not None and args.bought not in expected.values():
            raise Mismatch("purchase missing from expected stock")
        with args.log.open(encoding="utf-8", errors="surrogateescape") as stream:
            verify(stream, expected, args.bought)
    except Mismatch as error:
        print(f"Shop check failed: {error}", file=sys.stderr)
        return 1
    except (OSError, ValueError):
        print("Shop check failed: unreadable log or malformed number", file=sys.stderr)
        return 1
    print("Shop stock and purchase verified" if args.bought else "Shop stock verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
