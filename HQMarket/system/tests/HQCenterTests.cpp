#include "../../quote/DailyClose.h"
#include "../CHQCenter.h"
#include "../../request/request.pb.h"
#include "../CHQService.h"
#include "../../network/CHttpServer.h"
#include "../../python/CPythonRuntime.h"
#include "../../database/CDBEngine.h"
#include "HQTestBoundaries.h"
#include "../../quote/BarAggregation.h"
#include <cstdlib>
#include <fstream>
#include "../../common/datetime.h"
#include <filesystem>
#include <iostream>
#include <limits>
#include <thread>
#include <rapidjson/document.h>
#include "../../database/IDataBase.h"
#include "../../quote/CHQRecorder.h"
#include <stdexcept>

class CHQRoutingTests
{
	static void Check(bool condition, const char* message)
	{
		if (!condition)
		{
			throw std::runtime_error(message);
		}
	}

	static CRequest Request(net::_TyConnectionId id, _TyRequest type, std::uint64_t requestId)
	{
		CRequest req;
		req.SetConnectionId(id);
		req.SetType(type);
		req.SetId(requestId);
		req.SetExtraData("security", "600519.SSE");
		req.SetExtraData("channel", "quote");
		return req;
	}

	using _TyHttpHandler = std::function<std::unique_ptr<net::CHttpResponseData>(const net::CHttpRequest&)>;
	static std::unique_ptr<net::CHttpResponseData> Http(_TyHttpHandler&& handler)
	{
		net::CHttpServer server(0);
		server.RegisterHandler(net::HttpMethod::GET, "/offline", std::move(handler));
		return std::move(hqtest::State().m_http_response);
	}

	static void CheckMarketOverview()
	{
		CHQRecorder::CMarketSnapshot snapshot;
		snapshot.m_version = 17;
		snapshot.m_finished_at = 1700000000000;
		snapshot.m_directory_verified = true;
		for (int index = 0; 13 > index; ++index)
		{
			market::CSecurityInfo info;
			info.m_security = { std::to_string(600001 + index), 7 > index ? market::Exchange::sse : market::Exchange::szse };
			info.m_kind = market::SecurityKind::aShare;
			info.m_limit_down = 940000;
			info.m_limit_up = 1060000;
			info.m_no_price_limit = 6 == index;
			snapshot.m_security_infos.push_back(info);

			market::CQuote quote;
			quote.m_security = info.m_security;
			quote.m_exchange_time = snapshot.m_finished_at;
			quote.m_pre_close = 1000000;
			quote.m_last_price = quote.m_pre_close + (index - 6) * 10000;
			quote.m_turnover = 100 * (index + 1);
			snapshot.m_quotes.push_back(quote);
		}
		snapshot.m_security_infos.push_back(snapshot.m_security_infos.front());
		snapshot.m_quotes.push_back(snapshot.m_quotes.front());
		market::CSecurityInfo halted;
		halted.m_security = { "600100", market::Exchange::sse };
		halted.m_kind = market::SecurityKind::aShare;
		halted.m_status = "halted";
		snapshot.m_security_infos.push_back(halted);
		for (market::SecurityKind kind : { market::SecurityKind::index, market::SecurityKind::fund, market::SecurityKind::convertibleBond })
		{
			market::CSecurityInfo excluded;
			excluded.m_security = { std::to_string(static_cast<int>(kind)), market::Exchange::sse };
			excluded.m_kind = kind;
			snapshot.m_security_infos.push_back(excluded);
		}
		CHQEngine::CMarketOverview result = CHQEngine::BuildMarketOverview(snapshot);
		Check(result.m_complete && 14 == result.m_expected && 13 == result.m_valid && 1 == result.m_halted, "overview coverage, de-duplication and suspension");
		Check(9100 == result.m_turnover_cents && 6 == result.m_rising && 6 == result.m_falling && 1 == result.m_flat, "overview turnover and direction");
		Check(result.m_limits_available && 1 == result.m_limit_up && 1 == result.m_limit_down, "overview uses supplied limits and handles unrestricted stocks");
		for (std::size_t count : result.m_distribution)
		{
			Check(1 == count, "overview distribution boundaries");
		}
		snapshot.m_security_infos[1].m_limit_down = 0;
		result = CHQEngine::BuildMarketOverview(snapshot);
		Check(result.m_complete && !result.m_limits_available, "missing limit prices leave other complete statistics available");
		snapshot.m_quotes[1].m_exchange_time -= 24 * 60 * 60 * 1000;
		result = CHQEngine::BuildMarketOverview(snapshot);
		Check(!result.m_complete && 12 == result.m_valid, "previous trading day quotes do not fill current coverage");
	}

