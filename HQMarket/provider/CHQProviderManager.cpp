#include "../timer/CTimerManager.h"
#include "../log/CLogger.h"
#include "../common/datetime.h"
#include "CMooTdxProvider.h"
#include "../common/utility.h"
#include "../ini/CINIHandler.h"
#include "CAkShareProvider.h"
#include "CTencentProvider.h"
#include "CSinaProvider.h"
#include "CHQProviderManager.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <unordered_set>
#include <iostream>

namespace provider
{
	static std::int64_t NowMs()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
			.count();
	}

	static bool InMarketSession(std::int64_t now, const std::vector<std::pair<int, int>>& sessions)
	{
		int minute = static_cast<int>((now / 60000 + 480) % 1440);
		return std::ranges::any_of(sessions, [minute](const auto& session)
		{
			return session.first <= minute && minute < session.second;
		});
	}
	CHQProviderManager::~CHQProviderManager()
	{
		Stop();
	}
	std::string CHQProviderManager::MakeKey(const market::CChannelInfo& s)
	{
		return s.m_security.String() + ":" + std::to_string(static_cast<int>(s.m_channel));
	}
	void CHQProviderManager::AddRoute(market::Exchange exchange, market::Channel channel, const char* key, const char* defaults)
	{
		std::string section = "HQRoute.AShare";
		if (market::Exchange::bse == exchange)
		{
			section = "HQRoute.BSE";
		}
		else if (market::Exchange::hkex == exchange)
		{
			section = "HQRoute.HK";
		}
		std::string order = ini::CINIHandler::InstanceRef().GetValue(ini::Config::System, section, key, std::string(defaults));
		std::vector<std::string> names;
		utility::split(order, names, ',');
		for (std::string& name : names)
		{
			std::erase(name, ' ');
			for (const auto& source : m_providers)
			{
				if (name == source->Name() && source->Supports(exchange, channel))
				{
					std::string label = "{provider=\"" + name + "\",exchange=\"" + market::GetMarketString(exchange) + "\",channel=\"" + key + "\"}";
					m_routes.push_back({ source.get(), exchange, channel, std::move(label) });
				}
			}
		}
	}

	bool CHQProviderManager::Initialize()
	{
		if (m_running)
		{
			return true;
		}
		ini::CINIHandler& cfg = ini::CINIHandler::InstanceRef();
		m_threshold = std::max(1, cfg.GetValue(ini::Config::System, "HQProvider", "failures", 2));
		m_cooldown = std::max(1, cfg.GetValue(ini::Config::System, "HQProvider", "cooldown_seconds", 30));
		auto add = [&](std::unique_ptr<market::IHQProvider> source)
		{
			if (0 != cfg.GetValue(ini::Config::System, std::string("HQProvider.") + source->Name(), "enabled", 1) && source->Initialize())
			{
				m_providers.emplace_back(std::move(source));
			}
		};
		add(std::make_unique<CMooTdxProvider>());
		add(std::make_unique<CTencentProvider>());
		add(std::make_unique<CSinaProvider>());
		add(std::make_unique<CAkShareProvider>());
		for (const auto& source : m_providers)
		{
			if (nullptr != dynamic_cast<CAkShareProvider*>(source.get()))
			{
				m_catalog = static_cast<CAkShareProvider*>(source.get());
			}
		}
		for (market::Exchange exchange : { market::Exchange::sse, market::Exchange::szse })
		{
			AddRoute(exchange, market::Channel::quote, "quote", "mootdx,tencent");
			AddRoute(exchange, market::Channel::intraday, "intraday", "mootdx");
			AddRoute(exchange, market::Channel::bar_1m, "bar_1m", "akshare,sina,tencent");
			AddRoute(exchange, market::Channel::bar_1d, "bar_1d", "akshare,tencent,sina");
		}
		AddRoute(market::Exchange::bse, market::Channel::quote, "quote", "tencent,mootdx");
		AddRoute(market::Exchange::bse, market::Channel::bar_1m, "bar_1m", "sina,akshare,tencent");
		AddRoute(market::Exchange::bse, market::Channel::bar_1d, "bar_1d", "sina,akshare,tencent");
		AddRoute(market::Exchange::hkex, market::Channel::quote, "quote", "akshare,tencent");
		AddRoute(market::Exchange::hkex, market::Channel::intraday, "intraday", "tencent,akshare");
		AddRoute(market::Exchange::hkex, market::Channel::bar_1m, "bar_1m", "akshare");
		AddRoute(market::Exchange::hkex, market::Channel::bar_1d, "bar_1d", "akshare,tencent");
		bool quotes = false;
		bool history = false;
		for (const auto& route : m_routes)
		{
			quotes |= market::Channel::quote == route.m_channel;
			history |= market::Channel::quote != route.m_channel;
		}
		m_history_status = { history, history ? "ready" : "no history route" };
		m_status = { quotes, quotes ? "ready" : "no quote route" };
		if (!quotes && !history)
		{
			Stop();
			return false;
		}
		m_running = true;
		m_thread = std::thread(&CHQProviderManager::Run, this);
		return true;
	}

	void CHQProviderManager::PopulateSecurityAliases(std::vector<market::CSecurityInfo>& infos)
	{
		if (nullptr != m_catalog)
		{
			m_catalog->PopulateSecurityAliases(infos);
		}
	}

	std::vector<market::CSector> CHQProviderManager::QuerySectors(market::SectorType type)
	{
		return nullptr != m_catalog ? m_catalog->QuerySectors(type) : std::vector<market::CSector>{};
	}

	bool CHQProviderManager::Acquire(CRoute& route)
	{
		std::lock_guard<std::mutex> lock(m_route_mutex);
		if (route.m_retry > std::chrono::steady_clock::now() || route.m_pending >= (route.m_failures >= m_threshold ? 1 : 4))
		{
			return false;
		}
		++route.m_pending;
		++route.m_requests;
		return true;
	}

	void CHQProviderManager::Finish(CRoute& route, market::HQResult result)
	{
		std::lock_guard<std::mutex> lock(m_route_mutex);
		if (0 < route.m_pending)
		{
			--route.m_pending;
		}
		if (market::HQResult::NoData == result || market::HQResult::Unsupported == result)
		{
			return;
		}
		if (market::HQResult::Success == result)
		{
			route.m_failures = 0;
			route.m_retry = {};
		}
		else
		{
			++route.m_errors;
			if (++route.m_failures >= m_threshold)
			{
				route.m_retry = std::chrono::steady_clock::now() + std::chrono::seconds(m_cooldown);
			}
		}
	}

	void CHQProviderManager::AppendMetrics(std::ostringstream& out) const
	{
		std::lock_guard<std::mutex> lock(m_route_mutex);
		for (const auto& route : m_routes)
		{
			out << "hqmarket_provider_requests_total" << route.m_label << " " << route.m_requests << "\n";
			out << "hqmarket_provider_errors_total" << route.m_label << " " << route.m_errors << "\n";
			out << "hqmarket_provider_circuit_open" << route.m_label << " " << (route.m_retry > std::chrono::steady_clock::now()) << "\n";
		}
	}

	market::CProviderStatus CHQProviderManager::HistoryStatus() const
	{
		std::lock_guard<std::mutex> lock(m_route_mutex);
		return m_history_status;
	}

	std::vector<market::CIntradayPoint> CHQProviderManager::QueryIntraday(const market::CSecurity& security, std::int64_t begin, std::int64_t end, market::CProviderStatus& status, int days)
	{
		std::vector<market::CIntradayPoint> points;
		market::CProviderStatus result{ market::HQResult::Unsupported, "no available intraday route" };
		int sessions = 0;
		for (auto& route : m_routes)
		{
			if (security.m_market != route.m_exchange || market::Channel::intraday != route.m_channel || !Acquire(route))
			{
				continue;
			}
			market::CProviderStatus attempt;
			std::vector<market::CIntradayPoint> page;
			try
			{
				page = route.m_provider->QueryIntraday(security, begin, end, attempt);
			}
			catch (const std::exception& error)
			{
				attempt = { market::HQResult::NetworkError, error.what() };
			}
			catch (...)
			{
				attempt = { market::HQResult::NetworkError, "intraday query threw unknown exception" };
			}
			Finish(route, attempt.m_result);
			if (page.empty())
			{
				if (points.empty() && (market::HQResult::Unsupported == result.m_result || !attempt.m_healthy))
				{
					result = std::move(attempt);
				}
				continue;
			}
			std::int64_t previous = -1;
			for (const auto& point : page)
			{
				std::int64_t day = market::MarketDateIndex(point.m_time);
				if (previous != day)
				{
					++sessions;
					previous = day;
				}
			}
			result = std::move(attempt);
			points.insert(points.begin(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
			// Never mix two feeds within a trading session.
			end = market::MarketDateIndex(points.front().m_time) * 86400000 - 8 * 3600000 - 1;
			if (end < begin || (0 < days && sessions >= days) || market::Exchange::hkex != security.m_market)
			{
				break;
			}
		}
		if (points.empty() && market::Exchange::hkex != security.m_market && (market::HQResult::Unsupported == result.m_result || (!status.m_healthy && result.m_healthy)))
		{
			return {};
		}
		status = result;
		std::lock_guard<std::mutex> lock(m_route_mutex);
		m_history_status = std::move(result);
		return points;
	}

	std::vector<market::CBar> CHQProviderManager::QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t begin, std::int64_t end, market::CProviderStatus* status, std::int64_t tradedAt)
	{
		std::vector<market::CBar> bars;
		market::CProviderStatus result{ market::HQResult::Unsupported, "no available history route" };
		// Keep a session on one feed. The auction can be a separate row or
		// included in the first minute, so mixing rows would double count it.
		std::int64_t last = end;
		for (auto& route : m_routes)
		{
			if (route.m_exchange != security.m_market || route.m_channel != channel || !Acquire(route))
			{
				continue;
			}
			market::CProviderStatus attempt;
			std::vector<market::CBar> page;
			try
			{
				page = route.m_provider->QueryBars(security, channel, begin, last, &attempt);
				if (page.empty() && attempt.m_healthy)
				{
					// Cumulative volume proves a trade only for a range covering the session from its start.
					std::int64_t midnight = market::MarketDateIndex(tradedAt) * 86400000 - 8 * 3600000;
					bool daily = market::Channel::bar_1d == channel;
					// Daily bars use midnight UTC. Minute bars use exchange-local timestamps.
					std::int64_t first = daily ? midnight + 8 * 3600000 : midnight + 570 * 60000;
					bool expected = 0 < tradedAt && begin <= first && (daily ? first : tradedAt) <= last && midnight + 571 * 60000 <= tradedAt;
					attempt = expected ? market::CProviderStatus{ market::HQResult::InvalidData, "empty history for traded session" }
									   : market::CProviderStatus{ market::HQResult::NoData, "no bars in range" };
				}
			}
			catch (const std::exception& error)
			{
				attempt = { market::HQResult::NetworkError, error.what() };
			}
			catch (...)
			{
				attempt = { market::HQResult::NetworkError, "bar query threw unknown exception" };
			}
			Finish(route, attempt.m_result);
			if (page.empty())
			{
				if (bars.empty() && (market::HQResult::Unsupported == result.m_result || (!attempt.m_healthy && market::HQResult::Unsupported != attempt.m_result)))
				{
					result = std::move(attempt);
				}
				continue;
			}
			std::ranges::sort(page, {}, &market::CBar::m_begin_time);
			page.erase(std::ranges::unique(page, {}, &market::CBar::m_begin_time).begin(), page.end());
			result = { true, bars.empty() ? route.m_provider->Name() : "multiple providers" };
			bars.insert(bars.begin(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
			if (market::Channel::bar_1m != channel)
			{
				break;
			}
			std::int64_t firstDay = market::MarketDateIndex(bars.front().m_begin_time);
			if (market::MarketDateIndex(begin) >= firstDay)
			{
				break;
			}
			last = firstDay * 86400000 - 8 * 3600000 - 1;
		}
		if (nullptr != status)
		{
			*status = result;
		}
		std::lock_guard<std::mutex> lock(m_route_mutex);
		m_history_status = std::move(result);
		return bars;
	}

	bool CHQProviderManager::Subscribe(const std::vector<market::CChannelInfo>& values)
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		for (const auto& value : values)
		{
			if ((market::Channel::quote == value.m_channel) || (market::Channel::depth == value.m_channel))
			{
				m_subscriptions.insert_or_assign(MakeKey(value), value);
			}
		}
		return true;
	}
	bool CHQProviderManager::Unsubscribe(const std::vector<market::CChannelInfo>& values)
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		for (const auto& value : values)
		{
			m_subscriptions.erase(MakeKey(value));
			m_last_refresh.erase(value.m_security.String());
		}
		return true;
	}
	market::CProviderStatus CHQProviderManager::GetStatus() const
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		return m_status;
	}
	void CHQProviderManager::SetQuoteHandler(_TyQuoteHandler handler)
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		m_quote_handler = std::move(handler);
	}
	void CHQProviderManager::SetDepthHandler(_TyDepthHandler handler)
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		m_depth_handler = std::move(handler);
	}
	void CHQProviderManager::Run()
	{
		int nFailures = 0;
		int waits[] = { 1, 2, 5, 10, 30 };
		std::vector<market::CSecurity> scanSecurities;
		std::vector<market::CSecurity> hongKong;
		std::vector<market::CQuote> scanQuotes;
		_TyScanHandler scanHandler;
		std::size_t scanOffset = 0;
		std::int64_t scanStarted = 0;
		std::chrono::steady_clock::time_point nextHongKong;
		bool configured = false;
		std::uint64_t scanRevision = 0;
		std::filesystem::path calendarPath;
		std::int64_t calendarDate = -1;
		std::vector<std::pair<int, int>> mainlandSessions;
		std::vector<std::pair<int, int>> hongKongSessions;
		while (m_running)
		{
			try
			{
				std::vector<market::CSecurity> securities;
				{
					std::lock_guard<std::mutex> lck(m_state_mutex);
					if (0 == scanOffset && scanRevision != m_scan_revision)
					{
						scanSecurities.clear();
						hongKong.clear();
						for (const auto& security : m_scan_securities)
						{
							(market::Exchange::hkex == security.m_market ? hongKong : scanSecurities).push_back(security);
						}
						scanHandler = m_scan_handler;
						calendarPath = m_scan_calendar;
						configured = true;
						scanRevision = m_scan_revision;
					}
					std::unordered_map<std::string, market::CSecurity> unique;
					for (const auto& [key, value] : m_subscriptions)
					{
						if ((market::Channel::quote == value.m_channel) || (market::Channel::depth == value.m_channel))
						{
							unique.insert_or_assign(value.m_security.String(), value.m_security);
						}
					}
					for (const auto& [key, security] : unique)
					{
						securities.push_back(security);
					}
				}
				std::int64_t now = NowMs();
				std::int64_t day = market::MarketDateIndex(now);
				if (configured && calendarDate != day)
				{
					calendarDate = day;
					mainlandSessions.clear();
					hongKongSessions.clear();
					std::chrono::sys_days date{ std::chrono::days{ day } };
					std::chrono::year_month_day localDate{ date };
					int dateNumber = static_cast<int>(localDate.year()) * 10000 + static_cast<int>(static_cast<unsigned>(localDate.month())) * 100 + static_cast<int>(static_cast<unsigned>(localDate.day()));
					datetime::TradingCalendar holidays;
					const bool loaded = holidays.Load(calendarPath.parent_path() / "system.ini");
					if (!loaded || !holidays.Covers(date, datetime::Market::Mainland) || !holidays.Covers(date, datetime::Market::HongKong))
					{
						CLogger::Write(Level::Error, "market", "Missing or invalid trading calendar for ", dateNumber);
					}
					std::ifstream calendar(calendarPath);
					if (!calendar.is_open())
					{
						mainlandSessions = { { 555, 690 }, { 780, 905 } };
						hongKongSessions = { { 540, 720 }, { 780, 970 } };
					}
					int sessionDate = 0;
					int begin = 0;
					int end = 0;
					std::string market;
					while (calendar >> sessionDate >> market >> begin >> end)
					{
						if (dateNumber == sessionDate && 0 <= begin && begin < end && end <= 1440 && ("CN" == market || "HK" == market))
						{
							("HK" == market ? hongKongSessions : mainlandSessions).emplace_back(begin, end);
						}
					}
					if (!holidays.IsTradingDay(date, datetime::Market::Mainland))
					{
						mainlandSessions.clear();
					}
					if (!holidays.IsTradingDay(date, datetime::Market::HongKong))
					{
						hongKongSessions.clear();
					}
				}
				bool scanHongKong = !hongKong.empty() && InMarketSession(now, hongKongSessions) && nextHongKong <= std::chrono::steady_clock::now();
				bool scanMainland = scanOffset < scanSecurities.size() && InMarketSession(now, mainlandSessions);
				if (!scanMainland && 0 != scanOffset)
				{
					scanOffset = 0;
					scanQuotes.clear();
				}
				if (scanHongKong || scanMainland)
				{
					if (0 != scanOffset && market::MarketDateIndex(scanStarted) != market::MarketDateIndex(NowMs()))
					{
						scanOffset = 0;
						scanQuotes.clear();
					}
					// Run at most one upstream scan batch between subscription refreshes.
					if (!securities.empty())
					{
						std::size_t count = Poll(securities);
						std::lock_guard<std::mutex> lock(m_state_mutex);
						bool complete = count == securities.size();
						m_status = { complete, complete ? "connected" : "missing, stale or unavailable quotes" };
					}
					if (scanHongKong)
					{
						std::int64_t started = NowMs();
						std::vector<market::CQuote> quotes;
						quotes.reserve(hongKong.size());
						for (std::size_t hkOffset = 0; hkOffset < hongKong.size() && m_running; hkOffset += 80)
						{
							std::size_t hkEnd = (std::min)(hkOffset + 80, hongKong.size());
							std::vector<market::CSecurity> hkBatch(hongKong.begin() + static_cast<std::ptrdiff_t>(hkOffset),
								hongKong.begin() + static_cast<std::ptrdiff_t>(hkEnd));
							Poll(hkBatch, &quotes);
						}
						if (m_running && (nullptr != scanHandler))
						{
							scanHandler(true, hongKong.size(), started, NowMs(), std::move(quotes));
						}
						nextHongKong = std::chrono::steady_clock::now() + std::chrono::seconds(120);
					}
					else
					{
						if (0 == scanOffset)
						{
							scanStarted = NowMs();
							scanQuotes.reserve(scanSecurities.size());
						}
						std::size_t end = (std::min)(scanOffset + 80, scanSecurities.size());
						std::vector<market::CSecurity> batch(scanSecurities.begin() + scanOffset, scanSecurities.begin() + end);
						Poll(batch, &scanQuotes);
						scanOffset = end;
						if (scanOffset == scanSecurities.size())
						{
							scanHandler(false, scanSecurities.size(), scanStarted, NowMs(), std::move(scanQuotes));
							scanQuotes.clear();
							scanOffset = 0;
						}
					}
					Wait(std::chrono::milliseconds(800));
					continue;
				}
				if (securities.empty())
				{
					Wait(std::chrono::milliseconds(200));
					continue;
				}
				constexpr std::size_t BatchSize = 1000;
				std::size_t nSize = securities.size();
				std::size_t validCount = 0;
				for (std::size_t nOffset = 0; nSize > nOffset; nOffset += BatchSize)
				{
					std::size_t nEnd = (std::min)(nSize, nOffset + BatchSize);
					std::vector<market::CSecurity> batch(securities.begin() + static_cast<std::ptrdiff_t>(nOffset),
						securities.begin() + static_cast<std::ptrdiff_t>(nEnd));
					validCount += Poll(batch);
				}
				{
					std::lock_guard<std::mutex> lck(m_state_mutex);
					bool bComplete = validCount == nSize;
					m_status = { bComplete, bComplete ? "connected" : "missing, stale or unavailable quotes" };
				}
				if (0 != validCount)
				{
					nFailures = 0;
					Wait(std::chrono::milliseconds(800));
				}
				else
				{
					int index = nFailures < 4 ? nFailures : 4;
					++nFailures;
					Wait(std::chrono::seconds(waits[index]));
				}
			}
			catch (const std::exception& error)
			{
				CLogger::Write(Level::Error, "provider", "Provider polling loop exception: ", error.what());
				Wait(std::chrono::seconds(2));
			}
			catch (...)
			{
				CLogger::Write(Level::Error, "provider", "Provider polling loop threw unknown exception");
				Wait(std::chrono::seconds(2));
			}
		}
	}
	std::size_t CHQProviderManager::Poll(const std::vector<market::CSecurity>& securities, std::vector<market::CQuote>* scan)
	{
		std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
		std::size_t validCount = 0;
		std::unordered_map<std::string, market::CQuoteSnapshot> fallback;
		auto publish = [this](market::CQuoteSnapshot& snapshot)
		{
			market::CQuote& quote = snapshot.m_quote;
			market::CDepth& depth = snapshot.m_depth;
			_TyQuoteHandler quoteHandler;
			_TyDepthHandler depthHandler;
			{
				std::lock_guard<std::mutex> lck(m_state_mutex);
				quoteHandler = m_quote_handler;
				depthHandler = m_depth_handler;
			}
			if (nullptr != quoteHandler)
			{
				quoteHandler(std::move(quote));
			}
			if (nullptr != depthHandler)
			{
				depthHandler(std::move(depth));
			}
		};
		std::unordered_map<market::Exchange, std::vector<market::CSecurity>> pending;
		for (const auto& security : securities)
		{
			pending[security.m_market].push_back(security);
		}
		for (auto& route : m_routes)
		{
			if (market::Channel::quote != route.m_channel)
			{
				continue;
			}
			const auto mIter = pending.find(route.m_exchange);
			if (pending.end() == mIter || mIter->second.empty() || !Acquire(route))
			{
				continue;
			}
			auto& missing = mIter->second;
			std::vector<market::CQuoteSnapshot> snapshots;
			bool bRouteFailed = false;
			try
			{
				snapshots = route.m_provider->QueryQuotes(missing);
			}
			catch (const std::exception& error)
			{
				CLogger::Write(Level::Error, "provider", "QueryQuotes failed: ", error.what());
				bRouteFailed = true;
			}
			catch (...)
			{
				CLogger::Write(Level::Error, "provider", "QueryQuotes threw unknown exception");
				bRouteFailed = true;
			}
			if (bRouteFailed)
			{
				Finish(route, market::HQResult::NetworkError);
				continue;
			}
			std::unordered_set<std::string> received;
			for (auto& snapshot : snapshots)
			{
				market::CQuote& quote = snapshot.m_quote;
				market::CDepth& depth = snapshot.m_depth;
				std::int64_t sourceTime = 0 < quote.m_exchange_time ? quote.m_exchange_time : quote.m_receive_time;
				if (nullptr != scan && market::MarketDateIndex(sourceTime) != market::MarketDateIndex(NowMs()))
				{
					continue;
				}
				if ((nullptr == scan) && ((market::Exchange::sse == quote.m_security.m_market) || (market::Exchange::szse == quote.m_security.m_market)))
				{
					std::int64_t now = NowMs();
					std::string key = quote.m_security.String();
					if (quote.m_stale || (now - 5000 > quote.m_exchange_time) || (now + 1000 < quote.m_exchange_time))
					{
						quote.m_stale = true;
						depth.m_stale = true;
						fallback.try_emplace(key, std::move(snapshot));
						continue;
					}
					fallback.erase(key);
				}
				received.emplace(quote.m_security.m_code);
				++validCount;
				if (nullptr != scan)
				{
					scan->emplace_back(std::move(quote));
					continue;
				}
				{
					std::chrono::steady_clock::time_point refreshed = std::chrono::steady_clock::now();
					std::lock_guard<std::mutex> lock(m_state_mutex);
					std::string key = quote.m_security.String();
					const auto mIter = m_last_refresh.find(key);
					if (m_last_refresh.end() != mIter)
					{
						m_refresh_intervals[m_interval_cursor] = std::chrono::duration_cast<std::chrono::milliseconds>(refreshed - mIter->second).count();
						m_interval_cursor = (m_interval_cursor + 1) % m_refresh_intervals.size();
						m_interval_count = (std::min)(m_interval_count + 1, m_refresh_intervals.size());
					}
					m_last_refresh.insert_or_assign(std::move(key), refreshed);
				}
				publish(snapshot);
			}
			Finish(route, (received.empty() && ((nullptr != scan) || snapshots.empty())) ? market::HQResult::NetworkError : market::HQResult::Success);
			std::erase_if(missing, [&received](const market::CSecurity& security)
			{
				return received.contains(security.m_code);
			});
		}
		for (auto& entry : fallback)
		{
			publish(entry.second);
			++validCount;
		}
		if (nullptr == scan)
		{
			std::int64_t duration = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - started)
										.count();
			std::lock_guard<std::mutex> lock(m_state_mutex);
			m_request_durations[m_duration_cursor] = duration;
			m_duration_cursor = (m_duration_cursor + 1) % m_request_durations.size();
			m_duration_count = (std::min)(m_duration_count + 1, m_request_durations.size());
			if (validCount != securities.size())
			{
				++m_subscription_failures;
			}
		}
		return validCount;
	}
	void CHQProviderManager::Wait(std::chrono::milliseconds duration)
	{
		timer::CTimerSignal delay(m_wait_mutex, m_wait_condition, duration, false);
		std::unique_lock<std::mutex> lock(m_wait_mutex);
		m_wait_condition.wait(lock, [this, &delay]()
		{
			return delay.Ready() || !m_running.load();
		});
		std::function<void()> due = delay.Take();
		lock.unlock();
		if (nullptr != due)
		{
			due();
		}
	}

	void CHQProviderManager::Stop()
	{
		{
			std::lock_guard<std::mutex> lock(m_wait_mutex);
			if (!m_running.exchange(false) && m_providers.empty())
			{
				return;
			}
		}
		m_wait_condition.notify_all();
		if (m_thread.joinable())
		{
			m_thread.join();
		}
		m_catalog = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_route_mutex);
			m_routes.clear();
		}
		m_providers.clear();
	}
} // namespace provider
