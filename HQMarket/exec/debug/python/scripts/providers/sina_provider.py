import json
from urllib.parse import urlencode
from urllib.request import Request, urlopen


class SinaProvider:
    def minute_bars(self, symbol, start, end, adjustment, exchange):
        code = {"SZSE": "sz", "SSE": "sh"}[exchange] + symbol
        query = urlencode(dict(symbol=code, scale=1, ma="no", datalen=1970))
        url = "https://quotes.sina.cn/cn/api/json_v2.php/CN_MarketData.getKLineData?"
        request = Request(url + query, headers={"Referer": "https://finance.sina.com.cn/"})
        with urlopen(request, timeout=4) as response:
            rows = json.load(response)
        return [dict(row, date=row["day"], turnover=row.get("amount"))
                for row in rows if start <= row["day"] <= end]
