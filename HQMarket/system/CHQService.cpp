#include "../timer/CTimerManager.h"
#include "CHQService.h"
#include "../business/CStockScreenService.h"
#include "../common/utility.h"
#include "../common/datetime.h"
#include "../log/CLogger.h"
#include <condition_variable>
#include "../python/CPythonRuntime.h"
#include "../request/request.h"
#include "../request/request.pb.h"
#include "../common/defines.h"
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <algorithm>
#include <unordered_set>
#include <chrono>
#include <cctype>
#include <exception>
#include <sstream>
#include <utility>

namespace wire = hqmarket::market::v1;

namespace
{
	constexpr int StorageUnavailable = 1004;

	std::int64_t NowMilliseconds()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch())
			.count();
	}

	wire::Exchange ToWire(market::Exchange value)
	{
		return static_cast<wire::Exchange>(static_cast<int>(value));
	}

	market::CSecurity ParseSecurity(const std::string& value)
	{
		market::CSecurity result;
		std::size_t dot = value.rfind('.');
		if (std::string::npos == dot)
		{
			return result;
		}
		std::string code = value.substr(0, dot);
		std::string exchange = value.substr(dot + 1);
		market::Exchange market = market::Exchange::unknown;
		if ("SSE" == exchange)
		{
			market = market::Exchange::sse;
		}
		else if ("SZSE" == exchange)
		{
			market = market::Exchange::szse;
		}
		else if ("BSE" == exchange)
		{
			market = market::Exchange::bse;
		}
		else if ("HKEX" == exchange)
		{
			market = market::Exchange::hkex;
		}
		std::size_t expectedLength = market::Exchange::hkex == market ? 5 : 6;
		if ((market::Exchange::unknown == market) || (expectedLength != code.size()))
		{
			return result;
		}
		for (unsigned char ch : code)
		{
			if (0 == std::isdigit(ch))
			{
				return result;
			}
		}
		result.m_code = std::move(code);
		result.m_market = market;
		return result;
	}

	bool IsBarChannel(market::Channel channel)
	{
		return market::Channel::bar_1m == channel || market::Channel::bar_1d == channel;
	}

	bool IsRealtimeChannel(const market::CSecurity& security, market::Channel channel)
	{
		return market::Channel::quote == channel || market::Channel::depth == channel ||
			   (IsBarChannel(channel) && (market::Exchange::sse == security.m_market || market::Exchange::szse == security.m_market));
	}

	market::Channel ParseChannel(const std::string& v)
	{
		if ("quote" == v)
		{
			return market::Channel::quote;
		}
		if ("depth" == v)
		{
			return market::Channel::depth;
		}
		if ("bar_1m" == v)
		{
			return market::Channel::bar_1m;
		}
		if ("bar_1d" == v)
		{
			return market::Channel::bar_1d;
		}
		if ("intraday" == v)
		{
			return market::Channel::intraday;
		}
		if ("bar_5m" == v)
		{
			return market::Channel::bar_5m;
		}
		if ("bar_15m" == v)
		{
			return market::Channel::bar_15m;
		}
		if ("bar_30m" == v)
		{
			return market::Channel::bar_30m;
		}
		if ("bar_60m" == v)
		{
			return market::Channel::bar_60m;
		}
		if ("bar_1w" == v)
		{
			return market::Channel::bar_1w;
		}
		if ("bar_1mon" == v)
		{
			return market::Channel::bar_1mon;
		}
		return market::Channel::unknown;
	}

	bool ParseMilliseconds(const std::string& value, std::int64_t& result)
	{
		try
		{
			std::size_t parsed = 0;
			result = std::stoll(value, &parsed);
			return parsed == value.size();
		}
		catch (const std::exception&)
		{
			return false;
		}
	}

	void FillQuote(const market::CQuote& quote, wire::QuoteData* value)
	{
		value->mutable_security()->set_symbol(quote.m_security.m_code);
		value->mutable_security()->set_exchange(ToWire(quote.m_security.m_market));
		value->set_exchange_time_ms(quote.m_exchange_time);
		value->set_receive_time_ms(quote.m_receive_time);
		value->set_last_price(quote.m_last_price);
		value->set_open_price(quote.m_open_price);
		value->set_high_price(quote.m_high_price);
		value->set_low_price(quote.m_low_price);
		value->set_pre_close(quote.m_pre_close);
		value->set_volume(quote.m_volume);
		value->set_turnover(quote.m_turnover);
		value->set_price_scale(quote.m_price_scale);
		value->set_source(quote.m_source);
		value->set_stale(quote.m_stale);
	}

	void FillBar(const market::CBar& bar, wire::BarData* value)
	{
		value->mutable_security()->set_symbol(bar.m_security.m_code);
		value->mutable_security()->set_exchange(ToWire(bar.m_security.m_market));
		value->set_channel(static_cast<wire::Channel>(static_cast<int>(bar.m_channel)));
		value->set_begin_time_ms(bar.IntervalBegin());
		value->set_end_time_ms(bar.m_end_time);
		value->set_completed(bar.m_completed);
		value->set_data_version(bar.m_data_version);
		value->set_basis_version(bar.m_basis_version);
		value->set_open_price(bar.m_open_price);
		value->set_high_price(bar.m_high_price);
		value->set_low_price(bar.m_low_price);
		value->set_close_price(bar.m_close_price);
		value->set_volume(bar.m_volume);
		value->set_turnover(bar.m_turnover);
		value->set_price_scale(bar.m_price_scale);
		value->set_adjustment(bar.m_adjustment);
		value->set_source(bar.m_source);
	}

	void FillSector(const market::CSector& sector, wire::SectorInfo* value)
	{
		value->set_code(sector.m_code);
		value->set_name(sector.m_name);
		value->set_change_percent(sector.m_change_percent);
		value->set_percent_scale(sector.m_percent_scale);
		value->set_rising_count(sector.m_rising_count);
		value->set_falling_count(sector.m_falling_count);
		value->set_flat_count(sector.m_flat_count);
		value->set_member_count(sector.m_member_count);
		value->mutable_leading_security()->set_symbol(sector.m_leading_security.m_code);
		value->mutable_leading_security()->set_exchange(ToWire(sector.m_leading_security.m_market));
		value->set_leading_name(sector.m_leading_name);
		value->set_snapshot_time_ms(sector.m_snapshot_time);
	}

	void FillSecurityInfo(const market::CSecurityInfo& info, wire::SecurityInfo* value)
	{
		value->mutable_security()->set_symbol(info.m_security.m_code);
		value->mutable_security()->set_exchange(ToWire(info.m_security.m_market));
		value->set_name(info.m_name);
		value->set_status(info.m_status);
		for (const std::string& strAlias : info.m_pinyin_full_aliases)
		{
			value->add_pinyin_full_aliases(strAlias);
		}
		for (const std::string& strAlias : info.m_pinyin_short_aliases)
		{
			value->add_pinyin_short_aliases(strAlias);
		}
	}

	void HashString(std::uint64_t& value, const std::string& strText)
	{
		for (unsigned char character : strText)
		{
			value = (value ^ character) * 1099511628211ULL;
		}
		value = (value ^ 0xffU) * 1099511628211ULL;
	}

	void SetError(CRequest& response, const CRequest& request, int code, const std::string& message)
	{
		response = CRequest();
		response.SetId(request.GetId());
		response.SetType(request.GetType());
		if ((_TyRequest::MARKET_SUBSCRIBE == request.GetType()) || (_TyRequest::MARKET_UNSUBSCRIBE == request.GetType()))
		{
			response.SetExtraData("security", request.GetExtraData("security"));
			response.SetExtraData("channel", request.GetExtraData("channel"));
		}
		response.SetErrorInfo(code, message);
	}

	template <typename T>
	bool SetData(CRequest& request, const T& value, std::uint64_t requestId = 0, std::uint64_t sequence = 0)
	{
		request.SetId(requestId);
		request.SetExtraData("request_id", std::to_string(requestId));
		request.SetExtraData("sequence", std::to_string(sequence));
		request.SetExtraData("server_time_ms", std::to_string(NowMilliseconds()));
		request.SetData(value);
		return true;
	}

} // namespace

