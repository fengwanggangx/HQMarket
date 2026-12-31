"""Read-only 5/20 SMA audit of confirmed mainland bars, independent of order routing."""
import argparse
import configparser
import datetime as dt
from pathlib import Path
import sqlite3

from trading_calendar import TradingCalendar

DAY = 86400000
EPOCH = dt.date(1970, 1, 1)


def _resolve_sqlite_path(root):
    parser = configparser.ConfigParser()
    parser.read(root / "ini" / "system.ini", encoding="utf-8")
    sqlite_name = parser.get("System", "hq_sqlite", fallback="hqmarket.db").strip() or "hqmarket.db"
    sqlite_path = Path(sqlite_name)
    if not sqlite_path.is_absolute():
        sqlite_path = root / "data" / sqlite_path
    return sqlite_path


def replay(root, date):
    cal = TradingCalendar.load(root)
    if not cal.is_open(date):
        raise ValueError("Not a mainland session")
    sessions = [date]
    for _ in range(20):
        sessions.append(cal.previous(sessions[-1]))
    stamps = [(day - EPOCH).days * DAY for day in sessions]
    db = sqlite3.connect(_resolve_sqlite_path(root).as_uri() + "?mode=ro", uri=True)
    groups = {}
    for code, market, start, close, scale in db.execute("""
        SELECT symbol,exchange,begin_time,close,price_scale FROM hq_bar
        WHERE channel=5 AND exchange IN (1,2) AND adjustment='none'
        AND completed=1 AND data_version='1' AND basis_version='cn-none-calendar-v1'
        AND end_time=begin_time+25200000 AND close>0 AND price_scale BETWEEN 0 AND 6
        AND begin_time BETWEEN ? AND ? ORDER BY begin_time DESC""", (stamps[-1], stamps[0])):
        name = code + (".SSE" if market == 1 else ".SZSE")
        groups.setdefault(name, {})[start] = close * 10**(6 - scale)
    db.close()
    for name, rows in sorted(groups.items()):
        if list(rows) != stamps:
            yield name, "incomplete"
            continue
        values = list(rows.values())
        previous = 4 * sum(values[1:6]) - sum(values[1:21])
        current = 4 * sum(values[:5]) - sum(values[:20])
        if previous == 0 or current == 0:
            yield name, "equal"
        elif previous * current < 0:
            yield name, "up" if current > 0 else "down"
        else:
            yield name, "unchanged"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exec-dir", type=Path, required=True)
    parser.add_argument("--date", type=dt.date.fromisoformat, required=True)
    args = parser.parse_args()
    for symbol, result in replay(args.exec_dir.resolve(), args.date):
        print(symbol, result)
