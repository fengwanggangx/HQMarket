import json
from datetime import datetime, timedelta, timezone
from pathlib import Path

_MOOTDX_BATCH_SIZE = 80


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

    def _connect_primary(self) -> None:
        from mootdx.quotes import Quotes
        self._client = Quotes.factory(
            market="std",
            server=_ensure_mootdx_config(),
            timeout=3,
            heartbeat=False,
            auto_retry=False,
            raise_exception=True,
        )

    def quotes(self, instruments: list[dict]) -> list[dict]:
        if self._client is None:
            self._connect_primary()
        try:
            return self._mootdx_quotes(instruments)
        except Exception:
            client, self._client = self._client, None
            client.close()
            raise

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
                for key in list(row):
                    if key == "vol" or key.startswith(("bid_vol", "ask_vol")):
                        row[key] = int(row[key]) * 100
                rows.append(row)
        return rows

    def intraday(self, symbol, start, end, exchange):
        # Only full, dated mainland sessions have an unambiguous minute index.
        if exchange not in ("SSE", "SZSE"):
            return []
        tz = timezone(timedelta(hours=8))
        last = min(datetime.strptime(end[:10], "%Y-%m-%d").date(), datetime.now(tz).date())
        first = max(datetime.strptime(start[:10], "%Y-%m-%d").date(), last - timedelta(days=9))
        points = []
        session = MooTdxProvider()
        session._connect_primary()
        try:
            for offset in range((last - first).days + 1):
                day = last - timedelta(days=offset)
                if day.weekday() >= 5:
                    continue
                frame = session._client.minutes(symbol=symbol, date=day.strftime("%Y%m%d"))
                if frame is None or len(frame) != 240:
                    continue
                for index, row in enumerate(frame.itertuples()):
                    minute = 571 + index + (90 if index >= 120 else 0)
                    stamp = f"{day} {minute // 60:02d}:{minute % 60:02d}:00"
                    if start <= stamp <= end:
                        points.append(dict(date=stamp, price=row.price, volume=round(row.vol * 100)))
        finally:
            session._client.close()
        return sorted(points, key=lambda point: point["date"])

    @staticmethod
    def _market(exchange: str) -> int:
        if exchange == "SSE":
            return 1
        if exchange in {"SZSE", "BSE"}:
            return 0
        raise ValueError(f"unsupported MooTDX exchange: {exchange}")
