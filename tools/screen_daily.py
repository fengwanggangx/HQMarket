"""Import a local authorized TDX package for screening only."""
import argparse
import configparser
import datetime as dt
import json
from pathlib import Path
import sqlite3
import struct
import zipfile
from trading_calendar import TradingCalendar

CN = dt.timezone(dt.timedelta(hours=8))
DAY = struct.Struct("<IIIIIfII")


def archive_history(raw, stamp, previous, calendar):
    """Read one TDX A-share .day file. Exclude current session and future rows."""
    if not raw or len(raw) % DAY.size:
        raise ValueError("invalid day record length")
    result = []
    last = 0
    for day, opening, high, low, close, _, shares, _ in DAY.iter_unpack(raw[-DAY.size * 160:]):
        if day <= last:
            raise ValueError("duplicate or unsorted date")
        last = day
        if day >= stamp or not shares:
            continue
        date = dt.date(day // 10000, day // 100 % 100, day % 100)
        if date.year in calendar.years and not calendar.is_open(date):
            raise ValueError("archive contains holiday trade")
        if date.weekday() >= 5 or not (0 < low <= opening <= high and low <= close <= high):
            raise ValueError("invalid archive bar")
        result.append((day, high * 10000, shares))
    if not result or result[-1][0] != previous:
        raise ValueError("archive ends before previous session")
    return result[-60:]


def verify_archive(archive, files, snapshot, stamp):
    # Require both exchanges to agree on the preceding date and exact index closes.
    sessions = set()
    for code, market, prefix in (("000001", 1, "sh"), ("399001", 2, "sz")):
        quote = next((r for r in snapshot[5] if r[:2] == [code, market]), None)
        if not quote or (len(quote) > 13 and quote[13]) or not 0 <= quote[12] <= 9:
            raise ValueError("missing current index quote")
        if int(dt.datetime.fromtimestamp(quote[3] / 1000, CN).strftime("%Y%m%d")) != stamp:
            raise ValueError("index timestamp does not match session")
        item = files.get(prefix + code + ".day")
        if not item or item.file_size > 2000000 or item.file_size % DAY.size:
            raise ValueError("missing or malformed index data")
        records = list(DAY.iter_unpack(archive.read(item)[-DAY.size * 3:]))
        dates = [r[0] for r in records]
        if dates != sorted(set(dates)):
            raise ValueError("invalid index dates")
        previous = [r for r in records if r[0] < stamp]
        if not previous or previous[-1][4] <= 0 or previous[-1][4] * 10**quote[12] != quote[9] * 100:
            raise ValueError("archive index close disagrees with snapshot")
        sessions.add(previous[-1][0])
    if len(sessions) != 1:
        raise ValueError("exchange calendars disagree")
    return sessions.pop()


WINDOW_SCHEMA = """CREATE TABLE IF NOT EXISTS screen_window(
 session INTEGER NOT NULL, days INTEGER NOT NULL, symbol TEXT NOT NULL,
 exchange INTEGER NOT NULL, high6 INTEGER NOT NULL, volume5 INTEGER NOT NULL,
 PRIMARY KEY(session,days,symbol,exchange)) WITHOUT ROWID"""


def windows(stamp, key, history):
    # All prices and volumes come from the same unadjusted series.
    recent = list(reversed(history))
    volume5 = sum(row[2] for row in recent[:5]) if len(recent) >= 5 else 0
    # Convert shares to lots after summation.
    volume5 = (volume5 + 50) // 100
    highest = 0
    for days, (day, high, volume) in enumerate(recent, 1):
        if day >= stamp or min(high, volume) <= 0 or days > 60:
            raise ValueError("invalid historical session")
        highest = max(highest, high)
        yield (stamp, days, *key, highest, volume5)



def refresh(target, inbox, today, calendar):
    if not calendar.is_open(today):
        return "Market closed"
    stamp = int(today.strftime("%Y%m%d"))
    path = inbox / f"{stamp}.zip"
    if inbox.is_symlink() or path.is_symlink():
        raise ValueError("symlinks not allowed")
    if not path.is_file():
        return "Waiting for local archive " + path.name
    stat = path.stat()
    identity = (stamp, stat.st_ino, stat.st_size, stat.st_mtime_ns)
    target.execute("CREATE TABLE IF NOT EXISTS screen_import(session INTEGER PRIMARY KEY, inode INTEGER, size INTEGER, modified INTEGER)")
    if target.execute("SELECT * FROM screen_import WHERE session=?", (stamp,)).fetchone() == identity:
        return "Already imported " + path.name
    entry = target.execute("SELECT cursor FROM sync_state WHERE dataset='market_snapshot_cn_v2'").fetchone()
    if not entry:
        return "Waiting for mainland snapshot"
    snapshot = json.loads(entry[0])
    if dt.datetime.fromtimestamp(snapshot[3] / 1000, CN).date() != today:
        return "Waiting for today's snapshot"
    keys = {(r[0], r[1]) for r in snapshot[4] if r[1] in (1, 2) and r[2] == 1}
    count = 0
    with target, zipfile.ZipFile(path) as archive:
        files = {}
        for item in archive.infolist():
            name = item.filename.lower().replace(chr(92), "/").split("/")[-1]
            if name.endswith(".day"):
                if name in files:
                    raise ValueError("duplicate day file")
                files[name] = item
        previous = verify_archive(archive, files, snapshot, stamp)
        if previous != int(calendar.previous(today).strftime("%Y%m%d")):
            raise ValueError("archive does not end on preceding trading day")
        # Stage outside the main database so ZIP processing never holds its writer lock.
        target.execute("CREATE TEMP TABLE IF NOT EXISTS staged AS SELECT 0 session,0 days,'' symbol,0 exchange,0 high6,0 volume5 WHERE 0")
        target.execute("DELETE FROM staged")
        for key in sorted(keys):
            item = files.get(("sh" if key[1] == 1 else "sz") + key[0] + ".day")
            if not item or item.file_size > 2000000:
                continue
            try:
                history = archive_history(archive.read(item), stamp, previous, calendar)
            except ValueError:
                continue
            target.executemany("INSERT INTO staged VALUES(?,?,?,?,?,?)", windows(stamp, key, history))
            count += 1
        if not count or path.stat().st_mtime_ns != stat.st_mtime_ns or path.stat().st_ino != stat.st_ino:
            raise ValueError("empty or changed archive")
        target.execute(WINDOW_SCHEMA)
        target.execute("DELETE FROM screen_window WHERE session < ?", (stamp,))
        # Preserve valid same-session symbols omitted from a replacement package.
        target.execute("DELETE FROM screen_window WHERE session=? AND (symbol,exchange) IN "
                       "(SELECT symbol,exchange FROM staged WHERE days=1)", (stamp,))
        target.execute("INSERT INTO screen_window SELECT * FROM staged")
        target.execute("INSERT OR REPLACE INTO screen_import VALUES(?,?,?,?)", identity)
    return f"session={stamp} previous={previous} imported={count} skipped={len(keys)-count}"


def main():
    import fcntl
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exec-dir", type=Path, required=True)
    parser.add_argument("--inbox", type=Path, required=True)
    args = parser.parse_args()
    root = args.exec_dir.resolve()
    config = configparser.ConfigParser(interpolation=None)
    config.read(root / "ini/system.ini", encoding="utf-8-sig")
    path = root / "data" / (config.get("System", "hq_sqlite", fallback="") or "hqmarket.db")
    with (root / "data/screen_daily.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        with sqlite3.connect(path.as_uri() + "?mode=rw", uri=True, timeout=20) as target:
            print(refresh(target, args.inbox, dt.datetime.now(CN).date(), TradingCalendar.load(root)))


if __name__ == "__main__":
    main()
