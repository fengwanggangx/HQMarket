"""Thin MooTDX adapter. C++ owns subscriptions, retry policy and caching."""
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
from urllib.request import Request, urlopen


_MOOTDX_BATCH_SIZE = 80
_TENCENT_BATCH_SIZE = 60


def _ensure_mootdx_config() -> tuple[str, int]:
    """Create a usable config without mootdx's slow first-run server scan."""
    from mootdx import config
    from mootdx.consts import HQ_HOSTS

    config_path = Path(config.CONF)
    try:
        options = json.loads(config_path.read_text(encoding="utf-8"))
        if not options.get("SERVER", {}).get("HQ"):
            raise ValueError("missing HQ servers")
    except (OSError, ValueError, TypeError, json.JSONDecodeError):
        config_path.parent.mkdir(parents=True, exist_ok=True)
        config_path.write_text(
            json.dumps(config.clone(), indent=2, ensure_ascii=False),
            encoding="utf-8",
        )

    _, address, port = HQ_HOSTS[0]
    return address, port


class MooTdxProvider:
    def __init__(self) -> None:
        self._client = None
        self._use_tencent = False
        self._retry_mootdx_at = 0.0
        self._hk_quotes_cache = {}
        self._hk_quotes_time = 0.0
        self._hk_refresh_failed = False
        self._tencent_tls = None

    def initialize(self) -> None:
        try:
            self._connect_primary()
        except Exception as error:
            self._use_tencent = True
            self._retry_mootdx_at = time.monotonic() + 30
            print(f"MooTDX startup connection failed: {error}", file=sys.stderr)

    def _connect_primary(self) -> None:
        from mootdx.quotes import Quotes
        self._client = Quotes.factory(
            market="std",
            server=_ensure_mootdx_config(),
            timeout=3,
            # Quotes are polled every 800 ms by C++, so tdxpy's background
            # heartbeat is unnecessary.  It also races with quote reads on the
            # same socket and logs a full traceback when a server disconnects.
            heartbeat=False,
            auto_retry=False,
            raise_exception=True,
        )

    def quotes(self, instruments: Iterable[dict], fill_missing: bool = False) -> list[dict]:
        values = list(instruments)
        if not values:
            return []
        if self._client is None and not self._use_tencent:
            raise RuntimeError("MooTDX provider is not initialized")
        hong_kong = [item for item in values if item["exchange"] == "HKEX"]
        mainland = [item for item in values if item["exchange"] != "HKEX"]
        rows = self._hk_quotes(hong_kong) if hong_kong else []
        if fill_missing and any(not row.get("stale") for row in rows):
            usable = {row["symbol"] for row in rows if not row.get("stale") and row["price"] > 0}
            missing = [item for item in hong_kong if item["symbol"] not in usable]
            if missing:
                try:
                    backup = self._tencent_quotes(missing)
                    replaced = {row["symbol"] for row in backup}
                    rows = [row for row in rows if row["symbol"] not in replaced] + backup
                except (OSError, ValueError, RuntimeError) as error:
                    print(f"Tencent HK quote fallback failed: {error}", file=sys.stderr)
        if mainland:
            if self._use_tencent and time.monotonic() >= self._retry_mootdx_at:
                self._retry_mootdx_at = time.monotonic() + 30
                try:
                    self._connect_primary()
                    self._use_tencent = False
                except Exception as error:
                    print(f"MooTDX reconnect failed: {error}", file=sys.stderr)
            if not self._use_tencent:
                try:
                    primary = self._mootdx_quotes(mainland)
                    rows.extend(primary)
                    if not fill_missing:
                        return rows
                    found = {(row["exchange"], row["symbol"]) for row in primary}
                    mainland = [item for item in mainland if (item["exchange"], item["symbol"]) not in found]
                    if not mainland:
                        return rows
                except Exception as error:
                    print(f"MooTDX quote fetch failed: {error}", file=sys.stderr)
                    try:
                        self._client.close()
                    except Exception as close_error:
                        print(f"MooTDX close failed: {close_error}", file=sys.stderr)
                    self._client = None
                    self._use_tencent = True
                    self._retry_mootdx_at = time.monotonic() + 30
            try:
                rows.extend(self._tencent_quotes(mainland))
            except Exception as error:
                if not rows:
                    raise
                print(f"Tencent quote fetch failed: {error}", file=sys.stderr)
        return rows

    def _hk_quotes(self, instruments: list[dict]) -> list[dict]:
        now = time.monotonic()
        if not self._hk_quotes_time or now - self._hk_quotes_time >= 120:
            self._hk_quotes_time = now
            try:
                import akshare as ak
                frame = ak.stock_hk_spot()
                def number(value: object) -> float:
                    try:
                        result = float(value)
                        return result if math.isfinite(result) else 0.0
                    except (TypeError, ValueError):
                        return 0.0
                def exchange_time_ms(value: object) -> int:
                    try:
                        timestamp = datetime.strptime(str(value), "%Y/%m/%d %H:%M:%S")
                        return int(timestamp.replace(tzinfo=timezone(timedelta(hours=8))).timestamp() * 1000)
                    except ValueError:
                        return 0

                snapshot_time_ms = time.time_ns() // 1_000_000
                snapshot = {
                    str(row["代码"]).zfill(5): {
                        "symbol": str(row["代码"]).zfill(5), "exchange": "HKEX", "source": "akshare:sina",
                        "snapshot_time_ms": snapshot_time_ms,
                        "exchange_time_ms": exchange_time_ms(row.get("日期时间")),
                        "price": number(row["最新价"]), "last_close": number(row["昨收"]),
                        "open": number(row["今开"]), "high": number(row["最高"]), "low": number(row["最低"]),
                        "vol": int(number(row["成交量"])), "amount": number(row["成交额"]),
                        "bid1": number(row["买一"]), "ask1": number(row["卖一"]),
                    }
                    for row in frame.to_dict(orient="records")
                }
                self._hk_refresh_failed = not snapshot
                if snapshot:
                    self._hk_quotes_cache = snapshot
            except Exception as error:
                self._hk_refresh_failed = True
                print(f"akshare stock_hk_spot quote refresh failed: {type(error).__name__}: {error}", file=sys.stderr)
        return [
            dict(self._hk_quotes_cache[item["symbol"]], stale=self._hk_refresh_failed)
            for item in instruments if item["symbol"] in self._hk_quotes_cache
        ]

    def _mootdx_quotes(self, instruments: list[dict]) -> list[dict]:
        rows: list[dict] = []
        for offset in range(0, len(instruments), _MOOTDX_BATCH_SIZE):
            batch = instruments[offset:offset + _MOOTDX_BATCH_SIZE]
            symbols = [(self._market(item["exchange"]), item["symbol"]) for item in batch]
            result = self._client.client.get_security_quotes(symbols)
            if not result:
                raise RuntimeError("MooTDX returned no quote data")
            requested = dict(zip(symbols, batch))
            for row in result:
                item = requested.get((row.get("market"), row.get("code")))
                if item is None:
                    continue
                row["symbol"] = item["symbol"]
                row["exchange"] = item["exchange"]
                row["source"] = "mootdx"
                rows.append(row)
        return rows

    def dated_mainland_quotes(self, instruments: list[dict]) -> list[dict]:
        """Use the mainland fallback feed, which exposes an exchange timestamp."""
        return self._tencent_quotes(instruments)

    def _tencent_quotes(self, instruments: list[dict]) -> list[dict]:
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
                "https://qt.gtimg.cn/q=" + ",".join(codes),
                headers={"Referer": "https://gu.qq.com/", "User-Agent": "Mozilla/5.0"},
            )
            with urlopen(request, timeout=8, context=self._tencent_tls) as response:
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
            "vol": int(volume),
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
            row[f"bid_vol{level}"] = int(cls._number(fields, bid_index + 1))
            row[f"ask{level}"] = cls._number(fields, ask_index)
            row[f"ask_vol{level}"] = int(cls._number(fields, ask_index + 1))
        return row

    @staticmethod
    def _market(exchange: str) -> int:
        if exchange == "SSE":
            return 1
        if exchange in {"SZSE", "BSE"}:
            return 0
        raise ValueError(f"unsupported MooTDX exchange: {exchange}")
