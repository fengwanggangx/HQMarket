"""Daily jobs use the [System] calendar consumed by datetime::TradingCalendar."""
import configparser
from datetime import datetime, timedelta
import re


class TradingCalendar:
    def __init__(self, value):
        self.holidays = set()
        for token in value.replace(" ", "").replace(chr(9), "").split(";"):
            if not token:
                continue
            if not re.fullmatch(r"[0-9]{8}(?:-[0-9]{8})?", token):
                raise ValueError("Invalid holiday entry " + token)
            dates = [datetime.strptime(s, "%Y%m%d").date() for s in token.split("-")]
            span = (dates[-1] - dates[0]).days
            if not 0 <= span <= 366 or dates[0].year < 1000:
                raise ValueError("Invalid holiday interval " + token)
            self.holidays.update(dates[0] + timedelta(days=i) for i in range(span + 1))
        if not self.holidays:
            raise ValueError("Empty holiday list")
        self.years = {day.year for day in self.holidays}

    @classmethod
    def load(cls, root, hk=False):
        ini = configparser.ConfigParser(interpolation=None)
        ini.read(root / "ini/system.ini", encoding="utf-8-sig")
        return cls(ini["System"]["holiday_list_hk" if hk else "holiday_list"])

    def is_open(self, day):
        if day.year not in self.years:
            raise ValueError(f"Missing trading calendar for {day.year}")
        return day.weekday() < 5 and day not in self.holidays

    def previous(self, day):
        day -= timedelta(days=1)
        while not self.is_open(day):
            day -= timedelta(days=1)
        return day