	static void CheckOverviewRestoration(const std::filesystem::path& root)
	{
		constexpr std::int64_t firstDay = 1700000000000;
		constexpr std::int64_t dayLength = 86400000;
		CHQRecorder recorder;
		Check(recorder.Open(root / "data" / "test.sqlite"), "open overview persistence fixture");
		CHQRecorder::CMarketSnapshot snapshot;
		snapshot.m_version = 100;
		snapshot.m_finished_at = firstDay;
		snapshot.m_directory_verified = true;
		market::CSecurityInfo info;
		info.m_security = { "600519", market::Exchange::sse };
		info.m_kind = market::SecurityKind::aShare;
		info.m_limit_down = 9000;
		info.m_limit_up = 11000;
		snapshot.m_security_infos.push_back(info);
		market::CQuote quote;
		quote.m_security = info.m_security;
		quote.m_exchange_time = firstDay;
		quote.m_pre_close = 10000;
		quote.m_last_price = 11000;
		snapshot.m_quotes.push_back(quote);
		Check(recorder.SaveMarketSnapshot(snapshot, false, true, true), "save complete market overview");
		Check(recorder.SaveMarketSnapshot(snapshot), "save display quote fixture");
		snapshot.m_version = 101;
		snapshot.m_finished_at += dayLength;
		snapshot.m_quotes.front().m_exchange_time += dayLength;
		snapshot.m_directory_verified = false;
		Check(recorder.SaveMarketSnapshot(snapshot, false, false, true), "save partial market overview on a new trading day");
		recorder.Close();

		CHQEngine engine;
		Check(engine.Initialize(root, root / "data" / "test.sqlite", true), "initialize engine from stored overview snapshots");
		auto display = engine.QueryDisplayQuote(info.m_security);
		Check(display && display->m_stale && display->m_exchange_time == firstDay && display->m_last_price == 11000,
			"restored quote must retain timestamp and be marked stale");
		Check(!engine.QueryQuote(info.m_security), "restored quote must not populate live subscription cache");
		std::optional<CHQEngine::CMarketOverview> complete = engine.QueryMarketOverview(firstDay + 3600000);
		Check(complete.has_value() && complete->m_complete && complete->m_limits_available && 1 == complete->m_limit_up,
			"after-hours overview restores the same day's complete round and its limits");
		std::optional<CHQEngine::CMarketOverview> partial = engine.QueryMarketOverview(firstDay + dayLength);
		Check(partial.has_value() && !partial->m_complete && 101 == partial->m_version,
			"a current partial round takes priority over a historical complete round");
		std::optional<CHQEngine::CMarketOverview> historical = engine.QueryMarketOverview(firstDay + 2 * dayLength);
		Check(historical.has_value() && historical->m_complete && 100 == historical->m_version,
			"on a new day without a round the overview restores the last complete round");
		engine.Stop();
		Check(recorder.Open(root / "data" / "test.sqlite"), "reopen overview fixture");
		db::_TyDBPtr sqlite = CDBEngine::InstancePtr()->GetDBPtr(db::em_database::sqlite);
		Check(0 == sqlite->ExecUpdate("DELETE FROM sync_state WHERE dataset = 'market_overview_cn_v2_complete' OR dataset = 'market_snapshot_cn_v3_complete'"), "remove complete rounds from fixture");
		recorder.Close();
		CHQEngine partialEngine;
		Check(partialEngine.Initialize(root, root / "data" / "test.sqlite", true), "restore partial-only overview");
		historical = partialEngine.QueryMarketOverview(firstDay + 2 * dayLength);
		Check(historical.has_value() && !historical->m_complete && 101 == historical->m_version,
			"before market opens a stored partial overview is available without a complete round");
		partialEngine.Stop();
	}

public:
	static void Run()
	{
		std::vector<market::CBar> samples;
		for (int minute : { 571, 575, 576, 690, 781, 840, 841 })
		{
			market::CBar& sample = samples.emplace_back();
			sample.m_begin_time = (minute - 480) * 60000LL;
			sample.m_volume = 100;
			sample.m_open_price = sample.m_low_price = minute;
			sample.m_close_price = sample.m_high_price = minute + 1;
		}
		auto grouped = market::AggregateBars(samples, market::Channel::bar_5m);
		Check(6 == grouped.size() && 571 == grouped.front().m_open_price && 576 == grouped.front().m_close_price && 200 == grouped.front().m_volume, "five-minute end stamps and volume");
		grouped = market::AggregateBars(samples, market::Channel::bar_60m);
		Check(4 == grouped.size() && 200 == grouped[2].m_volume, "hourly windows restart after lunch");
		CheckMarketOverview();
		hqtest::CBoundaryState& state = hqtest::State();
		CPythonRuntime runtime;
		CHQService service(&runtime);
		CHQCenter center(&service);
		Check(center.Initialize(), "center initialization");
		std::filesystem::path root = std::filesystem::current_path() / ("routing-runtime-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(root / "data");
		{
			using namespace std::chrono;
			using datetime::Market;
			auto ini = root / "calendar.ini";
			std::ofstream(ini) << "[System]\nholiday_list=20260215-20260223;20261001-20261007;\n"
								  "holiday_list_hk=20260217-20260219;20261001;20261019;\n";
			datetime::TradingCalendar calendar;
			Check(calendar.Load(ini), "read trading calendar");
			Check(calendar.NextTradingDay(sys_days{ 2026y / February / 13 }, Market::Mainland) == sys_days{ 2026y / February / 24 }, "Spring Festival");
			Check(calendar.PreviousTradingDay(sys_days{ 2026y / October / 8 }, Market::Mainland) == sys_days{ 2026y / September / 30 }, "National Day");
			Check(calendar.IsTradingDay(sys_days{ 2026y / October / 2 }, Market::HongKong) &&
					  !calendar.IsTradingDay(sys_days{ 2026y / October / 19 }, Market::HongKong),
				"independent HK calendar");
			Check(!calendar.IsTradingDay(sys_days{ 2026y / October / 10 }, Market::Mainland), "weekend remains closed");
			Check(!calendar.NextTradingDay(sys_days{ 2026y / December / 31 }, Market::HongKong), "unknown year");
			std::ofstream(ini) << "[System]\nholiday_list=20260230;\nholiday_list_hk=20260101;\n";
			Check(!calendar.Load(ini), "reject invalid dates");
		}
		db::CConnectParam params("", 0, "", "", (root / "data" / "hqmarket.db").string(), "");
		Check(0 == CDBEngine::InstancePtr()->Initialize(db::em_database::sqlite, params), "open SQLite fixture");
		{
			db::_TyDBPtr sqlite = CDBEngine::InstancePtr()->GetDBPtr(db::em_database::sqlite);
			CHQRecorder recorder;
			Check(recorder.Open(root / "data" / "hqmarket.db"), "create bars table");
			market::CBar bar;
			bar.m_security = { "600519", market::Exchange::sse };
			bar.m_channel = market::Channel::bar_1m;
			bar.m_begin_time = 1000;
			bar.m_end_time = 61000;
			bar.m_completed = true;
			bar.m_data_version = std::numeric_limits<std::uint64_t>::max();
			bar.m_basis_version = "basis'1";
			bar.m_turnover = 92500;
			Check(recorder.UpsertBars({ bar }), "persist bar metadata");
			CHQRecorder::CMarketSnapshot snapshot;
			snapshot.m_version = 42;
			snapshot.m_expected = 1;
			snapshot.m_finished_at = 2000;
			snapshot.m_directory_verified = true;
			market::CQuote quote;
			quote.m_security = bar.m_security;
			quote.m_source = "source'1";
			quote.m_last_price = 20000;
			quote.m_pre_close = 18000;
			snapshot.m_quotes.push_back(quote);
			market::CSecurityInfo stock;
			stock.m_security = quote.m_security;
			stock.m_name = "*ST 测试";
			snapshot.m_security_infos.push_back(stock);
			Check(recorder.SaveMarketSnapshot(snapshot), "persist market snapshot");
			Check(recorder.SaveMarketSnapshot(snapshot, false, true), "persist complete mainland market snapshot");
			snapshot.m_security_infos.clear();
			snapshot.m_version = 43;
			snapshot.m_quotes.front().m_security = { "00700", market::Exchange::hkex };
			market::CSecurityInfo info;
			info.m_security = snapshot.m_quotes.front().m_security;
			info.m_kind = market::SecurityKind::hkStock;
			info.m_status = "halted";
			snapshot.m_security_infos.push_back(info);
			Check(recorder.SaveMarketSnapshot(snapshot, true), "persist Hong Kong snapshot independently");
			recorder.Close();
			Check(recorder.Open(root / "data" / "hqmarket.db"), "reopen bars table");
			std::optional<CHQRecorder::CMarketSnapshot> restored = recorder.LoadMarketSnapshot();
			std::optional<CHQRecorder::CMarketSnapshot> complete = recorder.LoadMarketSnapshot(false, true);
			Check(restored && restored->m_security_infos.size() == 1 && restored->m_security_infos.front().m_name == stock.m_name,
				"stock name for ST screening survives restart");
			Check(complete.has_value() && 42 == complete->m_version && complete->m_directory_verified,
				"complete market snapshot survives restart independently of latest snapshots");
			Check(restored.has_value() && 1 == restored->m_quotes.size() && 18000 == restored->m_quotes.front().m_pre_close,
				"snapshot restores the reference previous close used by rankings");
			std::optional<CHQRecorder::CMarketSnapshot> restoredHongKong = recorder.LoadMarketSnapshot(true);
			Check(restoredHongKong.has_value() && 1 == restoredHongKong->m_security_infos.size() && market::SecurityKind::hkStock == restoredHongKong->m_security_infos.front().m_kind && "halted" == restoredHongKong->m_security_infos.front().m_status, "snapshot restores stock classification and halt status");
			Check(restoredHongKong.has_value() && 43 == restoredHongKong->m_version && 1 == restoredHongKong->m_quotes.size() && market::Exchange::hkex == restoredHongKong->m_quotes.front().m_security.m_market,
				"Hong Kong snapshot restores separately from the mainland snapshot");
			Check(restored.has_value() && restored->m_directory_verified && 42 == restored->m_version && 1 == restored->m_quotes.size() && quote.m_source == restored->m_quotes.front().m_source && quote.m_last_price == restored->m_quotes.front().m_last_price,
				"market snapshot survives SQLite round trip");
			std::vector<market::CBar> bars = recorder.QueryBars(bar.m_security, bar.m_channel, 1000, 1000);
			Check(1 == bars.size() && bars.front().m_completed && bars.front().m_end_time == bar.m_end_time &&
					  bars.front().m_data_version == bar.m_data_version && bars.front().m_basis_version == bar.m_basis_version,
				"metadata survives SQLite round trip");
			bar.m_hasTurnover = false;
			bar.m_turnover = 0;
			Check(recorder.UpsertBars({ bar }), "refresh bar without turnover");
			bars = recorder.QueryBars(bar.m_security, bar.m_channel, 1000, 1000);
			Check(1 == bars.size() && 92500 == bars.front().m_turnover, "missing turnover preserves stored amount");
			bar.m_hasTurnover = true;
			Check(recorder.UpsertBars({ bar }), "refresh bar with known zero turnover");
			bars = recorder.QueryBars(bar.m_security, bar.m_channel, 1000, 1000);
			Check(1 == bars.size() && 0 == bars.front().m_turnover, "known zero turnover replaces stored amount");
			auto refresh = bar;
			refresh.m_close_price = 45678;
			refresh.m_completed = false;
			Check(recorder.UpsertBars({ refresh }), "ignore incomplete refresh");
			refresh.m_completed = true;
			refresh.m_end_time = 0;
			Check(recorder.UpsertBars({ refresh }), "ignore missing close time");
			refresh.m_end_time = bar.m_end_time;
			--refresh.m_data_version;
			Check(recorder.UpsertBars({ refresh }), "ignore stale unsigned revision");
			bars = recorder.QueryBars(bar.m_security, bar.m_channel, 1000, 1000);
			Check(1 == bars.size() && bars.front().m_close_price == bar.m_close_price &&
					  bars.front().m_completed && bars.front().m_data_version == bar.m_data_version,
				"preserve completed bar");
			refresh.m_begin_time = 2000;
			refresh.m_data_version = 9;
			Check(recorder.UpsertBars({ refresh }), "store revision nine");
			refresh.m_data_version = 10;
			Check(recorder.UpsertBars({ refresh }), "apply higher revision");
			bars = recorder.QueryBars(bar.m_security, bar.m_channel, 2000, 2000);
			Check(1 == bars.size() && 10 == bars.front().m_data_version, "compare decimal revisions numerically");
			constexpr std::int64_t Day = 86400000;
			std::int64_t sessionStart = 100 * Day;
			std::vector<market::CBar> history;
			bar.m_channel = market::Channel::bar_1d;
			bar.m_price_scale = 4;
			bar.m_source = "akshare";
			for (int day = 1; 5 >= day; ++day)
			{
				bar.m_begin_time = sessionStart - day * Day;
				bar.m_end_time = bar.m_begin_time + Day / 2;
				bar.m_high_price = 10000 + day * 1000;
				bar.m_volume = day * 100;
				history.push_back(bar);
			}
			bar.m_begin_time = sessionStart;
			bar.m_end_time = sessionStart + Day / 2;
			bar.m_high_price = 99999;
			history.push_back(bar);
			Check(recorder.UpsertBars(history), "persist stock screening fixture");
			CHQRecorder::_TyScreenHistory stats = recorder.QueryScreenHistory(3, sessionStart);
			Check(stats.contains("600519.SSE") && 1300000 == stats.at("600519.SSE").m_high,
				"breakout uses most recent completed days and excludes current session");
			Check(300.0 == stats.at("600519.SSE").m_average_volume, "volume baseline uses five prior sessions");
			Check(0 == sqlite->ExecUpdate("INSERT INTO hq_screen_window VALUES(19700411,3,'000001',2,12345678,2501)"),
				"publish daily screening fixture");
			auto screen = recorder.QueryScreenHistory(3, sessionStart);
			Check(screen.contains("000001.SZSE") && screen.at("000001.SZSE").m_high == 12345678 &&
					  screen.at("000001.SZSE").m_average_volume == 500.2,
				"screen uses same-session historical high and volume");
			Check(!recorder.QueryScreenHistory(4, sessionStart).contains("000001.SZSE") &&
					  !recorder.QueryScreenHistory(3, sessionStart + Day).contains("000001.SZSE"),
				"other lookbacks and sessions cannot reuse a screen window");
		}
		{
			CHQRecorder seed;
			Check(seed.Open(root / "data" / "test.sqlite"), "open history refresh fixture");
			market::CBar daily;
			daily.m_security = { "600036", market::Exchange::sse };
			daily.m_channel = market::Channel::bar_1d;
			daily.m_begin_time = 1700000000000;
			daily.m_end_time = daily.m_begin_time + 86400000;
			daily.m_completed = true;
			daily.m_data_version = 1;
			daily.m_close_price = 45678;
			Check(seed.UpsertBars({ daily }), "seed confirmed daily bar");
		}
		Check(service.Initialize(root, root / "data" / "test.sqlite", false), "service initialization with offline sources and SQLite");
		{
			auto calls = state.m_historyCalls;
			auto result = service.m_engine.QueryBars({ "600036", market::Exchange::sse }, market::Channel::bar_1d,
				1700000000000, 1700000000000, nullptr);
			Check(state.m_historyCalls == calls + 1 && 1 == result.size() && result.front().m_completed &&
					  45678 == result.front().m_close_price,
				"live refresh cannot mask confirmed daily bar");
		}
		{
			std::filesystem::create_directories(root / "ini");
			std::ofstream(root / "ini/system.ini") << "[System]\nholiday_list=20260101;\nholiday_list_hk=20260101;\n";
			auto read = [&]()
			{
				return service.m_engine.QueryBars({ "600999", market::Exchange::sse }, market::Channel::bar_1d,
					1767916800000, 1768176000000, nullptr);
			};
			market::CBar sample{};
			market::CQuote quote{};
			sample.m_begin_time = 1767916800000;
			sample.m_source = quote.m_source = "tencent";
			sample.m_price_scale = quote.m_price_scale = 4;
			sample.m_open_price = sample.m_high_price = sample.m_low_price = sample.m_close_price = 100;
			quote.m_open_price = quote.m_high_price = quote.m_low_price = quote.m_last_price = 100;
			quote.m_volume = sample.m_volume = 50;
			const auto now = 1767942600000LL;
			quote.m_receive_time = quote.m_exchange_time = now - 1;
			Check(market::MatchesClosingSnapshot(sample, quote, now), "post-close snapshot");
			quote.m_exchange_time = 1767941999999;
			Check(!market::MatchesClosingSnapshot(sample, quote, now), "intraday snapshot");
			quote.m_exchange_time = now;
			quote.m_receive_time = now;
			++quote.m_volume;
			Check(!market::MatchesClosingSnapshot(sample, quote, now), "volume mismatch");
			auto first = read();
			Check(first.size() == 2 && !first[0].m_completed, "no confirmation from single response");
			std::ofstream(root / "ini/system.ini") << "[System]\nholiday_list=20260112;\nholiday_list_hk=20260101;\n";
			auto holiday = read();
			Check(holiday.size() == 2 && !holiday[0].m_completed, "holiday cannot confirm a previous close");
			std::ofstream(root / "ini/system.ini") << "[System]\nholiday_list=20260101;\nholiday_list_hk=20260101;\n";
			auto second = read();
			Check(second.size() == 2 && second[0].m_completed && second[0].m_end_time == 1767942000000 &&
					  second[0].m_data_version == 1 && !second[0].m_basis_version.empty() && !second[1].m_completed,
				"Friday close confirmed by matching refresh and Monday trade only");
			sample.m_security = { "600999", market::Exchange::sse };
			sample.m_channel = market::Channel::bar_1m;
			sample.m_source = "separate-auction";
			sample.m_begin_time += 5400000;
			{
				CHQRecorder seed;
				Check(seed.Open(root / "data" / "test.sqlite") && seed.UpsertBars({ sample }), "seed separate auction");
			}
			auto minutes = [&]()
			{
				return service.m_engine.QueryBars(sample.m_security, sample.m_channel, sample.m_begin_time, sample.m_begin_time + 60000, nullptr);
			};
			auto pending = minutes();
			Check((1 == pending.size()) && !pending.front().m_completed && ("tencent" == pending.front().m_source), "do not combine auctions across sources");
			auto confirmed = minutes();
			Check((1 == confirmed.size()) && confirmed.front().m_completed && (sample.m_begin_time == confirmed.front().IntervalBegin()) &&
					  (sample.m_begin_time + 60000 == confirmed.front().m_end_time),
				"second identical minute confirms the interval");
			Check(1 == minutes().size(), "replacement survives cache read");
		}
		market::CChannelInfo quoteSubscription{ { "600519", market::Exchange::sse }, market::Channel::quote };

		center.OnRequest(Request(1, _TyRequest::MARKET_SUBSCRIBE, 10));
		Check(1 == state.m_sent.size() && state.m_sent.back().second.GetErrorInfo().has_value() && 0 == state.m_subscribe_calls, "unauthenticated requests never reach subscription service");
		center.m_client_tokens.emplace("valid", std::chrono::steady_clock::now() + std::chrono::hours(1));
		for (net::_TyConnectionId id : { 1, 2 })
		{
			CRequest auth = Request(id, _TyRequest::AUTH_LOGIN, 20 + id);
			auth.SetExtraData("token", "valid");
			center.OnRequest(auth);
			Check(!state.m_sent.back().second.GetErrorInfo().has_value(), "token authentication preserved");
		}
		CRequest heartbeat = Request(1, _TyRequest::HEARTBEAT, 25);
		heartbeat.SetExtraData("client_time_ms", "123456");
		center.OnRequest(heartbeat);
		Check(25 == state.m_sent.back().second.GetId() && "123456" == state.m_sent.back().second.GetExtraData("client_time_ms"), "heartbeat correlation preserved");
		state.m_sent.clear();
		center.OnRequest(Request(1, _TyRequest::MARKET_SUBSCRIBE, 30));
		center.OnRequest(Request(2, _TyRequest::MARKET_SUBSCRIBE, 31));
		Check(2 == state.m_sent.size() && state.m_sent.front().second.GetData().has_subscription_ack() && 30 == state.m_sent.front().second.GetId(), "subscription ACKs preserve original ids");
		Check(1 == state.m_subscribe_calls && 2 == service.m_subscriptions.GetSubscriptionCount(quoteSubscription), "clients share one upstream subscription");
		state.m_sent.clear();
		market::CQuote quote;
		quote.m_security = quoteSubscription.m_security;
		quote.m_last_price = 123450;
		state.m_quote_handler(std::move(quote));
		Check(2 == state.m_sent.size() && state.m_sent.front().first != state.m_sent.back().first && 0 == state.m_sent.front().second.GetId() && state.m_sent.front().second.GetData().has_quote(), "source quote travels through engine, center and service to both subscribers");
		Check("1" == state.m_sent.front().second.GetExtraData("sequence"), "quote sequence preserved");
		state.m_sent.clear();
		center.OnRequest(Request(1, _TyRequest::MARKET_QUOTE_QUERY, 40));
		Check(1 == state.m_sent.size() && 40 == state.m_sent.back().second.GetId() && state.m_sent.back().second.GetData().query_response().found(), "query response uses cache and original request id");
		state.m_sent.clear();
		CRequest intraday = Request(1, _TyRequest::MARKET_BARS_QUERY, 140);
		intraday.SetExtraData("security", "00002.HKEX");
		intraday.SetExtraData("channel", "intraday");
		intraday.SetExtraData("trading_days", "6");
		intraday.SetExtraData("begin_time_ms", "1797292800000");
		intraday.SetExtraData("end_time_ms", "1797321600000");
		center.OnRequest(intraday);
		Check(1 == state.m_sent.size() && 140 == state.m_sent.front().second.GetId(), "HK intraday reply id");
		hqmarket::market::v1::QueryResponse decoded;
		Check(decoded.ParseFromString(state.m_sent.front().second.GetData().query_response().SerializeAsString()), "HK intraday wire roundtrip");
		Check(7 == decoded.channel() && 1 == decoded.bars_size() && 776500 == decoded.bars(0).close_price() && 0 == decoded.bars(0).open_price() && 42 == decoded.bars(0).volume(), "HK intraday price only");
		state.m_sent.clear();
		CRequest overviewRequest = Request(1, _TyRequest::MARKET_QUOTE_QUERY, 141);
		overviewRequest.SetExtraData("view", "market_overview");
		center.OnRequest(overviewRequest);
		std::unique_ptr<net::CHttpResponseData> overviewResponse = Http(std::bind_front(&CHQCenter::OnMarketOverviewRequest, &center));
		Check(1 == state.m_sent.size() && 141 == state.m_sent.back().second.GetId() && 200 == overviewResponse->m_status && R"({"status":"preparing"})" == overviewResponse->m_body && overviewResponse->m_body == state.m_sent.back().second.GetExtraData("market_overview"), "HTTP and TCP overview responses match");
		state.m_sent.clear();
		request::RequestData snapshotQuery;
		snapshotQuery.set_type(request::MARKET_QUOTE_QUERY);
		snapshotQuery.set_id(140);
		snapshotQuery.mutable_market_snapshot_query()->set_scope("hk");
		CRequest snapshotRequest;
		Check(snapshotRequest.Deserialize(snapshotQuery.SerializeAsString()), "decode typed market snapshot request");
		snapshotRequest.SetConnectionId(1);
		center.OnRequest(snapshotRequest);
		Check(1 == state.m_sent.size() && 140 == state.m_sent.back().second.GetId() && "preparing" == state.m_sent.back().second.GetData().market_snapshot_page().status(),
			"typed market snapshot request routes through the center and returns a typed page");
		state.m_sent.clear();
		center.OnRequest(Request(1, _TyRequest::MARKET_SUBSCRIBE, 41));
		Check(2 == state.m_sent.size() && state.m_sent.front().second.GetData().has_subscription_ack() && state.m_sent.back().second.GetData().has_quote() && 1 == state.m_subscribe_calls, "cached snapshot follows ACK without duplicate upstream subscribe");
		Check("1" == state.m_sent.back().second.GetExtraData("sequence"), "cached snapshot preserves the source sequence");
		state.m_sent.clear();
		CRequest oversized = Request(2, _TyRequest::MARKET_QUOTE_QUERY, 99);
		oversized.SetExtraData("oversized_fixture", std::string(8 * 1024 * 1024, 'x'));
		Check(center.SendRequest(2, oversized), "oversized response sends an error frame");
		Check(1 == state.m_sent.size() && 99 == state.m_sent.back().second.GetId() &&
				  state.m_sent.back().second.GetErrorInfo().has_value() && center.IsAuthenticated(2) &&
				  !state.m_closed.contains(2),
			"oversized response preserves the authenticated connection");
		center.OnRequest(Request(1, _TyRequest::MARKET_UNSUBSCRIBE, 42));
		Check(0 == state.m_unsubscribe_calls, "first client unsubscribe retains other client demand");
		state.m_sent.clear();
		quote.m_security = quoteSubscription.m_security;
		state.m_quote_handler(std::move(quote));
		Check(1 == state.m_sent.size() && 2 == state.m_sent.front().first, "unsubscribed client receives no quote");
		net::CNetEvent disconnected(net::em_event::disconnected, 2);
		center.OnClientNetEvent(disconnected);
		Check(1 == state.m_unsubscribe_calls && state.m_subscriptions.empty() && 0 == service.m_subscriptions.GetSubscriptionCount(quoteSubscription), "last client disconnect releases source subscription");

		{
			std::lock_guard<std::recursive_mutex> lock(service.m_subscriptions_mutex);
			CRequest subscribe = Request(1, _TyRequest::MARKET_SUBSCRIBE, 45);
			subscribe.SetExtraData("channel", "bar_1m");
			center.OnRequest(subscribe);
			Check(state.m_sent.back().second.GetData().has_subscription_ack() && 1 == service.m_bar_feeds.size(), "minute subscription accepted");
			std::uint64_t generation = service.m_bar_feeds.at(0).m_generation;
			market::CBar bar;
			bar.m_security = quoteSubscription.m_security;
			bar.m_channel = market::Channel::bar_1m;
			bar.m_begin_time = 60000;
			state.m_sent.clear();
			service.PublishBar(bar, generation);
			service.PublishBar(bar, generation);
			Check(1 == state.m_sent.size() && state.m_sent.back().second.GetData().has_bar() && !state.m_sent.back().second.GetData().bar().completed(), "deduplicate provisional bars");
			bar.m_completed = true;
			service.PublishBar(bar, generation);
			Check(1 == state.m_sent.size(), "reject incomplete close metadata");
			bar.m_end_time = 120000;
			bar.m_data_version = 1;
			bar.m_basis_version = "unit";
			service.PublishBar(bar, generation);
			service.PublishBar(bar, generation);
			Check(2 == state.m_sent.size() && state.m_sent.back().second.GetData().bar().completed(), "publish final version once");
			CRequest unsubscribe = Request(1, _TyRequest::MARKET_UNSUBSCRIBE, 46);
			unsubscribe.SetExtraData("channel", "bar_1m");
			center.OnRequest(unsubscribe);
			Check(service.m_bar_feeds.empty(), "unsubscribe stops polling");
			center.OnRequest(subscribe);
			state.m_sent.clear();
			service.PublishBar(bar, generation);
			Check(state.m_sent.empty(), "ignore stale response after resubscription");
			center.OnRequest(unsubscribe);
		}

		CRequest depthRequest = Request(1, _TyRequest::MARKET_SUBSCRIBE, 50);
		depthRequest.SetExtraData("channel", "depth");
		center.OnRequest(depthRequest);
		state.m_sent.clear();
		market::CDepth depth;
		depth.m_security = quoteSubscription.m_security;
		depth.m_bids.push_back({ 100, 10, 4 });
		state.m_depth_handler(std::move(depth));
		Check(1 == state.m_sent.size() && state.m_sent.front().second.GetData().has_depth() && "1" == state.m_sent.front().second.GetExtraData("sequence"), "depth callback is routed through center with sequence");
		state.m_failed_connection = 1;
		depth.m_security = quoteSubscription.m_security;
		state.m_depth_handler(std::move(depth));
		Check(!center.IsAuthenticated(1) && state.m_closed.contains(1) && state.m_subscriptions.empty(), "failed network send clears authentication and subscriptions");
		state.m_failed_connection = -1;

		center.m_client_tokens.emplace("expired", std::chrono::steady_clock::now() - std::chrono::seconds(1));
		CRequest auth = Request(3, _TyRequest::AUTH_LOGIN, 60);
		auth.SetExtraData("token", "expired");
		center.OnRequest(auth);
		Check(state.m_sent.back().second.GetErrorInfo().has_value() && !center.IsAuthenticated(3), "expired token rejected");
		std::unique_ptr<net::CHttpResponseData> response = Http(std::bind_front(&CHQCenter::OnQuoteRequest, &center));
		Check(400 == response->m_status, "HTTP instrument validation preserved");
		response = Http(std::bind_front(&CHQCenter::OnMarketSnapshotRequest, &center));
		Check(200 == response->m_status && std::string::npos != response->m_body.find("preparing"), "market snapshot reports preparing before publication");
		state.m_query["offset"] = "1";
		response = Http(std::bind_front(&CHQCenter::OnMarketSnapshotRequest, &center));
		Check(400 == response->m_status, "market snapshot continuation requires a version");
		state.m_query.erase("offset");
		state.m_query.emplace("instrument", "600519.SSE");
		response = Http(std::bind_front(&CHQCenter::OnQuoteRequest, &center));
		Check(200 == response->m_status && std::string::npos != response->m_body.find("600519.SSE"), "HTTP quote routes to service cache");
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(200 == response->m_status && std::string::npos != response->m_body.find("123450"), "HTTP bars route through history and SQLite recorder");
		std::size_t historyCalls = state.m_historyCalls;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(200 == response->m_status && historyCalls == state.m_historyCalls, "HTTP default end time reuses fresh history");
		state.m_query["channel"] = "bar_1m";
		state.m_query["begin_time_ms"] = "1700000000000";
		state.m_query["end_time_ms"] = "1700000000000";
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(200 == response->m_status && std::string::npos != response->m_body.find("123450"), "HTTP minute bars accept an explicit time range");
		Check("unverified" == response->m_headers.at("X-HQMarket-History-Coverage") &&
				  "1700000000000" == response->m_headers.at("X-HQMarket-First-Bar-Time-Ms") &&
				  "1700000000000" == response->m_headers.at("X-HQMarket-Last-Bar-Time-Ms"),
			"HTTP minute bars expose returned bounds");
		state.m_query["channel"] = "intraday";
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(200 == response->m_status && std::string::npos != response->m_body.find("\"price\":123450") && std::string::npos == response->m_body.find("\"open\""), "intraday points do not expose OHLC");
		state.m_query["channel"] = "bar_1m";
		state.m_query["end_time_ms"] = "1700000000001";
		state.m_query["begin_time_ms"] = "1700000000001";
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(200 == response->m_status && "[]" == response->m_body, "HTTP empty range succeeds");
		state.m_query["end_time_ms"] = "invalid";
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(400 == response->m_status, "HTTP rejects invalid time");
		state.m_query["end_time_ms"] = "1700000000001";
		state.m_query["instrument"] = "600000.SSE";
		response = Http(std::bind_front(&CHQCenter::OnBarsRequest, &center));
		Check(503 == response->m_status, "HTTP reports an unavailable upstream");
		response = Http(std::bind_front(&CHQCenter::OnSecurityInfosRequest, &center));
		rapidjson::Document securityInfos;
		securityInfos.Parse(response->m_body.c_str());
		Check(securityInfos.IsArray() && securityInfos.Empty(), "unpublished directory stays empty");
		response = Http(std::bind_front(&CHQCenter::OnHealthRequest, &center));
		Check(std::string::npos != response->m_body.find("\"status\":\"ok\""), "HTTP health reflects provider state");
		response = Http(std::bind_front(&CHQCenter::OnMetricsRequest, &center));
		Check(std::string::npos != response->m_body.find("hqmarket_clients 123"), "network metric supplied by center");
		Check(std::string::npos != response->m_body.find("hqmarket_snapshot_available{market=\"CN\"}") && std::string::npos != response->m_body.find("hqmarket_snapshot_available{market=\"HK\"}"),
			"snapshot availability metrics distinguish mainland and Hong Kong markets");

		service.Stop();
		center.Stop();
		Check(nullptr == state.m_quote_handler && nullptr == state.m_depth_handler && center.m_auth_clients.empty(), "stop drains source routes before detaching center");
		CheckOverviewRestoration(root);
		const char* mysqlDatabase = std::getenv("HQMARKET_TEST_MYSQL_DATABASE");
		if (nullptr != mysqlDatabase)
		{
			db::CConnectParam config("localhost", 0, "root", "", mysqlDatabase, "utf8mb4");
			Check(0 == CDBEngine::InstanceRef().Initialize(db::em_database::mysql, config), "connect isolated MySQL fixture");
			CHQEngine engine;
			Check(engine.Initialize(root, root / "data" / "test.sqlite", false), "load MySQL security publications");
			std::vector<market::CSecurityInfo> securities = engine.QuerySecurityInfos();
			Check(2 == securities.size() && "000001" == securities.front().m_security.m_code, "load published security names and codes");
			std::vector<market::CSector> sectors = engine.QuerySectors(market::SectorType::industry);
			Check(1 == sectors.size() && "801010" == sectors.front().m_code, "load published Shenwan industry");
			market::CSectorConstituents members = engine.QuerySectorConstituents(market::SectorType::industry, "801010");
			Check(1 == members.m_securities.size() && "000001" == members.m_securities.front().m_security.m_code, "load published industry membership");
			using _TyWriteResult = CHQEngine::SecurityWriteResult;
			const std::string& originalName = securities.front().m_name;
			CHQEngine::CSecurityChange rename;
			rename.m_key = { { "code", "000001" }, { "market", std::to_string(static_cast<int>(securities.front().m_security.m_market)) } };
			rename.m_expected = { { "name", originalName } };
			rename.m_values = { { "name", originalName + "-sync-test" } };
			Check(_TyWriteResult::conflict == engine.ApplySecurityChanges({ rename, rename }), "roll back entire batch on a stale field");
			Check(engine.QuerySecurityInfos().front().m_name == originalName, "failed batch leaves directory unchanged");
			Check(_TyWriteResult::applied == engine.ApplySecurityChanges({ rename }), "apply incremental SQL update after rollback");
			Check(engine.QuerySecurityInfos().front().m_name == rename.m_values.at("name").value(), "committed write updates the active directory");
			std::swap(rename.m_expected, rename.m_values);
			Check(_TyWriteResult::applied == engine.ApplySecurityChanges({ rename }), "restore isolated fixture");
			rename.m_expected = rename.m_values;
			Check(_TyWriteResult::unchanged == engine.ApplySecurityChanges({ rename }), "identical values require no update");
			Check(0 == CDBEngine::InstanceRef().Close(db::em_database::mysql) && 2 == engine.QuerySecurityInfos().size(),
				"retain published instruments after MySQL disconnect");
			engine.Stop();
		}
		CDBEngine::InstanceRef().Close();
	}
};

int main()
{
	try
	{
		CHQRoutingTests::Run();
		std::cout << "HQMarket center/service routing tests passed\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
