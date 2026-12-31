#include "../log/CLogger.h"
#include "CPythonHQProvider.h"
#include "PythonValues.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <limits>
#include <iostream>
#include <sstream>
namespace provider
{
	constexpr std::int64_t ChinaTimeOffsetMilliseconds = 8LL * 60LL * 60LL * 1000LL;

	static std::string DateString(std::int64_t nMilliseconds)
	{
		if (0 >= nMilliseconds)
		{
			return "19900101";
		}
		std::int64_t now =
			std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
				.count();
		if (now < nMilliseconds)
		{
			nMilliseconds = now;
		}
		std::time_t value = static_cast<std::time_t>(nMilliseconds / 1000);
		std::tm date{};
#ifdef _WIN32
		gmtime_s(&date, &value);
#else
		gmtime_r(&value, &date);
#endif
		std::ostringstream out;
		out << std::put_time(&date, "%Y%m%d");
		return out.str();
	}
	static std::string DateTimeString(std::int64_t nMilliseconds)
	{
		if (0 >= nMilliseconds)
		{
			return "1990-01-01 00:00:00";
		}
		std::time_t value = static_cast<std::time_t>(nMilliseconds / 1000 + ChinaTimeOffsetMilliseconds / 1000);
		std::tm date{};
#ifdef _WIN32
		gmtime_s(&date, &value);
#else
		gmtime_r(&value, &date);
#endif
		std::ostringstream out;
		out << std::put_time(&date, "%Y-%m-%d %H:%M:%S");
		return out.str();
	}
	static std::int64_t DateMilliseconds(const char* value)
	{
		std::tm date{};
		std::string strValue = nullptr != value ? value : "";
		bool bHasTime = std::string::npos != strValue.find(' ');
		std::istringstream input(strValue);
		input >> std::get_time(&date, bHasTime ? "%Y-%m-%d %H:%M:%S" : "%Y-%m-%d");
		if (input.fail())
		{
			return 0;
		}
#ifdef _WIN32
		std::int64_t nResult = static_cast<std::int64_t>(_mkgmtime(&date)) * 1000;
#else
		std::int64_t nResult = static_cast<std::int64_t>(timegm(&date)) * 1000;
#endif
		return bHasTime ? nResult - ChinaTimeOffsetMilliseconds : nResult;
	}
	CPythonHQProvider::CPythonHQProvider(const char* name, const char* module, const char* type) : m_name(name), m_module(module), m_type(type)
	{
	}

	CPythonHQProvider::~CPythonHQProvider()
	{
		Stop();
	}

	const char* CPythonHQProvider::Name() const
	{
		return m_name;
	}

