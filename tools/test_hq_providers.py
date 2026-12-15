"""Offline adapter contracts. No network, credentials or vendor packages needed."""
import io
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

EXEC = Path(__file__).resolve().parents[1] / "HQMarket/exec"
sys.path.insert(0, str(EXEC / "release/python/scripts"))
from providers import akshare_provider, mootdx_provider, sina_provider, tencent_provider


class ProviderTests(unittest.TestCase):
    start = "2026-12-15 09:30:00"
    end = "2026-12-15 15:00:00"

    def test_debug_release_match(self):
        for module in (akshare_provider, mootdx_provider, tencent_provider, sina_provider):
            filename = Path(module.__file__).name
            paths = [EXEC / mode / "python/scripts/providers" / filename for mode in ("debug", "release")]
            self.assertEqual(*(path.read_text(encoding="utf-8") for path in paths))

    def test_mootdx_partial_and_failed_quotes(self):
        source = mootdx_provider.MooTdxProvider()
        client = source._client = Mock()
        request = [dict(symbol=code, exchange="SZSE") for code in ("000006", "000001")]
        fetch = client.client.get_security_quotes
        fetch.return_value = [dict(market=0, code="000006", vol=100, bid_vol1=7)]
        rows = source.quotes(request)
        self.assertEqual([(r["symbol"], r["vol"], r["bid_vol1"]) for r in rows],
                         [("000006", 10000, 700)])
        fetch.side_effect = TimeoutError()
        with self.assertRaises(TimeoutError):
            source.quotes(request)
        client.close.assert_called_once()
        self.assertIsNone(source._client)

    def test_mootdx_complete_sessions_only(self):
        class Frame:
            def __init__(self, count):
                self.count = count

            def __len__(self):
                return self.count

            def itertuples(self):
                return iter([SimpleNamespace(price=5.06, vol=3)] * self.count)

        client = Mock()
        client.minutes.side_effect = [Frame(240), Frame(239)]
        source = mootdx_provider.MooTdxProvider()
        with patch.object(type(source), "_connect_primary", lambda obj: setattr(obj, "_client", client)):
            for expected in (240, 0):
                points = source.intraday("000006", "2026-01-05 09:30:00", "2026-01-05 15:00:00", "SZSE")
                self.assertEqual(len(points), expected)
                if points:
                    self.assertEqual([points[i]["date"][11:] for i in (0, 119, 120, 239)],
                                     ["09:31:00", "11:30:00", "13:01:00", "15:00:00"])
                    self.assertEqual(points[0]["volume"], 300)
                    self.assertNotIn("open", points[0])

    def test_tencent_range_and_shares(self):
        rows = [[time, "5.07", "5.06", "5.07", "5.06", "1094.00"]
                for time in ("202612141500", "202612151500")]
        with patch.object(tencent_provider, "_tencent_json",
                          return_value={"data": {"sz000006": {"m1": rows}}}):
            bars = tencent_provider.TencentProvider().minute_bars("000006", self.start, self.end, "", "SZSE")
        self.assertEqual([(b["date"], b["volume"]) for b in bars], [(self.end, 109400)])

    def test_sina_preserves_odd_lots(self):
        payload = [dict(day=self.end, open="5.06", close="5.06", high="5.06", low="5.06",
                        volume="109443", amount="553781.58")]
        with patch.object(sina_provider, "urlopen", return_value=io.BytesIO(json.dumps(payload).encode())):
            bars = sina_provider.SinaProvider().minute_bars("000006", self.start, self.end, "", "SZSE")
        self.assertEqual(int(bars[0]["volume"]), 109443)
        self.assertEqual(bars[0]["turnover"], "553781.58")


if __name__ == "__main__":
    unittest.main()
