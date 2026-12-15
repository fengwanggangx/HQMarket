import json
from datetime import datetime
from urllib.parse import urlencode
from urllib.request import Request, urlopen


_PREFIX = {"SZSE": "sz", "SSE": "sh", "BSE": "bj"}


class SinaProvider:
    def minute_bars(self, symbol, start, end, adjustment, exchange):
        return self._bars(symbol, start, end, adjustment, exchange, 1)

    def daily_bars(self, symbol, start, end, adjustment, exchange):
        first = datetime.strptime(start, "%Y%m%d").date().isoformat()
        last = datetime.strptime(end, "%Y%m%d").date().isoformat()
        return self._bars(symbol, first, last, adjustment, exchange, 240)

    @staticmethod
    def _bars(symbol, start, end, adjustment, exchange, scale):
        if exchange not in _PREFIX or adjustment:
            raise NotImplementedError("Sina supports unadjusted mainland bars only")
        code = _PREFIX[exchange] + symbol
        query = urlencode(dict(symbol=code, scale=scale, ma="no", datalen=1970))
        url = "https://quotes.sina.cn/cn/api/json_v2.php/CN_MarketData.getKLineData?"
        request = Request(url + query, headers={"Referer": "https://finance.sina.com.cn/"})
        with urlopen(request, timeout=4) as response:
            rows = json.load(response)
        if not isinstance(rows, list):
            raise ValueError("Invalid Sina history response")
        bars = []
        for row in rows:
            day = row["day"]
            if not isinstance(day, str) or len(day) != (10 if scale == 240 else 19):
                raise ValueError("Invalid Sina history timestamp")
            if start <= day <= end:
                bars.append(dict(row, date=day, turnover=row.get("amount")))
        return bars
