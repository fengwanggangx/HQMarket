#include "../../provider/CHQProviderManager.h"
#include "../../python/CPythonRuntime.h"
#include <Python.h>
#include <iostream>
#include <stdexcept>

namespace
{
	void Check(bool condition, const char* message)
	{
		if (!condition)
		{
			throw std::runtime_error(message);
		}
	}

	void RunFixtures()
	{
		PyGILState_STATE gil = PyGILState_Ensure();
		int result = PyRun_SimpleString(R"py(
from providers.akshare_provider import AkShareProvider
from providers.sina_provider import SinaProvider
from providers.tencent_provider import TencentProvider

def empty(*args):
    return []

def fail(*args):
    raise TimeoutError("fixture")

def daily(*args):
    return [dict(date="2026-12-15", open=17, high=17.02, low=16.78, close=16.87, volume=522128)]

def minute(*args):
    if args[1] == "920249":
        return [dict(date="2026-12-15 15:00:00", close=8.05)]
    return [dict(daily()[0], date="2026-12-15 15:00:00")]

def primary(self, symbol, start, end, exchange):
    if symbol == "00700":
        raise TimeoutError("fixture")
    return [dict(date="2026-12-15 15:30:00", price=77.65, volume=77, turnover=5979.05)]

def backup(self, symbol, start, end, exchange):
    return [dict(date=day + " 15:30:00", price=78, volume=80) for day in ["2026-12-14", "2026-12-15"]]

TencentProvider.intraday = primary
AkShareProvider.intraday = backup
SinaProvider.minute_bars = empty
AkShareProvider.minute_bars = minute
TencentProvider.minute_bars = empty
SinaProvider.daily_bars = daily
AkShareProvider.daily_bars = fail
TencentProvider.daily_bars = empty
)py");
		PyGILState_Release(gil);
		Check(0 == result, "Python fixtures");
	}
} // namespace

int main()
{
	CPythonRuntime runtime;
	Check(runtime.Initialize("python/runtime/python3.12", "python/scripts"), "runtime");
	RunFixtures();
	provider::CHQProviderManager manager;
	Check(manager.Initialize(), "manager");
	market::CSecurity security{ "920344", market::Exchange::bse };
	market::CProviderStatus status;
	std::int64_t begin = 1797292800000;
	std::int64_t end = 1797325200000;
	std::string circuit = "hqmarket_provider_circuit_open{provider=\"sina\",exchange=\"BSE\",channel=\"bar_1m\"} ";
	for (int attempt = 0; attempt < 3; ++attempt)
	{
		std::int64_t tradedAt = 0 == attempt ? 0 : end;
		auto bars = manager.QueryBars(security, market::Channel::bar_1m, begin, end, &status, tradedAt);
		Check(1 == bars.size() && "akshare" == bars.front().m_source && status.m_healthy, "sparse minute fallback");
		Check(std::string::npos != manager.Metrics().find(circuit + (2 == attempt ? "1" : "0")), "neutral empty and minute circuit");
	}
	auto bars = manager.QueryBars(security, market::Channel::bar_1d, begin, end, &status, end);
	Check(1 == bars.size() && "sina" == bars.front().m_source && 168700 == bars.front().m_close_price, "independent BSE daily");
	security = { "920249", market::Exchange::bse };
	bars = manager.QueryBars(security, market::Channel::bar_1m, begin, end, &status, 0);
	Check(bars.empty() && market::HQResult::InvalidData == status.m_result && !status.m_healthy, "invalid rows masked by empty");
	security = { "00700", market::Exchange::hkex };
	bars = manager.QueryBars(security, market::Channel::bar_1d, begin, end, &status, 0);
	Check(bars.empty() && market::HQResult::Timeout == status.m_result && !status.m_healthy, "empty masked timeout");
	auto points = manager.QueryIntraday(security, begin, end, status, 1);
	Check(1 == points.size() && "akshare" == points.front().m_source && status.m_healthy, "HK failover");
	security = { "00002", market::Exchange::hkex };
	points = manager.QueryIntraday(security, begin - 86400000, end, status, 2);
	Check(2 == points.size() && "akshare" == points.front().m_source && "tencent" == points.back().m_source, "HK prefix only");
	Check(776500 == points.back().m_price && 597905 == points.back().m_turnover, "HK point scale");
	std::cout << "Provider tests passed\n";
}
