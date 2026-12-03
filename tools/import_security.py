"""Publish HQMarket securities using mysql-connector-python."""
import argparse
import csv
from datetime import datetime
from decimal import Decimal, InvalidOperation
import hashlib
import json
import os
from pathlib import Path
import re
import time


def read_csv(path, fields, legacy_fields=None):
    with open(path, encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != fields.split() and (
                legacy_fields is None or reader.fieldnames != legacy_fields.split()):
            raise ValueError(f"{path}: expected columns {fields}")
        rows = []
        for row in reader:
            if None in row or None in row.values():
                raise ValueError(f"{path}:{reader.line_num}: invalid number of columns")
            rows.append({key: value.strip() for key, value in row.items()})
        return rows


def date(value):
    if not re.fullmatch(r"[0-9]{8}", value):
        raise ValueError(f"invalid date: {value}")
    return datetime.strptime(value, "%Y%m%d").date()


def price(value):
    if not value:
        return None
    scaled = Decimal(value) * 10000
    if not scaled.is_finite() or not 0 < scaled < 2**63 or scaled != scaled.to_integral_value():
        raise ValueError(f"invalid price: {value}")
    return int(scaled)


def index(rows, key_length):
    result = {}
    for row in rows:
        key = row[:key_length]
        if key in result:
            raise ValueError(f"duplicate key: {key}")
        result[key] = row[key_length:]
    return result


def fetch(cursor, query, params=()):
    cursor.execute(query, params)
    return cursor.fetchall()


def changes(before, after):
    return {"added": len(after.keys() - before.keys()),
            "changed": sum(before[key] != after[key] for key in before.keys() & after.keys()),
            "removed": len(before.keys() - after.keys())}


def write_rows(cursor, table, columns, before, after, now):
    rows = [key + values + (now,) for key, values in after.items() if before.get(key) != values]
    if rows:
        fields = columns.split()
        args = ",".join(["%s"] * (len(fields) + 1))
        updates = ",".join(f"`{field}`=VALUES(`{field}`)" for field in fields + ["updated_at"])
        cursor.executemany(f"INSERT INTO {table} ({','.join(f'`{field}`' for field in fields)},updated_at)"
                           f" VALUES ({args}) ON DUPLICATE KEY UPDATE {updates}", rows)


def directory(cursor, args, key, kinds, boards, now):
    raw = read_csv(args.file, "code market name kind board listed_on delisted_on")
    allowed = {1: {1, 3}, 2: {1, 2}, 3: {4}, 4: {1, 5}}

    def record(row):
        code, market = key(row)
        kind = kinds[row["kind"]]
        board = boards[row["board"]] if row["board"] else None
        listed = date(row["listed_on"]) if row["listed_on"] else None
        delisted = date(row["delisted_on"]) if row["delisted_on"] else None
        stock = kind in (1, 5)
        if ((market == 4) != (kind in (5, 6)) or (kind == 4 and market not in (1, 2))
                or (stock and board not in allowed[market]) or (not stock and board is not None)
                or not 0 < len(row["name"]) <= 128 or (listed and delisted and listed >= delisted)):
            raise ValueError(f"invalid security: {code}.{market}")
        return code, market, row["name"], kind, board, listed, delisted

    after = index(map(record, raw), 2)
    before = index(fetch(cursor, "SELECT code,market,name,kind,board,listed_on,delisted_on FROM security"), 2)
    if not after or any(key not in after and (values[-1] is None or values[-1] > args.date)
                        for key, values in before.items()):
        raise ValueError("complete directory is empty or omits a security without an effective delisting")
    print({**changes(before, before | after),
           "delisted": sum(bool(values[-1]) and (key not in before or before[key][-1] != values[-1])
                           for key, values in after.items())})
    if now is not None:
        write_rows(cursor, "security", "code market name kind board listed_on delisted_on", before, after, now)
    return after


def daily(cursor, args, key, now):
    active = {(code, market) for code, market in fetch(
        cursor, "SELECT code,market FROM security WHERE market IN (1,2) AND kind=1 "
        "AND (listed_on IS NULL OR listed_on<=%s) AND (delisted_on IS NULL OR delisted_on>%s)",
        (args.date, args.date))}
    raw = read_csv(args.file, "code market trading_status reference_pre_close limit_status limit_up limit_down")

    def record(row):
        security = key(row)
        status = {"unknown": 0, "normal": 1, "halted": 2}[row["trading_status"] or "unknown"]
        limit = {"unknown": 0, "limited": 1, "unlimited": 2}[row["limit_status"] or "unknown"]
        up, down = price(row["limit_up"]), price(row["limit_down"])
        if security not in active or (limit == 1 and (up is None or down is None or down > up)) or (
                limit != 1 and (up is not None or down is not None)):
            raise ValueError(f"invalid daily state: {security}")
        return (*security, args.date, status, price(row["reference_pre_close"]), limit, up, down)

    after = index(map(record, raw), 3)
    before = index(fetch(cursor, "SELECT code,market,trading_day,trading_status,reference_pre_close,"
                         "limit_status,limit_up,limit_down FROM security_daily_status WHERE trading_day=%s",
                         (args.date,)), 3)
    merged = before | after
    print(changes(before, merged))
    missing = len(active - {key[:2] for key in merged}) if args.startup_check else 0
    if args.startup_check and now is None:
        print(f"daily status missing after merge: {missing}")
    if now is not None:
        write_rows(cursor, "security_daily_status",
                   "code market trading_day trading_status reference_pre_close limit_status limit_up limit_down",
                   before, after, now)
    return merged, before != merged, missing


def industry(cursor, args, key, now):
    scheme = args.scheme
    if not re.fullmatch(r"[a-z0-9_]{1,32}", scheme):
        raise ValueError("invalid industry scheme")
    table = getattr(args, "table", None)
    before = index(fetch(cursor, "SELECT scheme,code,name,level,parent_code,index_code FROM industry_dic "
                         "WHERE scheme=%s", (scheme,)), 2)
    definitions = before
    if table != "security_industry":
        raw = read_csv(args.file, "code name level parent_code index_code", "code name level parent_code")
        records = []
        for row in raw:
            code = row["code"]
            previous = before.get((scheme, code))
            previous_index_code = previous[3] if previous is not None else None
            index_code = row.get("index_code", previous_index_code)
            if scheme == "sw" and index_code:
                index_code = index_code.removesuffix(".SI")
            records.append((scheme, code, row["name"], int(row["level"]), row["parent_code"] or None,
                            index_code or None))
        definitions = index(records, 2)
        if before.keys() - definitions.keys():
            raise ValueError("retain previously published industry definitions for historical references")
    if not definitions:
        raise ValueError("industry directory is empty")
    index_codes = set()
    for (_, code), (name, level, parent, index_code) in definitions.items():
        if (not 0 < len(code) <= 32 or not 0 < len(name) <= 128 or not 1 <= level <= 65535
                or (level == 1 and parent is not None)
                or (level > 1 and ((scheme, parent) not in definitions
                                  or definitions[(scheme, parent)][1] != level - 1))):
            raise ValueError(f"invalid industry hierarchy: {code}")
        if index_code is not None:
            if not re.fullmatch(r"[A-Z0-9]{1,24}(?:\.[A-Z0-9]{1,7})?", index_code) or index_code in index_codes:
                raise ValueError(f"invalid or duplicate industry index code: {index_code}")
            index_codes.add(index_code)
    active = index(fetch(cursor, "SELECT code,market,scheme,industry_code,effective_from "
                         "FROM security_industry WHERE scheme=%s AND effective_from<=%s "
                         "AND (effective_to IS NULL OR effective_to>%s)", (scheme, args.date, args.date)), 4)
    relations = dict.fromkeys(active, ())
    if table != "industry_dic":
        securities = set(fetch(cursor, "SELECT code,market FROM security WHERE "
                               "(listed_on IS NULL OR listed_on<=%s) AND (delisted_on IS NULL OR delisted_on>%s)",
                               (args.date, args.date)))
        members = args.file if table == "security_industry" else args.members
        relations = index(((*key(row), scheme, row["industry_code"])
                           for row in read_csv(members, "code market industry_code")), 4)
        if any(rel[:2] not in securities or (scheme, rel[3]) not in definitions for rel in relations):
            raise ValueError("industry member references an unknown or inactive security or industry")
    print({"industries": changes(before, definitions), "added_memberships": len(relations.keys() - active.keys()),
           "closed_memberships": len(active.keys() - relations.keys())})
    if now is not None:
        for level in sorted({values[1] for values in definitions.values()}):
            write_rows(cursor, "industry_dic", "scheme code name level parent_code index_code", before,
                       {key: values for key, values in definitions.items() if values[1] == level}, now)
        for rel in active.keys() - relations.keys():
            start, = active[rel]
            where = " WHERE code=%s AND market=%s AND scheme=%s AND industry_code=%s AND effective_from=%s"
            if start == args.date:
                cursor.execute("DELETE FROM security_industry" + where, (*rel, start))
            else:
                cursor.execute("UPDATE security_industry SET effective_to=%s,updated_at=%s" + where,
                               (args.date, now, *rel, start))
        write_rows(cursor, "security_industry", "code market scheme industry_code effective_from effective_to",
                   {}, {(*rel, args.date): (None,) for rel in relations.keys() - active.keys()}, now)
    return definitions, relations


def connect_mysql(host, port, user, database, password, unix_socket=None):
    import mysql.connector

    return mysql.connector.connect(host=host or "localhost", port=int(port or 3306),
                                   user=user, database=database, unix_socket=unix_socket, use_pure=True,
                                   password=password, connection_timeout=10)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("directory", "daily", "industry"))
    parser.add_argument("file")
    parser.add_argument("--date", required=True, type=date)
    parser.add_argument("--scheme")
    parser.add_argument("--members")
    parser.add_argument("--table", choices=("industry_dic", "security_industry"),
                        help="import only this table in industry mode; file is that table's CSV")
    parser.add_argument("--dry-run", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--request-open-scan", action="store_true")
    mode.add_argument("--startup-check", action="store_true")
    for option in ("host", "port", "user", "database"):
        parser.add_argument(f"--{option}", default=os.environ.get(f"HQMARKET_MYSQL_{option.upper()}"))
    parser.add_argument("--unix-socket", default=os.environ.get("HQMARKET_MYSQL_UNIX_SOCKET"))
    args = parser.parse_args(argv)
    if args.mode == "daily":
        dated = re.fullmatch(r"security_daily_status_(\d{8})\.csv", Path(args.file).name)
        if dated and date(dated[1]) != args.date:
            parser.error("daily CSV date does not match --date")
    if not args.user or not args.database:
        parser.error("user and database are required")
    if args.table and (args.mode != "industry" or args.members):
        parser.error("--table requires industry mode and cannot be combined with --members")
    if args.mode == "industry" and (not args.scheme or not (args.table or args.members)):
        parser.error("industry requires --scheme and either --members or --table")
    if args.request_open_scan and (args.mode != "daily" or args.dry_run):
        parser.error("--request-open-scan requires daily mode and cannot be combined with --dry-run")
    if args.startup_check and (args.mode != "daily" or args.dry_run):
        parser.error("--startup-check requires daily mode and cannot be combined with --dry-run")
    conn = connect_mysql(args.host, args.port, args.user, args.database,
                         os.environ.get("HQMARKET_MYSQL_PASSWORD", ""), args.unix_socket)
    try:
        cursor = conn.cursor(buffered=True)
        lock = hashlib.sha256(f"HQMarket:{args.database}:security".encode()).hexdigest()
        if fetch(cursor, "SELECT GET_LOCK(%s, 10)", (lock,)) != [(1,)]:
            raise ValueError("could not acquire the security publication lock")
        conn.commit()
        conn.start_transaction()
        dataset = {"directory": "directory", "daily": f"daily:{args.date:%Y%m%d}",
                   "industry": f"industry:{args.scheme}"}[args.mode]
        published = fetch(cursor, "SELECT version,effective_date,content_hash FROM security_publication WHERE dataset=%s",
                          (dataset,))
        if published and published[0][1] > args.date:
            raise ValueError("publication date would move backwards")

        if args.request_open_scan:
            cursor.execute("INSERT IGNORE INTO security_publication VALUES (%s,%s,%s,%s,%s)",
                           (f"daily-open-scan:{args.date:%Y%m%d}", 1, args.date,
                            hashlib.sha256(b"").hexdigest(), time.time_ns() // 1_000_000))
            conn.commit()
            return

        def dictionary(table):
            return dict(fetch(cursor, f"SELECT short_code,code FROM {table}"))

        markets = dictionary("market_code")

        def key(row):
            market = markets[row["market"]]
            code = row["code"]
            if not re.fullmatch(r"[0-9]{5}" if market == 4 else r"[0-9]{6}", code):
                raise ValueError(f"invalid security code: {code}")
            return code, market

        def publish(now):
            if args.mode == "directory":
                return directory(cursor, args, key, dictionary("security_kind_dic"),
                                 dictionary("security_bord_dic"), now)
            if args.mode == "daily":
                return daily(cursor, args, key, now)
            return industry(cursor, args, key, now)

        preview = publish(None)
        daily_changed = False
        missing = 0
        if args.mode == "daily":
            preview, daily_changed, missing = preview
            if args.startup_check and not daily_changed:
                print("daily status already matches CSV")
                return missing
        groups = preview if isinstance(preview, tuple) else (preview,)
        canonical = json.dumps([args.date, [sorted(group.items()) for group in groups]],
                               default=str, ensure_ascii=False)
        digest = hashlib.sha256(canonical.encode()).hexdigest()
        unchanged = published and published[0][2] == digest and not daily_changed
        if not unchanged and not args.dry_run:
            now = time.time_ns() // 1_000_000
            publish(now)
            version = published[0][0] + 1 if published else 1
            cursor.execute("INSERT INTO security_publication VALUES (%s,%s,%s,%s,%s) "
                           "ON DUPLICATE KEY UPDATE version=VALUES(version),effective_date=VALUES(effective_date),"
                           "content_hash=VALUES(content_hash),published_at=VALUES(published_at)",
                           (dataset, version, args.date, digest, now))
        if not args.dry_run:
            if args.mode == "daily":
                cursor.execute("INSERT INTO security_publication VALUES (%s,%s,%s,%s,%s) "
                               "ON DUPLICATE KEY UPDATE version=version+1,published_at=VALUES(published_at)",
                               (f"daily-scan:{args.date:%Y%m%d}", 1, args.date, digest,
                                time.time_ns() // 1_000_000))
            conn.commit()
        if unchanged:
            print(f"unchanged version {published[0][0]}")
        elif not args.dry_run:
            print(f"published {dataset} version {version}")
        return missing
    finally:
        conn.rollback()
        conn.close()


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, InvalidOperation) as error:
        raise SystemExit(str(error))