CHQService::CHQService(CPythonRuntime* pPythonRuntime) : m_python_runtime(pPythonRuntime)
{
}

CHQService::~CHQService()
{
	Stop();
}

bool CHQService::Initialize(const std::filesystem::path& root, const std::filesystem::path& sqlitePath, bool marketScanEnabled)
{
	if (nullptr == m_python_runtime || !m_python_runtime->IsInitialized() || !m_engine.Initialize(root, sqlitePath, marketScanEnabled))
	{
		return false;
	}
	m_bar_calendar.Load(root / "ini" / "system.ini");
	m_bar_timer = timer::CTimerManager::Instance().Repeat("bar refresh", std::chrono::milliseconds(200), [this](std::stop_token stop, timer::_TyTime)
	{
		PollBars(stop);
	});
	return true;
}

void CHQService::Stop()
{
	timer::CTimerManager::Instance().CancelAndWait(m_bar_timer);
	m_bar_timer = 0;
	m_engine.Stop();
}

bool CHQService::OnRequest(const CRequest& req)
{
	switch (req.GetType())
	{
	case _TyRequest::MARKET_SUBSCRIBE:
	case _TyRequest::MARKET_UNSUBSCRIBE:
		return HandleSubscription(req.GetConnectionId(), req);
	case _TyRequest::MARKET_STOCK_SCREEN_QUERY:
		return HandleScreen(req.GetConnectionId(), req);
	case _TyRequest::MARKET_QUOTE_QUERY:
	case _TyRequest::MARKET_BARS_QUERY:
	case _TyRequest::MARKET_SECURITIES_QUERY:
	case _TyRequest::MARKET_SECTORS_QUERY:
	case _TyRequest::MARKET_SECTOR_CONSTITUENTS_QUERY:
		return HandleQuery(req.GetConnectionId(), req);
	default:
		SendError(req.GetConnectionId(), req, 1006, "unknown request type");
		return false;
	}
}

void CHQService::HandleClientDisconnected(net::_TyConnectionId id)
{
	std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
	std::vector<market::CChannelInfo> removed = m_subscriptions.RemoveClient(id);
	if (!removed.empty())
	{
		UpdateBarFeeds(removed, false);
		m_engine.Unsubscribe(removed);
	}
}

bool CHQService::HandleSubscription(net::_TyConnectionId id, const CRequest& req)
{
	_TyRequest type = req.GetType();
	if ((_TyRequest::MARKET_SUBSCRIBE != type) && (_TyRequest::MARKET_UNSUBSCRIBE != type))
	{
		SendError(id, req, 1001, "invalid subscription type");
		return false;
	}

	bool bSubscribe = _TyRequest::MARKET_SUBSCRIBE == type;
	std::uint64_t requestId = req.GetId();
	std::vector<market::CChannelInfo> requested;
	if (!req.GetExtraData("subscriptions").empty())
	{
		CRequest::_TyExtraRows rows;
		if (!req.GetExtraData("subscriptions", rows) || rows.empty())
		{
			SendError(id, req, 1003, "subscriptions must be a nonempty JSON array");
			return false;
		}
		requested.reserve(rows.size());
		for (const auto& row : rows)
		{
			auto securityValue = row.find("security");
			auto channelValue = row.find("channel");
			if ((row.end() == securityValue) || (row.end() == channelValue))
			{
				SendError(id, req, 1003, "subscription row requires security and channel");
				return false;
			}
			market::CSecurity security = ParseSecurity(securityValue->second);
			market::Channel channel = ParseChannel(channelValue->second);
			if (!security.IsValid() || !IsRealtimeChannel(security, channel))
			{
				SendError(id, req, 1003, "invalid subscription row");
				return false;
			}
			requested.emplace_back(market::CChannelInfo{ security, channel });
		}
	}
	else
	{
		market::CSecurity security = ParseSecurity(req.GetExtraData("security"));
		market::Channel channel = ParseChannel(req.GetExtraData("channel"));
		if (security.IsValid() && IsRealtimeChannel(security, channel))
		{
			requested.emplace_back(market::CChannelInfo{ security, channel });
		}
	}
	if (requested.empty())
	{
		SendError(id, req, 1003, "invalid security or unsupported subscription channel");
		return false;
	}
	std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
	std::vector<market::CChannelInfo> changed = bSubscribe ? m_subscriptions.Subscribe(id, requested) : m_subscriptions.Unsubscribe(id, requested);
	if (!changed.empty())
	{
		UpdateBarFeeds(changed, bSubscribe);
		if (bSubscribe)
		{
			m_engine.Subscribe(changed);
		}
		else
		{
			m_engine.Unsubscribe(changed);
		}
	}

	wire::SubscriptionAck ack;
	for (const market::CChannelInfo& subscription : requested)
	{
		wire::SubscriptionResult* pResult = ack.add_results();
		pResult->mutable_security()->set_symbol(subscription.m_security.m_code);
		pResult->mutable_security()->set_exchange(ToWire(subscription.m_security.m_market));
		pResult->set_channel(static_cast<wire::Channel>(static_cast<int>(subscription.m_channel)));
		pResult->set_accepted(true);
	}

	CRequest response;
	response.SetType(req.GetType());
	response.SetErrorInfo(0, "");
	SetData(response, ack, requestId);
	SendResponse(id, response);
	if (bSubscribe)
	{
		for (const market::CChannelInfo& subscription : requested)
		{
			if (market::Channel::quote != subscription.m_channel)
			{
				continue;
			}
			std::uint64_t sequence = 0;
			std::optional<market::CQuote> quote = m_engine.QueryQuote(subscription.m_security, &sequence);
			if (quote.has_value())
			{
				wire::QuoteData quoteData;
				FillQuote(*quote, &quoteData);
				CRequest snapshot;
				snapshot.SetType(_TyRequest::MARKET_QUOTE_PUSH);
				SetData(snapshot, quoteData, 0, sequence);
				SendResponse(id, snapshot);
			}
		}
	}
	return true;
}