	void* CPythonHQProvider::AcquireProviderLockedGil() const
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		if (nullptr == m_provider)
		{
			return nullptr;
		}
		Py_INCREF(static_cast<PyObject*>(m_provider));
		return m_provider;
	}

	bool CPythonHQProvider::Initialize()
	{
		bool bOk = false;
		std::string failure;
		{
			CScopedGil gil;
			CPyObjectGuard module(PyImport_ImportModule(m_module));
			CPyObjectGuard type(nullptr != module.Get() ? PyObject_GetAttrString(module.Get(), m_type) : nullptr);
			PyObject* instance = nullptr != type.Get() ? PyObject_CallNoArgs(type.Get()) : nullptr;
			bOk = nullptr != instance;
			if (!bOk)
			{
				failure = LogPythonFailure(Name());
			}
			else
			{
				PyObject* previous = nullptr;
				{
					std::lock_guard<std::mutex> lck(m_state_mutex);
					previous = static_cast<PyObject*>(m_provider);
					m_provider = instance;
				}
				Py_XDECREF(previous);
			}
		}
		if (!bOk)
		{
			SetStatus({ false, failure });
			return false;
		}
		SetStatus({ true, "ready" });
		return true;
	}

	static market::CProviderStatus HistoryFailure(const char* source)
	{
		market::HQResult reason = market::HQResult::InvalidData;
		if (0 != PyErr_ExceptionMatches(PyExc_NotImplementedError))
		{
			reason = market::HQResult::Unsupported;
		}
		else if (0 != PyErr_ExceptionMatches(PyExc_TimeoutError))
		{
			reason = market::HQResult::Timeout;
		}
		else if (0 != PyErr_ExceptionMatches(PyExc_OSError))
		{
			reason = market::HQResult::NetworkError;
		}
		return { reason, LogPythonFailure(source) };
	}

	std::vector<market::CBar> CPythonHQProvider::QueryBars(const market::CSecurity& security, market::Channel channel,
		std::int64_t nBeginTime, std::int64_t nEndTime, market::CProviderStatus* queryStatus)
	{
		std::vector<market::CBar> bars;

		if ((market::Channel::bar_1d != channel) && (market::Channel::bar_1m != channel))
		{
			if (nullptr != queryStatus)
			{
				*queryStatus = { market::HQResult::Unsupported, "history provider unavailable for this request" };
			}
			return bars;
		}
		bool bMinute = market::Channel::bar_1m == channel;
		std::string begin = bMinute ? DateTimeString(nBeginTime) : DateString(nBeginTime);
		std::string end = bMinute ? DateTimeString(nEndTime) : DateString(nEndTime);
		market::CProviderStatus status;
		{
			CScopedGil gil;
			CPyObjectGuard provider(static_cast<PyObject*>(AcquireProviderLockedGil()));
			if (nullptr == provider.Get())
			{
				if (nullptr != queryStatus)
				{
					*queryStatus = { market::HQResult::Unsupported, "history provider unavailable for this request" };
				}
				return bars;
			}
			std::string strExchange = market::GetMarketString(security.m_market);
			CPyObjectGuard result(PyObject_CallMethod(provider.Get(), bMinute ? "minute_bars" : "daily_bars", "sssss",
				security.m_code.c_str(), begin.c_str(), end.c_str(), "", strExchange.c_str()));
			bool bOk = (nullptr != result.Get()) && (0 != PyList_Check(result.Get()));
			bool validRow = false;
			if (bOk)
			{
				for (Py_ssize_t i = 0; i < PyList_Size(result.Get()); ++i)
				{
					PyObject* row = PyList_GetItem(result.Get(), i);
					if (0 == PyDict_Check(row))
					{
						continue;
					}
					market::CBar bar;
					bar.m_security = security;
					bar.m_channel = channel;
					bar.m_begin_time = DateMilliseconds(String(row, "date").c_str());
					bar.m_open_price = Fixed(row, "open", 4);
					bar.m_high_price = Fixed(row, "high", 4);
					bar.m_low_price = Fixed(row, "low", 4);
					bar.m_close_price = Fixed(row, "close", 4);
					if (0 >= bar.m_open_price || 0 >= bar.m_high_price ||
						0 >= bar.m_low_price || 0 >= bar.m_close_price)
					{
						continue;
					}
					bool hasVolume = false;
					bar.m_volume = Fixed(row, "volume", 0, &hasVolume);
					bar.m_turnover = Fixed(row, "turnover", 2, &bar.m_hasTurnover);
					bar.m_source = Name();
					if (!hasVolume || bar.m_volume < 0 || bar.m_high_price < std::max(bar.m_open_price, bar.m_close_price) || bar.m_low_price > std::min(bar.m_open_price, bar.m_close_price))
					{
						continue;
					}
					if (0 >= bar.m_begin_time)
					{
						continue;
					}
					validRow = true;
					if (bar.m_begin_time < nBeginTime || nEndTime < bar.m_begin_time)
					{
						continue;
					}
					PyObject* completed = PyDict_GetItemString(row, "completed");
					bar.m_completed = (nullptr != completed) && PyBool_Check(completed) && (1 == PyObject_IsTrue(completed));
					bar.m_end_time = Fixed(row, "end_time_ms", 0);
					bar.m_basis_version = String(row, "basis_version");
					bar.m_data_version = static_cast<std::uint64_t>(std::max<std::int64_t>(0, Fixed(row, "data_version", 0)));
					bars.emplace_back(std::move(bar));
				}
			}
			if (!bOk || (!validRow && 0 < PyList_Size(result.Get())))
			{
				status = HistoryFailure(Name());
			}
			else
			{
				status = { bars.empty() ? market::HQResult::NoData : market::HQResult::Success, Name() };
			}
		}
		if (nullptr != queryStatus)
		{
			*queryStatus = status;
		}
		SetStatus(std::move(status));
		return bars;
	}
	void CPythonHQProvider::SetStatus(market::CProviderStatus status)
	{
		std::lock_guard<std::mutex> lck(m_status_mutex);
		m_status = std::move(status);
	}
	static std::int64_t NowMs()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
			.count();
	}

	std::vector<market::CQuoteSnapshot> CPythonHQProvider::QueryQuotes(const std::vector<market::CSecurity>& securities)
	{
		std::vector<market::CQuoteSnapshot> snapshots;
		if (securities.empty())
		{
			return snapshots;
		}
		CScopedGil gil;
		CPyObjectGuard provider(static_cast<PyObject*>(AcquireProviderLockedGil()));
		if (nullptr == provider.Get())
		{
			return snapshots;
		}
		std::unordered_map<std::string, market::CSecurity> securityByKey;
		securityByKey.reserve(securities.size());
		CPyObjectGuard list(PyList_New(static_cast<Py_ssize_t>(securities.size())));
		if (nullptr == list.Get())
		{
			LogPythonFailure(Name());
			return snapshots;
		}
		for (std::size_t i = 0; i < securities.size(); ++i)
		{
			securityByKey.emplace(securities[i].m_code + ":" + market::GetMarketString(securities[i].m_market), securities[i]);
			PyObject* item = Py_BuildValue("{s:s,s:s}", "symbol", securities[i].m_code.c_str(), "exchange",
				market::GetMarketString(securities[i].m_market).c_str());
			if (nullptr == item)
			{
				LogPythonFailure(Name());
				return snapshots;
			}
			PyList_SET_ITEM(list.Get(), static_cast<Py_ssize_t>(i), item);
		}
		CPyObjectGuard result(PyObject_CallMethod(provider.Get(), "quotes", "O", list.Get()));
		bool bOk = (nullptr != result.Get()) && (0 != PyList_Check(result.Get()));
		if (bOk)
		{
			for (Py_ssize_t i = 0; i < PyList_Size(result.Get()); ++i)
			{
				PyObject* row = PyList_GetItem(result.Get(), i);
				if (0 == PyDict_Check(row))
				{
					continue;
				}
				std::string strSymbol = String(row, "symbol");
				std::string strExchange = String(row, "exchange");
				const auto securityIter = securityByKey.find(strSymbol + ":" + strExchange);
				if (securityByKey.end() == securityIter)
				{
					continue;
				}
				bool stale = Py_True == PyDict_GetItemString(row, "stale");
				std::int64_t now = NowMs();
				market::CQuote quote;
				quote.m_security = securityIter->second;
				securityByKey.erase(securityIter);
				quote.m_receive_time = Fixed(row, "snapshot_time_ms", 0);
				if (0 == quote.m_receive_time)
				{
					quote.m_receive_time = now;
				}
				quote.m_exchange_time = Fixed(row, "exchange_time_ms", 0);
				quote.m_last_price = Fixed(row, "price");
				quote.m_open_price = Fixed(row, "open");
				quote.m_high_price = Fixed(row, "high");
				quote.m_low_price = Fixed(row, "low");
				quote.m_pre_close = Fixed(row, "last_close");
				quote.m_volume = Fixed(row, "vol", 0);
				quote.m_turnover = Fixed(row, "amount", 2);
				quote.m_source = Name();
				quote.m_stale = stale;
				market::CDepth depth;
				depth.m_security = quote.m_security;
				depth.m_receive_time = quote.m_receive_time;
				depth.m_exchange_time = quote.m_exchange_time;
				depth.m_source = quote.m_source;
				depth.m_stale = stale;
				for (int level = 1; level <= 5; ++level)
				{
					std::string suffix = std::to_string(level);
					depth.m_bids.push_back(
						{ Fixed(row, ("bid" + suffix).c_str()), Fixed(row, ("bid_vol" + suffix).c_str(), 0), 4 });
					depth.m_asks.push_back(
						{ Fixed(row, ("ask" + suffix).c_str()), Fixed(row, ("ask_vol" + suffix).c_str(), 0), 4 });
				}
				if (!stale && quote.m_last_price > 0 && quote.m_volume >= 0)
				{
					snapshots.push_back({ std::move(quote), std::move(depth) });
				}
			}
		}
		else if (nullptr != PyErr_Occurred())
		{
			LogPythonFailure(Name());
		}
		return snapshots;
	}

	std::vector<market::CIntradayPoint> CPythonHQProvider::QueryIntraday(const market::CSecurity& security, std::int64_t begin, std::int64_t end, market::CProviderStatus& status)
	{
		std::vector<market::CIntradayPoint> points;
		CScopedGil gil;
		CPyObjectGuard provider(static_cast<PyObject*>(AcquireProviderLockedGil()));
		if (nullptr == provider.Get())
		{
			status = { market::HQResult::Unsupported, "intraday provider unavailable for this request" };
			return points;
		}
		CPyObjectGuard rows(PyObject_CallMethod(provider.Get(), "intraday", "ssss",
			security.m_code.c_str(), DateTimeString(begin).c_str(), DateTimeString(end).c_str(), market::GetMarketString(security.m_market).c_str()));
		if (nullptr == rows.Get() || 0 == PyList_Check(rows.Get()))
		{
			status = HistoryFailure(Name());
		}
		else
		{
			for (Py_ssize_t index = 0; index < PyList_Size(rows.Get()); ++index)
			{
				PyObject* row = PyList_GetItem(rows.Get(), index);
				if (0 == PyDict_Check(row))
				{
					continue;
				}
				std::int64_t time = DateMilliseconds(String(row, "date").c_str());
				std::int64_t price = Fixed(row, "price");
				std::int64_t volume = Fixed(row, "volume", 0);
				if (time >= begin && time <= end && price > 0 && volume >= 0)
				{
					points.push_back({ time, price, volume, Name(), Fixed(row, "turnover", 2) });
				}
			}
			status = { points.empty() ? market::HQResult::NoData : market::HQResult::Success, Name() };
		}
		return points;
	}

	void CPythonHQProvider::Stop()
	{
		void* pProvider = nullptr;
		{
			std::lock_guard<std::mutex> lck(m_state_mutex);
			pProvider = m_provider;
			m_provider = nullptr;
		}
		if ((nullptr == pProvider) || (0 == Py_IsInitialized()))
		{
			return;
		}
		{
			CScopedGil gil;
			Py_DECREF(static_cast<PyObject*>(pProvider));
		}
		SetStatus({ false, "stopped" });
	}
} // namespace provider
