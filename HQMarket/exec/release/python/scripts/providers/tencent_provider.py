from __future__ import annotations

import json
import math
import os
import ssl
import sys
import time
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Iterable
from urllib.parse import quote
from urllib.request import Request, urlopen


from urllib.parse import urlencode
from time import sleep

_TENCENT_BATCH_SIZE = 60


def _tencent_code(symbol: str, exchange: str = "") -> str:
    if exchange == "HKEX":
        return "hk" + symbol
    if exchange == "SSE":
        return "sh" + symbol
    if exchange == "SZSE":
        return "sz" + symbol
    if symbol.startswith("6"):
        return "sh" + symbol
    if symbol.startswith(("0", "3")):
        return "sz" + symbol
    return "bj" + symbol


def _tencent_json(path: str, parameters: dict[str, str]) -> dict:
    request = Request(
        ("https://web.ifzq.gtimg.cn" if path == "/appstock/app/day/query" else "https://ifzq.gtimg.cn")
        + path + "?" + urlencode(parameters, safe=","),
        headers={"Referer": "https://gu.qq.com/", "User-Agent": "Mozilla/5.0"},
    )
    for attempt in range(2):
        try:
            with urlopen(request, timeout=3) as response:
                return json.loads(response.read().decode("utf-8"))
        except Exception:
            if attempt > 0:
                raise
            sleep(0.25)
    raise RuntimeError("Tencent history request failed")


def _tencent_daily_bars(symbol: str, start: str, end: str, exchange: str = "") -> list[dict]:
    code = _tencent_code(symbol, exchange)
    first = datetime.strptime(start, "%Y%m%d").date()
    last = datetime.strptime(end, "%Y%m%d").date()
    bars = {}
    while first <= last:
        page_end = first + timedelta(days=min(639, (last - first).days))
        response = _tencent_json(
            "/appstock/app/fqkline/get",
            {"param": f"{code},day,{first},{page_end},640,"},
        )
        if not isinstance(response, dict) or response.get("code") not in (0, "0"):
            raise RuntimeError(f"Tencent daily history failed for {code} on {first}")
        data = response.get("data")
        series = data.get(code) if isinstance(data, dict) else None
        rows = series.get("day") if isinstance(series, dict) else None
        if not isinstance(rows, list):
            raise RuntimeError(f"Invalid Tencent daily history page for {code} on {first}")
        for row in rows:
            if len(row) >= 6 and first.isoformat() <= row[0] <= page_end.isoformat():
                bars[row[0]] = {
                    "source": "tencent", "date": row[0], "open": row[1], "close": row[2],
                    "high": row[3], "low": row[4], "volume": round(float(row[5]) * (1 if exchange == "HKEX" else 100)),
                }
        if page_end == last:
            break
        first = page_end + timedelta(days=1)
    return [bars[date] for date in sorted(bars)]