bool CHQService::HandleScreen(net::_TyConnectionId id, const CRequest& req)
{
	int days = 0;
	CStockScreenService::CCriteria criteria;
	std::string ratio = req.GetExtraData("minimum_volume_ratio");
	if (!utility::to_number(req.GetExtraData("breakout_days"), days) || 1 > days || 60 < days)
	{
		SendError(id, req, 1003, "invalid breakout period");
		return false;
	}
	if (!ratio.empty())
	{
		double minimum = 0.0;
		if (!utility::to_number(ratio, minimum) || !std::isfinite(minimum) || 0 >= minimum)
		{
			SendError(id, req, 1003, "invalid volume ratio");
			return false;
		}
		criteria.m_minimum_volume_ratio = minimum;
	}
	criteria.m_exclude_st = "1" == req.GetExtraData("exclude_st");
	criteria.m_sort_by_volume_ratio = "1" == req.GetExtraData("sort_by_volume_ratio");

	CRequest response;
	response.SetType(req.GetType());
	response.SetId(req.GetId());
	{
		std::unique_lock<std::mutex> lock(m_screen_mutex, std::try_to_lock);
		if (!lock.owns_lock())
		{
			SendError(id, req, StorageUnavailable, "stock screening is busy");
			return false;
		}
		std::optional<CHQEngine::_TyMarketSnapshot> snapshot = m_engine.QueryMarketSnapshot(0, false);
		if (!snapshot || market::MarketDateIndex(snapshot->m_finished_at) != market::MarketDateIndex(NowMilliseconds()))
		{
			SendError(id, req, StorageUnavailable, "today's stock snapshot is unavailable");
			return false;
		}

		constexpr std::int64_t Day = 86400000;
		constexpr std::int64_t ChinaOffset = 28800000;
		std::int64_t sessionStart = ((snapshot->m_finished_at + ChinaOffset) / Day) * Day - ChinaOffset;
		CHQRecorder::_TyScreenHistory history = m_engine.QueryScreenHistory(days, sessionStart);
		std::unordered_map<std::string, const market::CQuote*> quotes;
		for (const auto& quote : snapshot->m_quotes)
		{
			if (!quote.m_stale && 0 < quote.m_last_price && 0 <= quote.m_price_scale && 6 >= quote.m_price_scale)
			{
				quotes.emplace(quote.m_security.String(), &quote);
			}
		}

		// Snapshots recorded before names were persisted can still use today's directory.
		if (std::ranges::any_of(snapshot->m_security_infos, [](const auto& info)
		{
			return info.m_kind == market::SecurityKind::aShare && info.m_name.empty();
		}))
		{
			std::unordered_map<market::CSecurity, std::string, market::CSecurityHash> names;
			for (const auto& stock : m_engine.QuerySecurityInfos())
			{
				if (stock.m_kind == market::SecurityKind::aShare)
				{
					names.emplace(stock.m_security, stock.m_name);
				}
			}
			for (auto& info : snapshot->m_security_infos)
			{
				auto found = names.find(info.m_security);
				if (info.m_name.empty() && found != names.end())
				{
					info.m_name = found->second;
				}
			}
		}
		std::vector<CStockScreenService::CCandidate> candidates;
		std::vector<const market::CSecurityInfo*> securities;
		candidates.reserve(snapshot->m_security_infos.size());
		securities.reserve(snapshot->m_security_infos.size());
		for (const auto& info : snapshot->m_security_infos)
		{
			if (market::SecurityKind::aShare != info.m_kind ||
				((market::Exchange::sse != info.m_security.m_market) && (market::Exchange::szse != info.m_security.m_market)))
			{
				continue;
			}
			CStockScreenService::CCandidate& candidate = candidates.emplace_back();
			securities.push_back(&info);
			candidate.m_code = info.m_security.m_code;
			candidate.m_exchange = market::GetMarketString(info.m_security.m_market);
			if (!info.m_name.empty())
			{
				candidate.m_st = info.m_name.starts_with("ST") || info.m_name.starts_with("*ST") || info.m_name.starts_with("SST") || info.m_name.starts_with("S*ST");
			}
			std::string symbol = info.m_security.String();
			const auto quoteIter = quotes.find(symbol);
			if (quotes.end() == quoteIter)
			{
				continue;
			}
			const market::CQuote& quote = *quoteIter->second;
			std::int64_t multiplier = 1;
			for (int scale = quote.m_price_scale; 6 > scale; ++scale)
			{
				multiplier *= 10;
			}
			if ((std::numeric_limits<std::int64_t>::max)() / multiplier >= quote.m_last_price)
			{
				candidate.m_last_price = quote.m_last_price * multiplier;
			}
			const auto historyIter = history.find(symbol);
			if (history.end() != historyIter)
			{
				candidate.m_completed_period_high = historyIter->second.m_high;
				if (historyIter->second.m_average_volume && 0 <= quote.m_volume)
				{
					candidate.m_volume_ratio = quote.m_volume / *historyIter->second.m_average_volume;
				}
			}
		}

		std::optional<CStockScreenService::CResult> result = CStockScreenService::Screen(candidates, criteria);
		if (!result)
		{
			SendError(id, req, 1003, "invalid stock screening criteria");
			return false;
		}
		CRequest::_TyExtraRows rows;
		for (std::size_t index : result->m_rows)
		{
			if (200 == rows.size())
			{
				break;
			}
			const CStockScreenService::CCandidate& candidate = candidates[index];
			const market::CSecurityInfo& info = *securities[index];
			auto& row = rows.emplace_back();
			row.emplace("code", candidate.m_code);
			row.emplace("exchange", candidate.m_exchange);
			row.emplace("name", info.m_name);
			const market::CQuote& quote = *quotes.at(info.m_security.String());
			if (0 < quote.m_pre_close)
			{
				row.emplace("change_percent", std::to_string((static_cast<double>(quote.m_last_price) / quote.m_pre_close - 1.0) * 100));
			}
			if (candidate.m_volume_ratio)
			{
				row.emplace("volume_ratio", std::to_string(*candidate.m_volume_ratio));
			}
		}
		response.SetExtraData("screen_rows", rows);
		response.SetExtraData("data_time_ms", std::to_string(snapshot->m_finished_at));
		response.SetExtraData("missing_data_count", std::to_string(result->m_missing_data_count));
		response.SetExtraData("universe_count", std::to_string(candidates.size()));
		response.SetExtraData("match_count", std::to_string(result->m_rows.size()));
	}
	return SendResponse(id, response);
}

