"""Refresh tracked mainland bars through HQMarket. Never write SQLite or fetch archives."""
import argparse
import configparser
import datetime as dt
import json
from pathlib import Path
import re
import sqlite3
import time
import urllib.request

from trading_calendar import TradingCalendar

CN = dt.timezone(dt.timedelta(hours=8))
DAY = 86400000


def _load_system_settings(root):
    parser = configparser.ConfigParser()
    parser.read(root / "ini" / "system.ini", encoding="utf-8")
    http_port = parser.getint("System", "http_port", fallback=19083)
    sqlite_name = parser.get("System", "hq_sqlite", fallback="hqmarket.db").strip() or "hqmarket.db"
    sqlite_path = Path(sqlite_name)
    if not sqlite_path.is_absolute():
        sqlite_path = root / "data" / sqlite_path
    return http_port, sqlite_path


def refresh(root, now):
    day = now.date()
    calendar = TradingCalendar.load(root)
    if not calendar.is_open(day) or now.time() < dt.time(15, 5):
        return "Outside close review window"
    http_port, sqlite_path = _load_system_settings(root)
    stamp = (day - dt.date(1970, 1, 1)).days * DAY
    begin = max(stamp - 30 * DAY, (day.replace(month=1, day=1) - dt.date(1970, 1, 1)).days * DAY)
    db = sqlite3.connect(sqlite_path.as_uri() + "?mode=ro", uri=True)
    instruments = db.execute("""SELECT DISTINCT symbol,exchange FROM hq_bar
        WHERE channel=5 AND adjustment='none' AND exchange IN (1,2)
        AND begin_time BETWEEN ? AND ? ORDER BY exchange,symbol""", (begin, stamp)).fetchall()
    client = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    pending, errors = [], []
    for symbol, exchange in instruments:
        if not re.fullmatch("[0-9]{6}", symbol):
            raise ValueError("Invalid mainland symbol")
        name = symbol + (".SSE" if exchange == 1 else ".SZSE")
        try:
            # One pass seeds new bars. A second independent provider response is required.
            for attempt in range(2):
                end = stamp + DAY - 1 - attempt
                url = (f"http://127.0.0.1:{http_port}/v1/bars?instrument={name}&channel=bar_1d"
                       f"&begin_time_ms={begin}&end_time_ms={end}")
                with client.open(url, timeout=20) as response:
                    rows = json.load(response)
                time.sleep(0.5)
                if rows and rows[-1]["begin_time_ms"] == stamp and rows[-1]["completed"]:
                    break
            saved = db.execute("""SELECT completed,end_time,data_version,basis_version FROM hq_bar
                WHERE channel=5 AND adjustment='none' AND symbol=? AND exchange=? AND begin_time=?""",
                               (symbol, exchange, stamp)).fetchone()
            if saved != (1, stamp + 25200000, "1", "cn-none-calendar-v1"):
                pending.append(name)
        except (OSError, ValueError, KeyError, TypeError, IndexError) as exc:
            errors.append((name, type(exc).__name__))
    db.close()
    print(day, "tracked", len(instruments), "pending", pending, flush=True)
    if errors:
        raise RuntimeError(errors)
    return "Review complete"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exec-dir", type=Path, required=True)
    print(refresh(parser.parse_args().exec_dir.resolve(), dt.datetime.now(CN)))
