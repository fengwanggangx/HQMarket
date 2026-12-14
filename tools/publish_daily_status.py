"""Generate and publish HQMarket's dated daily status file."""
import argparse
import configparser
import csv
from datetime import datetime, timedelta, timezone
from decimal import Decimal, InvalidOperation, ROUND_CEILING, ROUND_FLOOR, ROUND_HALF_UP
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import import_security
from trading_calendar import TradingCalendar


DAILY_FIELDS = "code market trading_status reference_pre_close limit_status limit_up limit_down"
TEMPLATE_FIELDS = "code market trading_status limit_status up_rate down_rate tick_size"
MARKET_TZ = timezone(timedelta(hours=8))
DAILY_STATUS_START = "09:15"
DAILY_STATUS_END = "15:05"


def row_key(row):
    return row["code"], row["market"]


def read_index(path, fields):
    rows = import_security.read_csv(path, fields) if path.exists() else []
    index = {}
    for row in rows:
        key = row_key(row)
        if key in index or not re.fullmatch(r"[0-9]{6}", key[0]) or key[1] not in ("SSE", "SZSE"):
            raise ValueError(f"{path}: invalid or duplicate security {key}")
        index[key] = row
    return index


def read_template(path):
    if not path.is_file():
        raise ValueError(f"daily status template missing: {path}")
    rows = read_index(path, TEMPLATE_FIELDS)
    if not rows:
        raise ValueError(f"daily status template is empty: {path}")
    for key, row in rows.items():
        if row["trading_status"] not in ("normal", "halted", "unknown"):
            raise ValueError(f"invalid trading status: {key}")
        status = row["limit_status"]
        values = [row[field] for field in ("up_rate", "down_rate", "tick_size")]
        if status == "limited":
            up, down, tick = map(Decimal, values)
            if not (0 < up < 1 and 0 < down < 1 and import_security.price(str(tick))):
                raise ValueError(f"invalid limit rule: {key}")
        elif status not in ("unlimited", "unknown") or any(values):
            raise ValueError(f"invalid limit rule: {key}")
    return rows


def rules_from_previous(rows, overrides):
    rules = {}
    for key, row in rows.items():
        if key in overrides:
            rules[key] = overrides[key]
            continue
        rule = {field: row[field] for field in ("code", "market", "trading_status", "limit_status")}
        rule.update(up_rate="", down_rate="", tick_size="")
        if rule["limit_status"] == "limited":
            matches = []
            if all(row[field] for field in ("reference_pre_close", "limit_up", "limit_down")):
                close = Decimal(row["reference_pre_close"])
                previous_limits = Decimal(row["limit_up"]), Decimal(row["limit_down"])
                for rate in ("0.05", "0.10", "0.20", "0.30"):
                    candidate = dict(rule, up_rate=rate, down_rate=rate, tick_size="0.01")
                    try:
                        generated = generate_row(candidate, close)
                    except ValueError:
                        continue
                    if (Decimal(generated["limit_up"]), Decimal(generated["limit_down"])) == previous_limits:
                        matches.append(candidate)
            if len(matches) == 1:
                rule = matches[0]
            else:
                rule["limit_status"] = "unknown"
                print(f"no unique limit rule for {key}; use a rule override", file=sys.stderr)
        rules[key] = rule
    return rules


def quote_closes(exec_dir, template, now, trading_day=None):
    trading_day = trading_day or now.date()
    sys.path.insert(0, str(exec_dir / "python/scripts"))
    from providers.mootdx_provider import MooTdxProvider
    provider = MooTdxProvider()
    instruments = [{"symbol": code, "exchange": market} for code, market in template]
    result = {}
    # Fetch independent chunks so a failed response leaves only that chunk pending.
    for offset in range(0, len(instruments), 60):
        try:
            quotes = provider.dated_mainland_quotes(instruments[offset:offset + 60])
        except (OSError, RuntimeError, ValueError) as error:
            print(f"daily quote batch {offset // 60 + 1} failed: {error}", file=sys.stderr)
            continue
        for quote in quotes:
            key = quote["symbol"], quote["exchange"]
            timestamp = quote.get("exchange_time_ms", 0) or 0
            if key not in template or quote.get("stale") or timestamp <= 0:
                continue
            exchange_time = datetime.fromtimestamp(timestamp / 1000, MARKET_TZ)
            if exchange_time.date() != trading_day or exchange_time > now + timedelta(minutes=1):
                continue
            try:
                close = Decimal(str(quote["last_close"]))
                if import_security.price(str(close)):
                    result[key] = close
            except (ValueError, InvalidOperation):
                continue
    return result