bool CHQService::HandleQuery(net::_TyConnectionId id, const CRequest& req)
{
	std::uint64_t requestId = req.GetId();
	_TyRequest type = req.GetType();
	if (_TyRequest::MARKET_QUOTE_QUERY == type && "market_overview" == req.GetExtraData("view"))
	{
		CRequest response;
		response.SetType(type);
		response.SetId(requestId);
		response.SetExtraData("market_overview", MarketOverviewJson());
		return SendResponse(id, response);
	}
	if (_TyRequest::MARKET_QUOTE_QUERY == type && req.GetData().has_market_snapshot_query())
	{
		const wire::MarketSnapshotQuery& query = req.GetData().market_snapshot_query();
		std::uint32_t limit = query.has_limit() ? query.limit() : 100;
		const std::string& board = query.board();
		const std::string& scope = query.scope();
		bool validBoard = board.empty() || "gainers" == board || "losers" == board || "turnover" == board;
		bool validScope = scope.empty() || "a_share" == scope || "index" == scope || "fund" == scope || "convertible_bond" == scope || "hk" == scope;
		if (0 == limit || 500 < limit || (0 != query.offset() && 0 == query.version()) || !validBoard || !validScope)
		{
			SendError(id, req, 1003, "invalid snapshot query");
			return false;
		}
		_TyMarketSnapshotPage page;
		MarketSnapshotJson(query.version(), query.offset(), limit, board, scope, query.allow_partial(), &page);
		CRequest response;
		response.SetType(type);
		SetData(response, page, requestId);
		return SendResponse(id, response);
	}
	if (_TyRequest::MARKET_QUOTE_QUERY == type && "market_snapshot" == req.GetExtraData("view"))
	{
		std::int64_t version = 0;
		std::int64_t offset = 0;
		std::int64_t limit = 100;
		std::string limitValue = req.GetExtraData("limit");
		std::string board = req.GetExtraData("board");
		std::string scope = req.GetExtraData("scope");
		bool validBoard = board.empty() || "gainers" == board || "losers" == board || "turnover" == board;
		bool validScope = scope.empty() || "a_share" == scope || "index" == scope || "fund" == scope || "convertible_bond" == scope || "hk" == scope;
		if (!ParseMilliseconds(req.GetExtraData("version"), version) || !ParseMilliseconds(req.GetExtraData("offset"), offset) || (!limitValue.empty() && !ParseMilliseconds(limitValue, limit)) || 0 > version || 0 > offset || 0 >= limit || 500 < limit || (0 != offset && 0 == version) || !validBoard || !validScope)
		{
			SendError(id, req, 1003, "invalid snapshot query");
			return false;
		}
		CRequest response;
		response.SetType(type);
		response.SetId(requestId);
		response.SetExtraData("market_snapshot", MarketSnapshotJson(version, offset, limit, board, scope, "1" == req.GetExtraData("partial")));
		return SendResponse(id, response);
	}
	if (_TyRequest::MARKET_SECURITIES_QUERY == type)
	{
		wire::SecurityList result;
		std::vector<market::CSecurityInfo> securityInfos = m_engine.QuerySecurityInfos();
		if (securityInfos.empty())
		{
			SendError(id, req, StorageUnavailable, "security directory is not ready");
			return false;
		}
		std::uint64_t version = 1469598103934665603ULL;
		for (const market::CSecurityInfo& info : securityInfos)
		{
			wire::SecurityInfo* pInfo = result.add_securities();
			FillSecurityInfo(info, pInfo);
			HashString(version, info.m_security.m_code);
			version = (version ^ static_cast<std::uint64_t>(info.m_security.m_market)) * 1099511628211ULL;
			HashString(version, info.m_name);
			HashString(version, info.m_status);
			for (const std::string& strAlias : info.m_pinyin_full_aliases)
			{
				HashString(version, strAlias);
			}
			for (const std::string& strAlias : info.m_pinyin_short_aliases)
			{
				HashString(version, strAlias);
			}
		}
		result.set_version(static_cast<std::int64_t>(version));
		CRequest response;
		response.SetType(type);
		SetData(response, result, requestId);
		return SendResponse(id, response);
	}
	if (_TyRequest::MARKET_SECTORS_QUERY == type)
	{
		int nSectorType = 0;
		if (!utility::to_number(req.GetExtraData("sector_type"), nSectorType) || (static_cast<int>(market::SectorType::industry) != nSectorType))
		{
			SendError(id, req, 1003, "unsupported sector type");
			return false;
		}
		std::vector<market::CSector> sectors = m_engine.QuerySectors(market::SectorType::industry);
		if (sectors.empty())
		{
			SendError(id, req, StorageUnavailable, "sector data is unavailable");
			return false;
		}
		wire::SectorList result;
		result.set_type(wire::SECTOR_TYPE_INDUSTRY);
		result.set_snapshot_time_ms(sectors.front().m_snapshot_time);
		result.set_source("sw");
		for (const auto& sector : sectors)
		{
			FillSector(sector, result.add_sectors());
		}
		CRequest response;
		response.SetType(type);
		SetData(response, result, requestId);
		return SendResponse(id, response);
	}
	if (_TyRequest::MARKET_SECTOR_CONSTITUENTS_QUERY == type)
	{
		int nSectorType = 0;
		std::string strSectorCode = req.GetExtraData("sector_code");
		if (!utility::to_number(req.GetExtraData("sector_type"), nSectorType) || (static_cast<int>(market::SectorType::industry) != nSectorType) || strSectorCode.empty())
		{
			SendError(id, req, 1003, "invalid sector constituent request");
			return false;
		}
		market::CSectorConstituents constituents = m_engine.QuerySectorConstituents(market::SectorType::industry, strSectorCode);
		if (constituents.m_sector.m_code.empty())
		{
			SendError(id, req, StorageUnavailable, "sector constituents are unavailable");
			return false;
		}
		wire::SectorConstituents result;
		result.set_type(wire::SECTOR_TYPE_INDUSTRY);
		FillSector(constituents.m_sector, result.mutable_sector());
		result.set_snapshot_time_ms(constituents.m_snapshot_time);
		result.set_source("sw");
		for (const auto& info : constituents.m_securities)
		{
			wire::SecurityInfo* pInfo = result.add_securities();
			FillSecurityInfo(info, pInfo);
			pInfo->set_reference_pre_close(info.m_reference_pre_close);
			pInfo->set_limit_up(info.m_limit_up);
			pInfo->set_limit_down(info.m_limit_down);
			pInfo->set_no_price_limit(info.m_no_price_limit);
			std::optional<market::CQuote> quote = m_engine.QueryQuote(info.m_security);
			if (quote.has_value() && 0 < quote->m_last_price)
			{
				if (4 == quote->m_price_scale && 0 < info.m_reference_pre_close)
				{
					quote->m_pre_close = info.m_reference_pre_close;
				}
				FillQuote(*quote, pInfo->mutable_quote());
			}
		}
		CRequest response;
		response.SetType(type);
		SetData(response, result, requestId);
		return SendResponse(id, response);
	}

	market::CSecurity security = ParseSecurity(req.GetExtraData("security"));
	market::Channel channel = _TyRequest::MARKET_QUOTE_QUERY == type ? market::Channel::quote : ParseChannel(req.GetExtraData("channel"));
	if (!security.IsValid() || ((market::Channel::quote != channel) && (market::Channel::bar_1m != channel) && (market::Channel::bar_1d != channel) && (market::Channel::intraday != channel)))
	{
		SendError(id, req, 1003, "invalid security or unsupported query channel");
		return false;
	}
	wire::QueryResponse result;
	wire::QueryResponse* pResult = &result;
	pResult->mutable_security()->set_symbol(security.m_code);
	pResult->mutable_security()->set_exchange(ToWire(security.m_market));
	pResult->set_channel(static_cast<wire::Channel>(static_cast<int>(channel)));

	CRequest response;
	if (market::Channel::quote == channel)
	{
		std::optional<market::CQuote> quote = m_engine.QueryDisplayQuote(security);
		pResult->set_found(quote.has_value());
		if (quote.has_value())
		{
			FillQuote(*quote, pResult->mutable_quote());
		}
	}
	else
	{
		std::int64_t begin = 0;
		std::int64_t end = 0;
		if (!ParseMilliseconds(req.GetExtraData("begin_time_ms"), begin) || !ParseMilliseconds(req.GetExtraData("end_time_ms"), end))
		{
			SetError(response, req, 1004, "invalid query time range");
			SendResponse(id, response);
			return false;
		}
		std::int64_t effectiveEnd = 0 == end ? NowMilliseconds() : end;
		if ((0 > begin) || (0 > end) || (effectiveEnd < begin))
		{
			SetError(response, req, 1004, "invalid query time range");
			SendResponse(id, response);
			return false;
		}
		market::CProviderStatus history{ true, "" };
		if (market::Channel::intraday == channel)
		{
			std::int64_t days = 0;
			std::string requested = req.GetExtraData("trading_days");
			if (!requested.empty() && (!ParseMilliseconds(requested, days) || days < 1 || days > 10))
			{
				SendError(id, req, 1004, "invalid intraday trading days");
				return false;
			}
			auto points = m_engine.QueryIntraday(security, begin, effectiveEnd, history, static_cast<int>(days));
			if (points.empty() && !history.m_healthy)
			{
				SendError(id, req, StorageUnavailable, "intraday provider is unavailable");
				return false;
			}
			pResult->set_found(!points.empty());
			for (const auto& point : points)
			{
				wire::BarData* row = pResult->add_bars();
				row->set_channel(pResult->channel());
				row->set_begin_time_ms(point.m_time);
				row->set_close_price(point.m_price);
				row->set_price_scale(4);
				row->set_volume(point.m_volume);
				row->set_turnover(point.m_turnover);
				row->set_source(point.m_source);
			}
			response.SetType(type);
			SetData(response, result, requestId);
			return SendResponse(id, response);
		}
		std::vector<market::CBar> bars = m_engine.QueryBars(security, channel, begin, end, &history);
		if (bars.empty() && !history.m_healthy)
		{
			SetError(response, req, StorageUnavailable,
				history.m_detail.empty() ? "history provider is unavailable" : history.m_detail);
			SendResponse(id, response);
			return false;
		}
		if (market::Channel::bar_1m == channel)
		{
			response.SetExtraData("history_coverage", "unverified");
			if (!bars.empty())
			{
				response.SetExtraData("first_bar_time_ms", std::to_string(bars.front().m_begin_time));
				response.SetExtraData("last_bar_time_ms", std::to_string(bars.back().m_begin_time));
			}
		}
		pResult->set_found(!bars.empty());
		for (const market::CBar& bar : bars)
		{
			FillBar(bar, pResult->add_bars());
		}
	}
	response.SetType(type);
	SetData(response, result, requestId);
	SendResponse(id, response);
	return true;
}

