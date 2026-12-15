"""Offline adapter contracts. No network, credentials or vendor packages needed."""
import io
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from urllib.parse import parse_qs, urlparse
from unittest.mock import Mock, patch

EXEC = Path(__file__).resolve().parents[1] / "HQMarket/exec"
sys.path.insert(0, str(EXEC / "release/python/scripts"))
from providers import akshare_provider, mootdx_provider, sina_provider, tencent_provider


class ProviderTests(unittest.TestCase):
    start = "2026-12-15 09:30:00"
    end = "2026-12-15 15:00:00"

    def test_hk_intraday_cache_and_incremental_volume(self):
        provider = tencent_provider.TencentProvider()

        def page(last):
            days = [{"date": f"202612{d:02}", "data": [
                "0930 78 10 780", "1200 78 12 936", "1300 78 12 936", "1600 77.65 20 1557.2",
            ]} for d in range(last, last - 5, -1)]
            return {"code": 0, "data": {"hk00002": {"data": days}}}

        with patch.object(tencent_provider, "_tencent_json", side_effect=[page(14), page(15)]) as fetch:
            rows = provider.intraday("00002", "2026-12-01", "2026-12-16", "HKEX")
            self.assertEqual(len(rows), 20)
            self.assertEqual([r["volume"] for r in rows[-4:]], [10, 2, 0, 8])
            self.assertAlmostEqual(rows[-1]["turnover"], 621.2)
            self.assertEqual(provider.intraday("00002", "2026-12-14 16:00:00", "2026-12-15", "HKEX"), rows[-1:])
            fetch.assert_called_once_with("/appstock/app/day/query", {"code": "hk00002"})
            with patch.object(tencent_provider.time, "monotonic", return_value=float("inf")):
                rows = provider.intraday("00002", "2026-12-01", "2026-12-16", "HKEX")
            self.assertEqual(len(rows), 24)
            self.assertEqual(rows[-1]["date"], "2026-12-15 16:00:00")

    def test_hk_reject_decreasing_totals(self):
        data = [{"date": "20261215", "data": ["0930 78 10 780", "0931 78 9 702"]}]
        with patch.object(tencent_provider, "_tencent_json", return_value={"code": 0, "data": {"hk00002": {"data": data}}}):
            with self.assertRaises(ValueError):
                tencent_provider.TencentProvider().intraday("00002", self.start, self.end, "HKEX")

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

    def test_sina_bse_daily_and_sparse_minutes(self):
        source = sina_provider.SinaProvider()
        for scale, method, start, end in (
            ("1", source.minute_bars, self.start, self.end),
            ("240", source.daily_bars, "20261215", "20261215"),
        ):
            day = self.end if scale == "1" else self.end[:10]
            payload = [dict(day=stamp, open="17", close="16.87", high="17.02",
                            low="16.78", volume="522128")
                       for stamp in (day.replace("-15", "-14"), day)]
            with patch.object(sina_provider, "urlopen", return_value=io.BytesIO(json.dumps(payload).encode())) as fetch:
                bars = method("920344", start, end, "", "BSE")
            query = parse_qs(urlparse(fetch.call_args.args[0].full_url).query)
            self.assertEqual(query["symbol"], ["bj920344"])
            self.assertEqual(query["scale"], [scale])
            self.assertEqual([(b["date"], b["volume"], b["turnover"]) for b in bars],
                             [(day, "522128", None)])

    def test_sina_invalid_and_unsupported_requests(self):
        source = sina_provider.SinaProvider()
        with patch.object(sina_provider, "urlopen", return_value=io.BytesIO(b"null")):
            with self.assertRaises(ValueError):
                source.minute_bars("920344", self.start, self.end, "", "BSE")
        for exchange, adjustment in (("HKEX", ""), ("BSE", "qfq")):
            with self.assertRaises(NotImplementedError):
                source.daily_bars("920344", "20261215", "20261215", adjustment, exchange)

    def test_sina_preserves_odd_lots(self):
        payload = [dict(day=self.end, open="5.06", close="5.06", high="5.06", low="5.06",
                        volume="109443", amount="553781.58")]
        with patch.object(sina_provider, "urlopen", return_value=io.BytesIO(json.dumps(payload).encode())):
            bars = sina_provider.SinaProvider().minute_bars("000006", self.start, self.end, "", "SZSE")
        self.assertEqual(int(bars[0]["volume"]), 109443)
        self.assertEqual(bars[0]["turnover"], "553781.58")


if __name__ == "__main__":
    unittest.main()