class TencentProvider:
    def __init__(self):
        self._tencent_tls = None
        self._sessions = {}

    @staticmethod
    def _hk_sessions(code):
        result = _tencent_json("/appstock/app/day/query", {"code": code})
        if result.get("code") not in (0, "0"):
            raise ValueError("Tencent HK intraday request failed")
        sessions = result["data"][code]["data"]
        if not isinstance(sessions, list):
            raise ValueError("invalid Tencent HK sessions")
        days = {}
        for session in sessions:
            day = datetime.strptime(session["date"], "%Y%m%d").date().isoformat()
            rows = {}
            for line in session["data"]:
                stamp, price, volume, amount, *_ = line.split()
                if len(stamp) != 4 or not stamp.isdigit() or int(stamp[2:]) >= 60:
                    raise ValueError("invalid HK timestamp")
                if "0930" <= stamp <= "1200" or "1300" <= stamp <= "1600":
                    rows[stamp] = float(price), int(volume), float(amount)
            previous_volume = previous_amount = 0
            points = []
            for stamp, (price, volume, amount) in sorted(rows.items()):
                if not math.isfinite(price) or price < 0 or not math.isfinite(amount) or volume < previous_volume or amount < previous_amount:
                    raise ValueError("invalid Tencent HK price or cumulative totals")
                if price == 0 and volume == 0:
                    continue
                if price == 0:
                    raise ValueError("missing HK trade price")
                points.append({"date": f"{day} {stamp[:2]}:{stamp[2:]}:00", "price": price,
                               "volume": volume - previous_volume, "turnover": amount - previous_amount})
                previous_volume, previous_amount = volume, amount
            if points:
                days[day] = points
        return days

    def intraday(self, symbol, start, end, exchange):
        if exchange != "HKEX":
            raise ValueError("expected HKEX")
        code = _tencent_code(symbol, exchange)
        # Keep whole sessions across the rolling five-day window.
        expires, days = self._sessions.get(code, (0, {}))
        if time.monotonic() >= expires:
            page = self._hk_sessions(code)
            if not page:
                return []
            # A disjoint page cannot prove that the cached days are consecutive.
            merged = {**days, **page} if days.keys() & page.keys() else page
            days = {day: merged[day] for day in sorted(merged)[-10:]}
            if len(self._sessions) >= 128 and code not in self._sessions:
                self._sessions.pop(next(iter(self._sessions)))
            self._sessions[code] = time.monotonic() + 15, days
        return [row for points in days.values() for row in points if start <= row["date"] <= end]

    def daily_bars(self, symbol, start, end, adjustment, exchange):
        return _tencent_daily_bars(symbol, start, end, exchange)

    def minute_bars(self, symbol, start, end, adjustment, exchange):
        code = _tencent_code(symbol, exchange)
        data = _tencent_json("/appstock/app/kline/mkline", {"param": f"{code},m1,,320"})
        bars = []
        for row in data["data"][code]["m1"]:
            date = datetime.strptime(row[0], "%Y%m%d%H%M").isoformat(" ")
            if start <= date <= end:
                bars.append({"date": date, "open": row[1], "close": row[2],
                             "high": row[3], "low": row[4], "volume": round(float(row[5]) * 100)})
        return bars

    def quotes(self, instruments: list[dict]) -> list[dict]:
        if self._tencent_tls is None:
            context = ssl.create_default_context()
            paths = ssl.get_default_verify_paths()
            if not os.environ.get(paths.openssl_cafile_env):
                for path in ("/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/certs/ca-certificates.crt"):
                    if Path(path).is_file():
                        context.load_verify_locations(cafile=path)
                        break
            self._tencent_tls = context
        rows: list[dict] = []
        for offset in range(0, len(instruments), _TENCENT_BATCH_SIZE):
            batch = instruments[offset:offset + _TENCENT_BATCH_SIZE]
            codes = [self._tencent_code(item) for item in batch]
            request = Request(
                "https://qt.gtimg.cn/q=" + ",".join(quote(code, safe="") for code in codes),
                headers={"Referer": "https://gu.qq.com/", "User-Agent": "Mozilla/5.0"},
            )
            with urlopen(request, timeout=3, context=self._tencent_tls) as response:
                content = response.read().decode("gb18030")
            values = self._parse_tencent(content)
            for item, code in zip(batch, codes):
                fields = values.get(code)
                if fields is not None:
                    try:
                        rows.append(self._tencent_row(item, fields))
                    except (ValueError, IndexError, OverflowError) as error:
                        print(f"Invalid Tencent quote for {code}: {error}", file=sys.stderr)
        if not rows:
            raise RuntimeError("Tencent returned no quote data")
        return rows

    @staticmethod
    def _tencent_code(item: dict) -> str:
        prefixes = {"SSE": "sh", "SZSE": "sz", "BSE": "bj", "HKEX": "hk"}
        try:
            return prefixes[item["exchange"]] + item["symbol"]
        except KeyError as error:
            raise ValueError(f"unsupported Tencent exchange: {item.get('exchange')}") from error

    @staticmethod
    def _parse_tencent(content: str) -> dict[str, list[str]]:
        values: dict[str, list[str]] = {}
        for line in content.split(";"):
            if '="' not in line:
                continue
            name, value = line.split('="', 1)
            code = name.strip().removeprefix("v_")
            values[code] = value.rstrip('"\r\n').split("~")
        return values

    @staticmethod
    def _number(fields: list[str], index: int) -> float:
        try:
            value = float(fields[index])
            return value if math.isfinite(value) else 0.0
        except (IndexError, TypeError, ValueError):
            return 0.0

    @classmethod
    def _tencent_row(cls, item: dict, fields: list[str]) -> dict:
        if len(fields) <= 6 or fields[2] != item["symbol"]:
            raise ValueError("missing or mismatched security code")
        price = float(fields[3])
        volume = float(fields[6])
        if not math.isfinite(price) or not math.isfinite(volume) or price < 0 or volume < 0:
            raise ValueError("invalid price or volume")
        if item["exchange"] == "HKEX":
            if price <= 0 or volume <= 0:
                raise ValueError("no traded HK quote")
            tz = timezone(timedelta(hours=8))
            exchange_time = datetime.strptime(fields[30], "%Y/%m/%d %H:%M:%S").replace(tzinfo=tz)
            if exchange_time.date() != datetime.now(tz).date():
                raise ValueError("HK quote is from another trading date")
            amount = float(fields[37])
            if not math.isfinite(amount) or amount < 0:
                raise ValueError("invalid HK turnover")
            return {
                "symbol": item["symbol"], "exchange": "HKEX", "source": "tencent",
                "price": price, "last_close": cls._number(fields, 4), "open": cls._number(fields, 5),
                "vol": int(volume), "high": cls._number(fields, 33), "low": cls._number(fields, 34),
                "amount": amount, "exchange_time_ms": int(exchange_time.timestamp() * 1000),
            }
        amount_parts = fields[35].split("/") if len(fields) > 35 else []
        amount = float(amount_parts[2]) if len(amount_parts) > 2 else 0.0
        if not math.isfinite(amount) or amount < 0:
            raise ValueError("invalid turnover")
        row = {
            "symbol": item["symbol"],
            "exchange": item["exchange"],
            "source": "tencent",
            "price": price,
            "last_close": cls._number(fields, 4),
            "open": cls._number(fields, 5),
            "vol": int(volume) * 100,
            "high": cls._number(fields, 33),
            "low": cls._number(fields, 34),
            "amount": amount,
        }
        if len(fields) > 30 and len(fields[30]) == 14 and fields[30].isascii() and fields[30].isdigit():
            try:
                exchange_time = datetime.strptime(fields[30], "%Y%m%d%H%M%S")
                row["exchange_time_ms"] = int(exchange_time.replace(tzinfo=timezone(timedelta(hours=8))).timestamp() * 1000)
            except ValueError:
                pass
        for level in range(1, 6):
            bid_index = 9 + (level - 1) * 2
            ask_index = 19 + (level - 1) * 2
            row[f"bid{level}"] = cls._number(fields, bid_index)
            row[f"bid_vol{level}"] = int(cls._number(fields, bid_index + 1)) * 100
            row[f"ask{level}"] = cls._number(fields, ask_index)
            row[f"ask_vol{level}"] = int(cls._number(fields, ask_index + 1)) * 100
        return row