void CHQService::UpdateBarFeeds(const std::vector<market::CChannelInfo>& changes, bool subscribe)
{
	for (const auto& info : changes)
	{
		if (!IsBarChannel(info.m_channel))
		{
			continue;
		}
		if (subscribe)
		{
			CBarFeed& feed = m_bar_feeds.emplace_back();
			feed.m_info = info;
			feed.m_generation = ++m_bar_generation;
		}
		else
		{
			std::erase_if(m_bar_feeds, [&info](const CBarFeed& feed)
			{
				return feed.m_info.m_security == info.m_security && feed.m_info.m_channel == info.m_channel;
			});
		}
	}
}

void CHQService::PollBars(std::stop_token stop)
{
	std::int64_t now = NowMilliseconds();
	std::int64_t minute = (now / 60000 + 480) % 1440;
	std::chrono::sys_days today{ std::chrono::days{ (now + 28800000) / 86400000 } };
	if (stop.stop_requested() || minute < 570 || (minute > 690 && minute < 780) || !m_bar_calendar.IsTradingDay(today, datetime::Market::Mainland))
	{
		return;
	}
	market::CChannelInfo info;
	std::uint64_t generation = 0;
	{
		std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
		const auto vIter = std::ranges::min_element(m_bar_feeds, {}, &CBarFeed::m_next_poll);
		if (m_bar_feeds.end() == vIter || now < vIter->m_next_poll || (905 < minute && 0 != vIter->m_next_poll))
		{
			return;
		}
		info = vIter->m_info;
		generation = vIter->m_generation;
		std::int64_t boundary = (now / 60000 + 1) * 60000;
		bool nearClose = now % 60000 < 5000 && (market::Channel::bar_1m == info.m_channel || 900 == minute);
		vIter->m_next_poll = (std::min)(boundary, now + (nearClose ? 1500 : 15000));
	}
	try
	{
		// A provider timestamp alone never proves that a bar is final.
		std::int64_t begin = market::Channel::bar_1m == info.m_channel ? (std::min)(now, now / 86400000 * 86400000 + 25200000) - 180000 : now / 86400000 * 86400000;
		auto bars = m_engine.QueryBars(info.m_security, info.m_channel, begin, now);
		if (stop.stop_requested() || bars.empty())
		{
			return;
		}
		if (!bars.back().m_completed && 1 < bars.size() && bars[bars.size() - 2].m_completed)
		{
			PublishBar(bars[bars.size() - 2], generation);
		}
		PublishBar(bars.back(), generation);
	}
	catch (const std::exception& error)
	{
		CLogger::Write(Level::Error, "market", "Bar refresh failed for ", info.m_security.String(), " ", error.what());
	}
}

void CHQService::PublishBar(const market::CBar& bar, std::uint64_t generation)
{
	if (bar.m_completed && (bar.m_end_time <= bar.IntervalBegin() || bar.m_end_time > NowMilliseconds() || 0 == bar.m_data_version || bar.m_basis_version.empty() || "none" != bar.m_adjustment))
	{
		return;
	}
	_TyBarData data;
	FillBar(bar, &data);
	std::string payload = data.SerializeAsString();
	std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
	const auto vIter = std::ranges::find(m_bar_feeds, generation, &CBarFeed::m_generation);
	if (m_bar_feeds.end() == vIter || !m_broadcastHandler || vIter->m_info.m_security != bar.m_security || vIter->m_info.m_channel != bar.m_channel)
	{
		return;
	}
	std::string& last = bar.m_completed ? vIter->m_last_close : vIter->m_last_update;
	if (last == payload)
	{
		return;
	}
	last = std::move(payload);
	CRequest request;
	request.SetType(_TyRequest::MARKET_QUOTE_PUSH);
	SetData(request, data, 0, ++m_bar_sequence);
	m_broadcastHandler(m_subscriptions.GetSubscriberIds(vIter->m_info), request);
}

