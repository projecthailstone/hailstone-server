from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import tempfile
import unittest

from check_merchant_shop import main, Mismatch, verify


OPEN = "  SHOP: Sample is open, rate 1.0000, tabs 1, 2 items:"
FIRST = "    slot 1: Test token (id 91) price 12 (1 silver 2 copper) stock -1"
LAST = "    slot 3: Test token II (id 92) price 4 (4 copper)"
STOCK = [OPEN, LAST, FIRST]
EXPECTED = {1: 91, 3: 92}
BUY = "  SHOP: buying 1 of Test token (slot 1) for 12 copper"
PACKET = "  SHOP: item packet type 0x64: Test token x1 at 0/22/-1"
RECEIPT = "  SHOP: Test token is in slot 22/-1 (x1)"
START = "  SHOP: coin at zone-in: 0pp 0gp 2sp 0cp (20 copper)"
END = "  SHOP: coin after buying: 0pp 0gp 0sp 8cp (8 copper)"


class MerchantShop(unittest.TestCase):
    def test_stock(self):
        verify(["chat: " + OPEN, *STOCK], EXPECTED)
        verify([OPEN.replace("2 items", "0 items")], {})
        verify([OPEN, FIRST, LAST.replace("id 92", "id 91")], {1: 91, 3: 91})

    def test_missing_duplicate_or_invalid_stock(self):
        with self.assertRaises(Mismatch):
            verify([], {})
        for rows in ([FIRST, LAST], STOCK * 2, [OPEN, FIRST], [OPEN, LAST, LAST],
                     [OPEN, LAST, FIRST.replace("12", "0")], [OPEN, LAST, FIRST.replace("12", "-1")],
                     [OPEN, LAST, FIRST.replace("91", "92")], [OPEN, LAST, FIRST.replace("slot 1", "slot 2")],
                     [OPEN.replace("2 items", "1 items"), LAST, FIRST], [*STOCK, FIRST]):
            with self.subTest(rows=rows), self.assertRaises(Mismatch):
                verify(rows, EXPECTED)

    def test_quest_grant_before_purchase(self):
        grant = "SHOP: got MoneyUpdate (16 bytes): 00 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00"
        rows = [START.replace("20 copper", "0 copper"), grant, *STOCK, BUY, PACKET, END, RECEIPT]
        verify(rows, EXPECTED, 91)
        for invalid in (grant[:-3], grant.replace("02", "03")):
            with self.assertRaises(Mismatch):
                verify([invalid, *rows[2:]], EXPECTED, 91)

    def test_purchase(self):
        verify([START, *STOCK, BUY, PACKET, END, RECEIPT], EXPECTED, 91)
        verify([*STOCK, BUY.replace("1 of", "2 of").replace("12 copper", "24 copper"),
                PACKET.replace("x1", "x2"), RECEIPT.replace("x1", "x3")], EXPECTED, 91)

    def test_wrong_purchase_or_missing_delivery(self):
        for tail in ([], [BUY, PACKET], [BUY, RECEIPT], [BUY, BUY, PACKET, RECEIPT],
                     [PACKET, BUY, RECEIPT], [BUY, RECEIPT, PACKET],
                     [BUY.replace("slot 1", "slot 3"), PACKET, RECEIPT],
                     [BUY.replace("12 copper", "11 copper"), PACKET, RECEIPT],
                     [BUY.replace("token", "token II"), PACKET, RECEIPT],
                     [BUY, PACKET.replace("token", "token II"), RECEIPT],
                     [BUY, PACKET, END.replace("8 copper", "7 copper"), RECEIPT],
                     [BUY, PACKET, RECEIPT.replace("token", "token II")]):
            with self.subTest(tail=tail), self.assertRaises(Mismatch):
                verify([START, *STOCK, *tail], EXPECTED, 91)
        with self.assertRaises(Mismatch):
            verify([*STOCK, BUY, PACKET, RECEIPT], EXPECTED, 92)

    def test_private_cli(self):
        output = io.StringIO()
        with tempfile.TemporaryDirectory() as folder, redirect_stdout(output), redirect_stderr(output):
            path = str(Path(folder) / "private.log")
            args = [path, "1=91", "3=92"]
            self.assertEqual(main(args), 1)
            Path(path).write_text("\n".join([*STOCK, BUY, PACKET, RECEIPT]))
            self.assertEqual(main([*args, "--bought", "91"]), 0)
            self.assertEqual(main([path, "--bought", "92", *args[1:]]), 1)
            self.assertEqual(main([*args, "1=91"]), 1)
            self.assertEqual(main([path, "private"]), 1)
            with self.assertRaises(SystemExit):
                main([*args, "--bought", "private"])
            Path(path).write_text(OPEN.replace("2 items", "0 items"))
            self.assertEqual(main([path]), 0)
        for token in ("private", folder, "Sample", "token", "91", "92"):
            self.assertNotIn(token, output.getvalue())


if __name__ == "__main__":
    unittest.main()
