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
import sys
import tempfile

import import_security


DAILY_FIELDS = "code market trading_status reference_pre_close limit_status limit_up limit_down"
TEMPLATE_FIELDS = "code market trading_status limit_status up_rate down_rate tick_size"
MARKET_TZ = timezone(timedelta(hours=8))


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


def prior_file(output, day):
    candidates = []
    for path in output.glob("security_daily_status_*.csv"):
        match = re.fullmatch(r"security_daily_status_([0-9]{8})\.csv", path.name)
        if match and match[1] < day:
            import_security.date(match[1])
            candidates.append(path)
    if not candidates:
        raise ValueError(f"{output}: no previous dated daily status CSV")
    return max(candidates)


def rules_from_previous(path, overrides):
    rows = read_index(path, DAILY_FIELDS)
    if not rows:
        raise ValueError(f"previous daily status CSV is empty: {path}")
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
                print(f"{path.name}: no unique limit rule for {key}; use a rule override", file=sys.stderr)
        rules[key] = rule
    return rules | overrides


def quote_closes(exec_dir, template, now):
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
            if exchange_time.date() != now.date() or exchange_time > now + timedelta(minutes=1):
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


def publish(exec_dir, daily_file, day, open_scan=False):
    config = configparser.ConfigParser(interpolation=None)
    with (exec_dir / "ini/system.ini").open(encoding="utf-8-sig") as stream:
        config.read_file(stream)
    mysql = config["MySQL"]
    os.environ["HQMARKET_MYSQL_PASSWORD"] = mysql["password"]
    args = ["daily", str(daily_file), "--date", day]
    for field in ("host", "port", "user", "database"):
        args.extend([f"--{field}", mysql[field]])
    if open_scan:
        args.append("--request-open-scan")
    import_security.main(args)


def recover(exec_dir, daily_file, state_file, day, state):
    pending = state.get("pending")
    if pending is None:
        return state
    current = read_text(daily_file)
    if current != pending["csv"]:
        if current != pending["previous_csv"]:
            raise ValueError(f"{daily_file} changed during a pending publish; use --import-only to preserve edits")
        atomic_write(daily_file, pending["csv"])
    publish(exec_dir, daily_file, day)
    state = {**state, "rules": pending["rules"]}
    state.pop("pending", None)
    state.pop("baseline", None)
    atomic_write(state_file, json.dumps(state, ensure_ascii=False))
    return state


def run(args, now):
    day = args.import_only or now.strftime("%Y%m%d")
    import_security.date(day)
    if not args.import_only and not (now.weekday() < 5 and
                                     "09:15" <= now.strftime("%H:%M") <= "15:05"):
        return
    args.output.mkdir(parents=True, exist_ok=True)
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

    state = recover(args.exec_dir, daily_file, state_file, day, state)
    if "09:30" <= now.strftime("%H:%M") and not state.get("open_scan_requested"):
        publish(args.exec_dir, daily_file, day, open_scan=True)
        state["open_scan_requested"] = True
        atomic_write(state_file, json.dumps(state, ensure_ascii=False))
    previous = prior_file(args.output, day)
    overrides = read_template(args.rules) if args.rules is not None else {}
    template = rules_from_previous(previous, overrides)
    print(f"{day}: template={previous.name}", flush=True)
    current = read_index(daily_file, DAILY_FIELDS)
    published_rules = {row_key(row): row for row in state.get("rules", [])}
    requested = {key: rule for key, rule in template.items() if published_rules.get(key) != rule}
    closes = quote_closes(args.exec_dir, requested, now) if requested else {}
    generated = {}
    for key, close in closes.items():
        try:
            generated[key] = generate_row(template[key], close)
        except ValueError as error:
            print(error, file=sys.stderr)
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
    pending = {"csv": render(rows), "previous_csv": read_text(daily_file),
               "rules": list(updated_rules.values())}
    atomic_write(state_file, json.dumps({**state, "pending": pending}, ensure_ascii=False))
    recover(args.exec_dir, daily_file, state_file, day, {**state, "pending": pending})


def main():
    import fcntl

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exec-dir", required=True, type=Path)
    parser.add_argument("--rules", type=Path, help="optional per-security limit and status overrides")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--import-only", metavar="YYYYMMDD")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    with (args.output / ".security_daily_status.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        run(args, datetime.now(MARKET_TZ))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, InvalidOperation) as error:
        raise SystemExit(str(error))