void CHQService::OnQuote(const market::CQuote& quote, std::uint64_t nSequence)
{
	wire::QuoteData quoteData;
	FillQuote(quote, &quoteData);
	CRequest request;
	request.SetType(_TyRequest::MARKET_QUOTE_PUSH);
	SetData(request, quoteData, 0, nSequence);
	market::CChannelInfo subscription{ quote.m_security, market::Channel::quote };
	std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
	if (m_broadcastHandler)
	{
		m_broadcastHandler(m_subscriptions.GetSubscriberIds(subscription), request);
	}
}

void CHQService::OnDepth(market::CDepth&& depth)
{
	std::uint64_t nSequence = ++m_depth_sequence;
	wire::DepthData depthData;
	wire::DepthData* pValue = &depthData;
	pValue->mutable_security()->set_symbol(depth.m_security.m_code);
	pValue->mutable_security()->set_exchange(ToWire(depth.m_security.m_market));
	pValue->set_exchange_time_ms(depth.m_exchange_time);
	pValue->set_receive_time_ms(depth.m_receive_time);
	pValue->set_source(depth.m_source);
	pValue->set_stale(depth.m_stale);
	for (const market::CPriceLevel& level : depth.m_bids)
	{
		wire::PriceLevel* pLevel = pValue->add_bids();
		pLevel->set_price(level.m_price);
		pLevel->set_volume(level.m_volume);
		pLevel->set_price_scale(level.m_price_scale);
	}
	for (const market::CPriceLevel& level : depth.m_asks)
	{
		wire::PriceLevel* pLevel = pValue->add_asks();
		pLevel->set_price(level.m_price);
		pLevel->set_volume(level.m_volume);
		pLevel->set_price_scale(level.m_price_scale);
	}
	CRequest request;
	request.SetType(_TyRequest::MARKET_DEPTH_PUSH);
	SetData(request, depthData, 0, nSequence);
	market::CChannelInfo subscription{ depth.m_security, market::Channel::depth };
	std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
	if (m_broadcastHandler)
	{
		m_broadcastHandler(m_subscriptions.GetSubscriberIds(subscription), request);
	}
}

std::string CHQService::HealthJson() const
{
	market::CProviderStatus realtime = m_engine.RealtimeStatus();
	market::CProviderStatus history = m_engine.HistoryStatus();
	std::ostringstream out;
	out << "{\"status\":\"" << ((realtime.m_healthy && history.m_healthy) ? "ok" : "degraded")
		<< "\",\"python\":" << (((nullptr != m_python_runtime) && m_python_runtime->IsInitialized()) ? "true" : "false")
		<< ",\"sqlite\":" << (m_engine.IsRecorderOpen() ? "true" : "false")
		<< ",\"realtime\":" << (realtime.m_healthy ? "true" : "false")
		<< ",\"history\":" << (history.m_healthy ? "true" : "false") << "}";
	return out.str();
}

std::string CHQService::MetricsText(std::size_t nClients) const
{
	std::ostringstream out;
	out << "hqmarket_clients " << nClients
		<< "\nhqmarket_quotes_cached " << m_engine.QuoteCount() << "\n";
	out << m_engine.MarketMetrics();
	return out.str();
}

std::string CHQService::QuoteJson(const std::string& strSecurity) const
{
	std::optional<market::CQuote> quote = m_engine.QueryDisplayQuote(ParseSecurity(strSecurity));
	if (!quote.has_value())
	{
		return "{}";
	}
	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	std::string security = quote->m_security.String();
	writer.StartObject();
	writer.Key("security");
	writer.String(security.data(), static_cast<rapidjson::SizeType>(security.size()));
	writer.Key("exchange_time_ms");
	writer.Int64(quote->m_exchange_time);
	writer.Key("receive_time_ms");
	writer.Int64(quote->m_receive_time);
	writer.Key("last_price");
	writer.Int64(quote->m_last_price);
	writer.Key("price_scale");
	writer.Int(quote->m_price_scale);
	writer.Key("volume");
	writer.Int64(quote->m_volume);
	writer.Key("turnover");
	writer.Int64(quote->m_turnover);
	writer.Key("source");
	writer.String(quote->m_source.data(), static_cast<rapidjson::SizeType>(quote->m_source.size()));
	writer.Key("stale");
	writer.Bool(quote->m_stale);
	writer.EndObject();
	return buffer.GetString();
}

std::string CHQService::MarketOverviewJson() const
{
	std::int64_t now = NowMilliseconds();
	std::optional<CHQEngine::CMarketOverview> overview = m_engine.QueryMarketOverview(now);
	if (!overview.has_value())
	{
		return R"({"status":"preparing"})";
	}
	std::int64_t day = market::MarketDateIndex(overview->m_snapshot_time);
	std::chrono::year_month_day date{ std::chrono::sys_days{ std::chrono::days{ day } } };
	int tradingDay = static_cast<int>(date.year()) * 10000 + static_cast<int>(static_cast<unsigned>(date.month())) * 100 + static_cast<int>(static_cast<unsigned>(date.day()));
	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	writer.StartObject();
	writer.Key("status");
	writer.String(overview->m_complete ? "complete" : "partial");
	writer.Key("historical");
	writer.Bool(day != market::MarketDateIndex(now));
	writer.Key("version");
	writer.Uint64(overview->m_version);
	writer.Key("snapshot_time_ms");
	writer.Int64(overview->m_snapshot_time);
	writer.Key("trading_day");
	writer.Int(tradingDay);
	writer.Key("expected");
	writer.Uint64(overview->m_expected);
	writer.Key("valid");
	writer.Uint64(overview->m_valid);
	writer.Key("halted");
	writer.Uint64(overview->m_halted);
	writer.Key("turnover_cents");
	writer.Int64(overview->m_turnover_cents);
	writer.Key("rising");
	writer.Uint64(overview->m_rising);
	writer.Key("falling");
	writer.Uint64(overview->m_falling);
	writer.Key("flat");
	writer.Uint64(overview->m_flat);
	writer.Key("limit_up");
	if (overview->m_limits_available)
	{
		writer.Uint64(overview->m_limit_up);
		writer.Key("limit_down");
		writer.Uint64(overview->m_limit_down);
	}
	else
	{
		writer.Null();
		writer.Key("limit_down");
		writer.Null();
	}
	writer.Key("distribution");
	writer.StartArray();
	for (std::size_t count : overview->m_distribution)
	{
		writer.Uint64(count);
	}
	writer.EndArray();
	writer.EndObject();
	return buffer.GetString();
}

