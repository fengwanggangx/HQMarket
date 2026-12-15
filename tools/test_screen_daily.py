import datetime as dt
import sqlite3
import io
import zipfile
import unittest

import json
import tempfile
from pathlib import Path
from trading_calendar import TradingCalendar
from screen_daily import DAY, archive_history, refresh, verify_archive, windows


class DailyTests(unittest.TestCase):
    def setUp(self):
        self.calendar = TradingCalendar("20260101;20261001-20261007;")
        self.session = dt.date(2026, 12, 14)
        self.key = ("000001", 2)
        self.stamp = 20261214
    def test_archive_units_and_cutoff(self):
        raw = b"".join(DAY.pack(d, 111, 123, 110, 120, 0, 10000, 0)
                       for d in (20261207, 20261208, 20261209, 20261210, 20261211, 20261214))
        history = archive_history(raw, self.stamp, 20261211, self.calendar)
        self.assertEqual(len(history), 5)
        self.assertEqual(list(windows(self.stamp, self.key, history))[-1][-2:], (1230000, 50000))
        for invalid in (raw[:-1], raw[:32], raw + raw):
            with self.assertRaises(ValueError):
                archive_history(invalid, self.stamp, 20261211, self.calendar)

    def test_archive_both_exchange_closes(self):
        stamp = int(dt.datetime(2026, 12, 14, 6, tzinfo=dt.timezone.utc).timestamp()*1000)
        quotes = [[code, ex, "tencent", stamp, 0, 0, 0, 0, 0, 12000, 0, 0, 4]
                  for code, ex in (("000001", 1), ("399001", 2))]
        with zipfile.ZipFile(io.BytesIO(), "w") as archive:
            for name in ("sh000001.day", "sz399001.day"):
                archive.writestr(name, DAY.pack(20261211, 111, 123, 110, 120, 0, 10000, 0))
            def verify():
                return verify_archive(archive, archive.NameToInfo, [None]*5 + [quotes], self.stamp)
            self.assertEqual(verify(), 20261211)
            quotes[1][9] += 1
            with self.assertRaises(ValueError):
                verify()
            quotes[1][9] -= 1
            quotes[0][3] -= 86400000
            with self.assertRaises(ValueError):
                verify()


    def test_calendar(self):
        root = Path(__file__).resolve().parents[1] / "HQMarket/exec"
        for mode in ("debug", "release"):
            cn = TradingCalendar.load(root / mode)
            hk = TradingCalendar.load(root / mode, hk=True)
            self.assertEqual(cn.previous(dt.date(2026, 10, 8)), dt.date(2026, 9, 30))
            self.assertEqual(hk.previous(dt.date(2026, 10, 8)), dt.date(2026, 10, 7))
            self.assertFalse(hk.is_open(dt.date(2026, 10, 19)))
            self.assertTrue(cn.is_open(dt.date(2026, 10, 19)))
            self.assertFalse(cn.is_open(dt.date(2026, 10, 10)))
            with self.assertRaises(ValueError):
                cn.previous(dt.date(2026, 1, 5))
        for invalid in ("20260230", "20260217-20260215", "2026", ""):
            with self.assertRaises(ValueError):
                TradingCalendar(invalid)

    def test_local_import(self):
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        inbox = Path(folder.name)
        stamp = int(dt.datetime(2026, 12, 13, 16, tzinfo=dt.timezone.utc).timestamp()*1000)
        quotes = [[code, ex, "tencent", stamp, 0, 0, 0, 0, 0, 12000, 0, 0, 4]
                  for code, ex in (("000001", 1), ("399001", 2))]
        snapshot = [None]*3 + [stamp, [["000001", 2, 1]], quotes]
        db.execute("CREATE TABLE sync_state(dataset,cursor)")
        db.execute("INSERT INTO sync_state VALUES('market_snapshot_cn_v3',?)", (json.dumps(snapshot),))
        db.commit()

        def package(days, close=120):
            tmp = inbox / "upload.part"
            with zipfile.ZipFile(tmp, "w") as archive:
                for name in ("sh000001.day", "sz399001.day"):
                    archive.writestr(name, DAY.pack(20261211, 111, 123, 110, close, 0, 10000, 0))
                archive.writestr("sz/lday/sz000001.day", b"".join(
                    DAY.pack(20261200+d, 111, 123, 110, 120, 0, 10000, 0) for d in days))
            tmp.replace(inbox / "20261214.zip")

        def run():
            return refresh(db, inbox, self.session, self.calendar)

        self.assertIn("Waiting", run())
        package([10, 11])
        self.assertEqual(refresh(db, inbox, self.session, TradingCalendar("20261214")), "Market closed")
        with self.assertRaises(ValueError):
            refresh(db, inbox, self.session, TradingCalendar("20261211"))
        self.assertIn("imported=1", run())
        self.assertIn("Already", run())
        for days, close in [([10], 120), ([11], 121)]:
            package(days, close)
            with self.assertRaises(ValueError):
                run()
        db.execute("CREATE TRIGGER fail BEFORE INSERT ON hq_screen_window BEGIN SELECT RAISE(ABORT,'fail'); END")
        package([11])
        with self.assertRaises(sqlite3.IntegrityError):
            run()
        self.assertEqual(db.execute("SELECT count(*) FROM hq_screen_window").fetchone(), (2,))
        db.execute("DROP TRIGGER fail")
        run()
        self.assertEqual(db.execute("SELECT days,volume5 FROM hq_screen_window").fetchall(), [(1, 0)])


if __name__ == "__main__":
    unittest.main()