def generate_row(rule, close):
    row = {field: rule[field] for field in ("code", "market", "trading_status", "limit_status")}
    row.update(reference_pre_close=format(close, "f"), limit_up="", limit_down="")
    if rule["limit_status"] == "limited":
        tick = Decimal(rule["tick_size"])
        up = (close * (1 + Decimal(rule["up_rate"])) / tick).to_integral_value(rounding=ROUND_HALF_UP) * tick
        down = (close * (1 - Decimal(rule["down_rate"])) / tick).to_integral_value(rounding=ROUND_HALF_UP) * tick
        if up - close < tick:
            up = (close / tick).to_integral_value(rounding=ROUND_CEILING) * tick + tick
        if close - down < tick:
            down = (close / tick).to_integral_value(rounding=ROUND_FLOOR) * tick - tick
        if not (import_security.price(str(up)) and import_security.price(str(down))):
            raise ValueError(f"limits unavailable for {row_key(rule)}")
        row.update(limit_up=format(up, "f"), limit_down=format(down, "f"))
    return row


def render(rows):
    stream = io.StringIO(newline="")
    writer = csv.DictWriter(stream, DAILY_FIELDS.split(), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows[key] for key in sorted(rows))
    return stream.getvalue()


def atomic_write(path, content):
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="", dir=path.parent,
                                     prefix=f".{path.name}.", delete=False) as handle:
        temporary = Path(handle.name)
        try:
            handle.write(content)
            handle.flush()
            os.fsync(handle.fileno())
            handle.close()
            os.replace(temporary, path)
            fd = os.open(path.parent, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
        finally:
            temporary.unlink(missing_ok=True)


def read_text(path):
    return path.read_text(encoding="utf-8-sig") if path.exists() else None


def read_state(path):
    raw = read_text(path)
    return json.loads(raw) if raw is not None else {}


def mysql_config(exec_dir):
    config = configparser.ConfigParser(interpolation=None)
    with (exec_dir / "ini/system.ini").open(encoding="utf-8-sig") as stream:
        config.read_file(stream)
    return config["MySQL"]


def open_mysql(exec_dir):
    mysql = mysql_config(exec_dir)
    return import_security.connect_mysql(mysql["host"], mysql["port"], mysql["user"], mysql["database"],
                                         mysql["password"], os.environ.get("HQMARKET_MYSQL_UNIX_SOCKET"))


def daily_template(exec_dir, trading_day, rules_file):
    with open_mysql(exec_dir) as conn:
        cursor = conn.cursor(buffered=True)
        records = import_security.fetch(cursor, """
            SELECT s.code, m.short_code, d.trading_status, d.reference_pre_close,
                   d.limit_status, d.limit_up, d.limit_down
            FROM security AS s
            JOIN market_code AS m ON m.code = s.market
            LEFT JOIN security_daily_status AS d ON d.code = s.code AND d.market = s.market
                AND d.trading_day = (
                    SELECT MAX(trading_day) FROM security_daily_status WHERE trading_day < %s
                )
            WHERE m.short_code IN ('SSE', 'SZSE') AND s.kind = 1
              AND (s.listed_on IS NULL OR s.listed_on <= %s)
              AND (s.delisted_on IS NULL OR s.delisted_on > %s)
            ORDER BY s.code, m.short_code
        """, (trading_day, trading_day, trading_day))

    def price(value):
        return format(Decimal(value).scaleb(-4), "f") if value is not None else ""

    rows = {}
    for code, market, trading, close, limit, up, down in records:
        rows[code, market] = dict(code=code, market=market,
                                  trading_status={1: "normal", 2: "halted"}.get(trading, "unknown"),
                                  limit_status={1: "limited", 2: "unlimited"}.get(limit, "unknown"),
                                  reference_pre_close=price(close), limit_up=price(up), limit_down=price(down))
    overrides = read_template(rules_file) if rules_file is not None else {}
    return rules_from_previous(rows, overrides)


def publish(exec_dir, daily_file, day, open_scan=False, startup=False):
    mysql = mysql_config(exec_dir)
    os.environ["HQMARKET_MYSQL_PASSWORD"] = mysql["password"]
    args = ["daily", str(daily_file), "--date", day]
    for field in ("host", "port", "user", "database"):
        args.extend([f"--{field}", mysql[field]])
    if open_scan:
        args.append("--request-open-scan")
    if startup:
        args.append("--startup-check")
    return import_security.main(args)


def recover(exec_dir, daily_file, state_file, day, state, startup=False):
    pending = state.get("pending")
    if pending is None:
        return state, 0
    current = read_text(daily_file)
    if current != pending["csv"]:
        if current != pending["previous_csv"]:
            raise ValueError(f"{daily_file} changed during a pending publish; use --import-only to preserve edits")
        atomic_write(daily_file, pending["csv"])
    missing = publish(exec_dir, daily_file, day, startup=startup)
    state = {**state, "rules": pending["rules"]}
    state.pop("pending", None)
    state.pop("baseline", None)
    atomic_write(state_file, json.dumps(state, ensure_ascii=False))
    return state, missing


def startup_timer(now, calendar):
    if not calendar.is_open(now.date()) or now.strftime("%H:%M") > DAILY_STATUS_END:
        return
    try:
        subprocess.run(["/usr/bin/systemctl", "start", "hqmarket-daily-status.timer"],
                       check=True, timeout=10)
    except (OSError, subprocess.SubprocessError) as error:
        print(f"could not start hqmarket-daily-status.timer: {error}", file=sys.stderr)


def startup_snapshot(args, now, trading_day, daily_file, state_file, state):
    day = trading_day.strftime("%Y%m%d")
    current = read_index(daily_file, DAILY_FIELDS)
    rules = daily_template(args.exec_dir, trading_day, args.rules)
    requested = {key: rule for key, rule in rules.items() if key not in current}
    closes = quote_closes(args.exec_dir, requested, now, trading_day) if requested else {}
    generated = generate_rows(requested, closes)
    if not generated:
        return None
    published_rules = {row_key(row): row for row in state.get("rules", [])}
    updated_rules = published_rules | {key: requested[key] for key in generated}
    print(f"{day}: startup generated={len(generated)} missing={len(requested) - len(generated)}", flush=True)
    return stage_publish(args.exec_dir, daily_file, state_file, day, state,
                         current | generated, updated_rules, startup=True)


def startup_backfill(args, now):
    calendar = args.calendar
    today = now.date()
    snapshot_day = today
    if not calendar.is_open(now.date()) or now.strftime("%H:%M") < DAILY_STATUS_START:
        try:
            snapshot_day = calendar.previous(today)
        except ValueError:
            snapshot_day = today  # No verified previous session across the year boundary.
    with open_mysql(args.exec_dir) as conn:
        cursor = conn.cursor(buffered=True)
        rows = import_security.fetch(cursor,
            "SELECT MAX(trading_day) FROM security_daily_status WHERE trading_day < %s", (today,))
        latest = rows[0][0]

    # A dated file or pending publication is the source for that trading day.
    available = set()
    for pattern in ("security_daily_status_*.csv", ".security_daily_status_*.json"):
        for path in args.output.glob(pattern):
            match = re.fullmatch(r"\.?security_daily_status_([0-9]{8})\.(csv|json)", path.name)
            if match:
                available.add(import_security.date(match[1]))

    backlog_file = args.output / ".security_daily_status_backfill.json"
    backlog = {import_security.date(day) for day in read_state(backlog_file).get("days", [])}
    historical = {day for day in available if day < today and (latest is None or latest <= day)}
    if latest is not None:
        day = latest + timedelta(days=1)
        while day < today:
            if day.year in calendar.years and calendar.is_open(day):
                historical.add(day)
            day += timedelta(days=1)
    backlog.update(historical)
    if snapshot_day < today and (latest is None or latest <= snapshot_day):
        backlog.add(snapshot_day)
    backlog = {day for day in backlog if day.year not in calendar.years or calendar.is_open(day)}
    historical = sorted(day for day in backlog if day.year in calendar.years and day < today and (day in available or day == snapshot_day))
    missing = sorted(day.isoformat() for day in backlog - available if day < today and day != snapshot_day)
    if missing:
        print(f"historical weekdays without a daily status source: {', '.join(missing)}", file=sys.stderr)
    if calendar.is_open(today) and now.strftime("%H:%M") >= DAILY_STATUS_START:
        historical.append(today)
        backlog.add(today)
    if backlog or backlog_file.exists():
        atomic_write(backlog_file, json.dumps({"days": [day.strftime("%Y%m%d") for day in sorted(backlog)]}))

    failures = []
    for trading_day in historical:
        day = trading_day.strftime("%Y%m%d")
        daily_file = args.output / f"security_daily_status_{day}.csv"
        state_file = args.output / f".security_daily_status_{day}.json"
        try:
            state = read_state(state_file)
            missing_count = None
            if state.get("pending"):
                state, missing_count = recover(args.exec_dir, daily_file, state_file, day, state, startup=True)
            if trading_day == snapshot_day and missing_count != 0:
                generated_count = startup_snapshot(args, now, trading_day, daily_file, state_file, state)
                if generated_count is not None:
                    missing_count = generated_count
            if missing_count is None:
                if not daily_file.is_file():
                    print(f"{day}: no CSV or valid matching-date snapshot; kept for backfill", flush=True)
                    continue
                missing_count = publish(args.exec_dir, daily_file, day, startup=True)
            if not missing_count and trading_day in backlog:
                backlog.remove(trading_day)
                atomic_write(backlog_file, json.dumps({"days": [date.strftime("%Y%m%d") for date in sorted(backlog)]}))
        except (ValueError, KeyError, OSError, InvalidOperation) as error:
            print(f"{day}: daily status backfill failed: {error}", file=sys.stderr)
            failures.append(day)
    if failures:
        raise ValueError(f"daily status backfill failed for {', '.join(failures)}")


def generate_rows(rules, closes):
    generated = {}
    for key, close in closes.items():
        try:
            generated[key] = generate_row(rules[key], close)
        except ValueError as error:
            print(error, file=sys.stderr)
    return generated


def stage_publish(exec_dir, daily_file, state_file, day, state, rows, rules, startup=False):
    pending = {"csv": render(rows), "previous_csv": read_text(daily_file), "rules": list(rules.values())}
    pending_state = {**state, "pending": pending}
    atomic_write(state_file, json.dumps(pending_state, ensure_ascii=False))
    _, missing_count = recover(exec_dir, daily_file, state_file, day, pending_state, startup=startup)
    return missing_count


def run(args, now):
    calendar = args.calendar
    if args.startup_check:
        startup_backfill(args, now)
        return
    day = args.import_only or now.strftime("%Y%m%d")
    if not calendar.is_open(import_security.date(day)):
        if args.import_only:
            raise ValueError(f"{day} is not a trading day")
        return
    if not args.import_only:
        market_time = now.strftime("%H:%M")
        if not DAILY_STATUS_START <= market_time <= DAILY_STATUS_END:
            return
    daily_file = args.output / f"security_daily_status_{day}.csv"
    state_file = args.output / f".security_daily_status_{day}.json"
    state = read_state(state_file)
    if args.import_only:
        if not daily_file.is_file():
            raise ValueError(f"daily file missing: {daily_file}")
        pending = state.get("pending")
        if pending and read_text(daily_file) == pending["csv"]:
            recover(args.exec_dir, daily_file, state_file, day, state)
        else:
            publish(args.exec_dir, daily_file, day)
            if pending:
                state.pop("pending")
                atomic_write(state_file, json.dumps(state, ensure_ascii=False))
        return

    state, _ = recover(args.exec_dir, daily_file, state_file, day, state)
    if "09:30" <= now.strftime("%H:%M") and not state.get("open_scan_requested"):
        publish(args.exec_dir, daily_file, day, open_scan=True)
        state["open_scan_requested"] = True
        atomic_write(state_file, json.dumps(state, ensure_ascii=False))
    template = daily_template(args.exec_dir, now.date(), args.rules)
    current = read_index(daily_file, DAILY_FIELDS)
    published_rules = {row_key(row): row for row in state.get("rules", [])}
    requested = {key: rule for key, rule in template.items() if key not in current}
    closes = quote_closes(args.exec_dir, requested, now) if requested else {}
    generated = generate_rows(template, closes)
    if not current and not generated:
        print(f"{day}: no validated same-day quotes, waiting for {len(requested)} securities", flush=True)
        return

    if not generated:
        print(f"{day}: no new daily rows, missing={len(requested)}", flush=True)
        return
    rows = current | generated
    print(f"{day}: generated={len(generated)} missing={len(requested)-len(generated)}",
          flush=True)
    updated_rules = published_rules | {key: template[key] for key in generated}
    stage_publish(args.exec_dir, daily_file, state_file, day, state, rows, updated_rules)


def main():
    import fcntl

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exec-dir", required=True, type=Path)
    parser.add_argument("--rules", type=Path, help="optional per-security limit and status overrides")
    parser.add_argument("--output", required=True, type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--import-only", metavar="YYYYMMDD")
    mode.add_argument("--startup-check", action="store_true")
    args = parser.parse_args()
    args.calendar = TradingCalendar.load(args.exec_dir)
    if args.startup_check:
        startup_timer(datetime.now(MARKET_TZ), args.calendar)
        if not args.output.is_dir():
            print(f"{args.output}: no daily status directory; loading committed MySQL data")
            return
    args.output.mkdir(parents=True, exist_ok=True)
    with (args.output / ".security_daily_status.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(args, datetime.now(MARKET_TZ))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, InvalidOperation) as error:
        raise SystemExit(str(error))