std::string CHQService::MarketSnapshotJson(std::uint64_t version, std::size_t offset, std::size_t limit, const std::string& board, const std::string& scope, bool allowPartial, _TyMarketSnapshotPage* page) const
{
	std::optional<CHQEngine::_TyMarketSnapshot> snapshot = m_engine.QueryMarketSnapshot(version, "hk" == scope, !board.empty() && !allowPartial);
	if (!snapshot.has_value())
	{
		if (nullptr != page)
		{
			page->set_status(0 == version ? "preparing" : "version_expired");
			return {};
		}
		return 0 == version ? "{\"status\":\"preparing\"}" : "{\"status\":\"version_expired\"}";
	}
	std::unordered_set<market::CSecurity, market::CSecurityHash> halted;
	if (!scope.empty() || !board.empty())
	{
		std::string selected = scope.empty() ? "a_share" : scope;
		std::unordered_set<market::CSecurity, market::CSecurityHash> securities;
		for (const auto& info : snapshot->m_security_infos)
		{
			bool matches = ("a_share" == selected && market::SecurityKind::aShare == info.m_kind) || ("index" == selected && market::SecurityKind::index == info.m_kind) || ("fund" == selected && market::SecurityKind::fund == info.m_kind) || ("convertible_bond" == selected && market::SecurityKind::convertibleBond == info.m_kind) || ("hk" == selected && market::Exchange::hkex == info.m_security.m_market && (board.empty() || market::SecurityKind::hkStock == info.m_kind));
			if (matches)
			{
				securities.emplace(info.m_security);
				if ("halted" == info.m_status)
				{
					halted.emplace(info.m_security);
				}
			}
		}
		snapshot->m_expected = securities.size();
		std::erase_if(snapshot->m_quotes, [&securities](const market::CQuote& quote)
		{
			return !securities.contains(quote.m_security);
		});
	}
	else
	{
		for (const auto& info : snapshot->m_security_infos)
		{
			if ("halted" == info.m_status)
			{
				halted.emplace(info.m_security);
			}
		}
	}
	std::size_t covered = halted.size();
	for (const auto& quote : snapshot->m_quotes)
	{
		if (!halted.contains(quote.m_security))
		{
			++covered;
		}
	}
	bool partial = 0 == snapshot->m_expected || covered < snapshot->m_expected;
	bool priorDate = market::MarketDateIndex(snapshot->m_finished_at) != market::MarketDateIndex(NowMilliseconds());
	if (!board.empty() && "hk" == scope && !snapshot->m_directory_verified)
	{
		partial = true;
	}
	bool boardPreparing = !board.empty() && (0 == snapshot->m_expected || priorDate || ((partial || !snapshot->m_directory_verified) && !allowPartial));
	std::size_t received = snapshot->m_quotes.size();
	std::vector<market::CQuote>& quotes = snapshot->m_quotes;
	std::size_t unknownExchangeTime = std::ranges::count_if(quotes, [](const market::CQuote& quote)
	{
		return 0 == quote.m_exchange_time;
	});
	if (boardPreparing)
	{
		quotes.clear();
	}
	else if (!board.empty())
	{
		std::erase_if(quotes, [&board, &halted](const market::CQuote& quote)
		{
			if (0 >= quote.m_last_price || halted.contains(quote.m_security))
			{
				return true;
			}
			if ("turnover" == board)
			{
				return 0 >= quote.m_turnover;
			}
			return 0 >= quote.m_pre_close || ("gainers" == board ? quote.m_last_price <= quote.m_pre_close : quote.m_last_price >= quote.m_pre_close);
		});
	}
	std::ranges::sort(quotes, [&board](const market::CQuote& left, const market::CQuote& right)
	{
		if ("turnover" == board && left.m_turnover != right.m_turnover)
		{
			return left.m_turnover > right.m_turnover;
		}
		if ("gainers" == board || "losers" == board)
		{
			long double leftRatio = static_cast<long double>(left.m_last_price) / left.m_pre_close;
			long double rightRatio = static_cast<long double>(right.m_last_price) / right.m_pre_close;
			if (leftRatio != rightRatio)
			{
				return "gainers" == board ? leftRatio > rightRatio : leftRatio < rightRatio;
			}
		}
		return left.m_security.m_market != right.m_security.m_market ? left.m_security.m_market < right.m_security.m_market : left.m_security.m_code < right.m_security.m_code;
	});

	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	writer.StartObject();
	writer.Key("version");
	writer.Uint64(snapshot->m_version);
	writer.Key("expected");
	writer.Uint64(snapshot->m_expected);
	writer.Key("received");
	writer.Uint64(received);
	writer.Key("missing");
	writer.Uint64(snapshot->m_expected - (std::min)(covered, snapshot->m_expected));
	writer.Key("confirmed_halted");
	writer.Uint64(halted.size());
	writer.Key("unknown_exchange_time");
	writer.Uint64(unknownExchangeTime);
	writer.Key("started_at_ms");
	writer.Int64(snapshot->m_started_at);
	writer.Key("finished_at_ms");
	writer.Int64(snapshot->m_finished_at);
	writer.Key("partial");
	writer.Bool(partial);
	writer.Key("directory_verified");
	writer.Bool(snapshot->m_directory_verified);
	writer.Key("prior_date");
	writer.Bool(priorDate);
	writer.Key("status");
	writer.String(boardPreparing ? "preparing" : "ready");
	std::size_t start = (std::min)(offset, quotes.size());
	std::size_t end = start + (std::min)(limit, quotes.size() - start);
	if (nullptr != page)
	{
		page->set_status(boardPreparing ? "preparing" : "ready");
		page->set_version(snapshot->m_version);
		page->set_expected(snapshot->m_expected);
		page->set_received(received);
		page->set_missing(snapshot->m_expected - (std::min)(covered, snapshot->m_expected));
		page->set_confirmed_halted(halted.size());
		page->set_unknown_exchange_time(unknownExchangeTime);
		page->set_started_at_ms(snapshot->m_started_at);
		page->set_finished_at_ms(snapshot->m_finished_at);
		page->set_partial(partial);
		page->set_directory_verified(snapshot->m_directory_verified);
		page->set_prior_date(priorDate);
		page->set_turnover_scale(2);
		if (end < quotes.size())
		{
			page->set_next_offset(end);
		}
		for (std::size_t index = start; index < end; ++index)
		{
			FillQuote(quotes[index], page->add_quotes());
		}
		return {};
	}
	writer.Key("next_offset");
	if (end < quotes.size())
	{
		writer.Uint64(end);
	}
	else
	{
		writer.Null();
	}
	writer.Key("quotes");
	writer.StartArray();
	for (std::size_t index = start; index < end; ++index)
	{
		const market::CQuote& quote = quotes[index];
		std::string security = quote.m_security.String();
		writer.StartObject();
		writer.Key("security");
		writer.String(security.c_str());
		writer.Key("last_price");
		writer.Int64(quote.m_last_price);
		writer.Key("pre_close");
		writer.Int64(quote.m_pre_close);
		writer.Key("price_scale");
		writer.Int(quote.m_price_scale);
		writer.Key("open_price");
		writer.Int64(quote.m_open_price);
		writer.Key("high_price");
		writer.Int64(quote.m_high_price);
		writer.Key("low_price");
		writer.Int64(quote.m_low_price);
		writer.Key("volume");
		writer.Int64(quote.m_volume);
		writer.Key("turnover");
		writer.Int64(quote.m_turnover);
		writer.Key("turnover_scale");
		writer.Int(2);
		writer.Key("exchange_time_ms");
		writer.Int64(quote.m_exchange_time);
		writer.Key("receive_time_ms");
		writer.Int64(quote.m_receive_time);
		writer.Key("source");
		writer.String(quote.m_source.c_str());
		writer.EndObject();
	}
	writer.EndArray();
	writer.EndObject();
	return buffer.GetString();
}

std::string CHQService::SecurityInfosJson() const
{
	std::vector<market::CSecurityInfo> values = m_engine.QuerySecurityInfos();
	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	writer.StartArray();
	for (const market::CSecurityInfo& info : values)
	{
		std::string security = info.m_security.String();
		writer.StartObject();
		writer.Key("security");
		writer.String(security.data(), static_cast<rapidjson::SizeType>(security.size()));
		writer.Key("name");
		writer.String(info.m_name.data(), static_cast<rapidjson::SizeType>(info.m_name.size()));
		writer.Key("status");
		writer.String(info.m_status.data(), static_cast<rapidjson::SizeType>(info.m_status.size()));
		writer.EndObject();
	}
	writer.EndArray();
	return buffer.GetString();
}

std::string CHQService::BarsJson(const std::string& strSecurity, const std::string& strChannel, const std::string& strBeginTime, const std::string& strEndTime, int& status, std::optional<std::pair<std::int64_t, std::int64_t>>& returnedRange)
{
	market::CSecurity security = ParseSecurity(strSecurity);
	market::Channel channel = strChannel.empty() ? market::Channel::bar_1d : ParseChannel(strChannel);
	if (security.m_code.empty() || market::Exchange::unknown == security.m_market ||
		(!IsBarChannel(channel) && channel < market::Channel::intraday))
	{
		status = 400;
		return R"({"error":"invalid info or bar channel"})";
	}
	std::int64_t begin = 0;
	std::int64_t end = 0;
	if ((!strBeginTime.empty() && !ParseMilliseconds(strBeginTime, begin)) ||
		(!strEndTime.empty() && !ParseMilliseconds(strEndTime, end)))
	{
		status = 400;
		return R"({"error":"invalid query time range"})";
	}
	std::int64_t effectiveEnd = 0 == end ? NowMilliseconds() : end;
	if (0 > begin || 0 > end || effectiveEnd < begin)
	{
		status = 400;
		return R"({"error":"invalid query time range"})";
	}
	market::CProviderStatus history{ true, "" };
	if (market::Channel::intraday == channel)
	{
		std::vector<market::CIntradayPoint> points = m_engine.QueryIntraday(security, begin, effectiveEnd, history);
		if (points.empty() && !history.m_healthy)
		{
			status = 503;
			return R"({"error":"intraday provider is unavailable"})";
		}
		status = 200;
		rapidjson::StringBuffer buffer;
		rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
		writer.StartArray();
		for (const auto& point : points)
		{
			writer.StartObject();
			writer.Key("time_ms");
			writer.Int64(point.m_time);
			writer.Key("price");
			writer.Int64(point.m_price);
			writer.Key("price_scale");
			writer.Int(4);
			writer.Key("volume");
			writer.Int64(point.m_volume);
			writer.Key("source");
			writer.String(point.m_source.data(), static_cast<rapidjson::SizeType>(point.m_source.size()));
			writer.EndObject();
		}
		writer.EndArray();
		return buffer.GetString();
	}
	std::vector<market::CBar> values = m_engine.QueryBars(security, channel, begin, end, &history);
	if (values.empty() && !history.m_healthy)
	{
		status = 503;
		return R"({"error":"history provider is unavailable"})";
	}
	status = 200;
	if (!values.empty())
	{
		returnedRange.emplace(values.front().m_begin_time, values.back().m_begin_time);
	}
	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	writer.StartArray();
	for (const market::CBar& bar : values)
	{
		std::string dataVersion = std::to_string(bar.m_data_version);
		writer.StartObject();
		writer.Key("begin_time_ms");
		writer.Int64(bar.IntervalBegin());
		writer.Key("open");
		writer.Int64(bar.m_open_price);
		writer.Key("high");
		writer.Int64(bar.m_high_price);
		writer.Key("low");
		writer.Int64(bar.m_low_price);
		writer.Key("close");
		writer.Int64(bar.m_close_price);
		writer.Key("source");
		writer.String(bar.m_source.data(), static_cast<rapidjson::SizeType>(bar.m_source.size()));
		writer.Key("turnover");
		if (bar.m_hasTurnover)
		{
			writer.Int64(bar.m_turnover);
		}
		else
		{
			writer.Null();
		}
		writer.Key("volume");
		writer.Int64(bar.m_volume);
		writer.Key("price_scale");
		writer.Int(bar.m_price_scale);
		writer.Key("completed");
		writer.Bool(bar.m_completed);
		writer.Key("end_time_ms");
		writer.Int64(bar.m_end_time);
		writer.Key("data_version");
		writer.String(dataVersion.data(), static_cast<rapidjson::SizeType>(dataVersion.size()));
		writer.EndObject();
	}
	writer.EndArray();
	return buffer.GetString();
}

void CHQService::SetBroadcastHandler(_TyBroadcastHandler&& handler)
{
	std::lock_guard<std::recursive_mutex> lock(m_subscriptions_mutex);
	m_broadcastHandler = std::move(handler);
}

void CHQService::SetReplyHandler(_TyReplyHandler&& handler)
{
	std::lock_guard<std::mutex> lock(m_reply_mutex);
	m_handler_reply = std::move(handler);
}

void CHQService::SetQuoteHandler(_TyQuoteHandler&& handler)
{
	m_engine.SetQuoteHandler(std::move(handler));
}

void CHQService::SetDepthHandler(_TyDepthHandler&& handler)
{
	m_engine.SetDepthHandler(std::move(handler));
}

bool CHQService::SendResponse(net::_TyConnectionId id, const CRequest& req) const
{
	_TyReplyHandler handler;
	{
		std::lock_guard<std::mutex> lock(m_reply_mutex);
		handler = m_handler_reply;
	}
	return nullptr != handler && handler(id, req);
}

void CHQService::SendError(net::_TyConnectionId id, const CRequest& req, int code, const std::string& message) const
{
	CRequest response;
	SetError(response, req, code, message);
	SendResponse(id, response);
}
