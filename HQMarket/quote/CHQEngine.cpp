#include "CHQEngine.h"
#include "../database/IDataBase.h"
#include "../common/utility.h"
#include "../log/CLogger.h"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cmath>
#include <limits>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>
#include <unordered_set>

namespace
{
	bool VerifyReferenceDirectory(const std::filesystem::path& path, std::int64_t finished, bool hongKong, CHQRecorder::CMarketSnapshot& snapshot)
	{
		std::chrono::sys_days day{ std::chrono::days{ market::MarketDateIndex(finished) } };
		std::chrono::year_month_day date{ day };
		int expectedDate = static_cast<int>(date.year()) * 10000 + static_cast<int>(static_cast<unsigned>(date.month())) * 100 + static_cast<int>(static_cast<unsigned>(date.day()));
		std::ifstream input(path);
		int referenceDate = 0;
		if (!(input >> referenceDate) || expectedDate != referenceDate)
		{
			return false;
		}
		std::unordered_map<std::string, market::InstrumentKind> reference;
		std::set<std::string> halted;
		std::unordered_map<std::string, std::int64_t> referencePrices;
		std::unordered_map<std::string, std::pair<std::int64_t, std::int64_t>> referenceLimits;
		std::string line;
		std::getline(input, line);
		if (std::string::npos != line.find_first_not_of(" \t\r"))
		{
			return false;
		}
		while (std::getline(input, line))
		{
			std::istringstream row(line);
			std::string security;
			std::string kind;
			std::string extra;
			if (!(row >> security))
			{
				continue;
			}
			market::InstrumentKind classification = market::InstrumentKind::unknown;
			if (hongKong)
			{
				if (!(row >> kind) || ("stock" != kind && "other" != kind))
				{
					return false;
				}
				classification = "stock" == kind ? market::InstrumentKind::hkStock : market::InstrumentKind::hkOther;
			}
			while (row >> extra)
			{
				if ("halted" == extra && halted.emplace(security).second)
				{
					continue;
				}
				std::string_view attribute(extra);
				if (!hongKong && "no_price_limit" == attribute && referenceLimits.emplace(security, std::pair{ 0, 0 }).second)
				{
					continue;
				}
				if (!hongKong && attribute.starts_with("limits="))
				{
					attribute.remove_prefix(std::string_view("limits=").size());
					std::size_t separator = attribute.find(',');
					if (std::string_view::npos == separator)
					{
						return false;
					}
					std::int64_t lower = 0;
					std::int64_t upper = 0;
					const char* middle = attribute.data() + separator;
					const char* end = attribute.data() + attribute.size();
					std::from_chars_result down = std::from_chars(attribute.data(), middle, lower);
					std::from_chars_result up = std::from_chars(middle + 1, end, upper);
					if (std::errc{} != down.ec || middle != down.ptr || std::errc{} != up.ec || end != up.ptr ||
						0 >= lower || lower > upper || !referenceLimits.emplace(security, std::pair{ lower, upper }).second)
					{
						return false;
					}
					continue;
				}
				if (!attribute.starts_with("pre_close="))
				{
					return false;
				}
				attribute.remove_prefix(std::string_view("pre_close=").size());
				std::int64_t price = 0;
				if ("unknown" != attribute)
				{
					const char* end = attribute.data() + attribute.size();
					std::from_chars_result parsed = std::from_chars(attribute.data(), end, price);
					if (std::errc{} != parsed.ec || end != parsed.ptr || 0 >= price)
					{
						return false;
					}
				}
				if (!referencePrices.emplace(security, price).second)
				{
					return false;
				}
			}
			if (!reference.emplace(security, classification).second)
			{
				return false;
			}
		}
		std::set<std::string> actual;
		for (const auto& instrument : snapshot.m_instruments)
		{
			actual.emplace(instrument.m_security.String());
		}
		if (!input.eof() || reference.empty())
		{
			return false;
		}
		bool verified = reference.size() == actual.size() && std::ranges::all_of(actual, [&reference](const std::string& security)
		{
			return reference.contains(security);
		});
		if (!verified && !hongKong)
		{
			return false;
		}
		for (auto& instrument : snapshot.m_instruments)
		{
			std::string security = instrument.m_security.String();
			if (hongKong)
			{
				const auto mIter = reference.find(security);
				if (reference.end() == mIter)
				{
					continue;
				}
				instrument.m_kind = mIter->second;
			}
			if (hongKong)
			{
				instrument.m_status = halted.contains(security) ? "halted" : "normal";
			}
			const auto mIter = referenceLimits.find(security);
			if (hongKong && referenceLimits.end() != mIter)
			{
				instrument.m_limit_down = mIter->second.first;
				instrument.m_limit_up = mIter->second.second;
				instrument.m_no_price_limit = 0 == instrument.m_limit_up;
			}
		}
		for (auto& quote : snapshot.m_quotes)
		{
			const auto mIter = referencePrices.find(quote.m_security.String());
			if (hongKong && referencePrices.end() != mIter)
			{
				quote.m_pre_close = 4 == quote.m_price_scale ? mIter->second : 0;
			}
		}
		return verified;
	}
} // namespace

CHQEngine::CMarketOverview CHQEngine::BuildMarketOverview(const _TyMarketSnapshot& snapshot)
{
	CMarketOverview result;
	result.m_version = snapshot.m_version;
	result.m_snapshot_time = snapshot.m_finished_at;
	std::unordered_map<market::CSecurity, const market::CInstrument*, market::CSecurityHash> stocks;
	for (const auto& instrument : snapshot.m_instruments)
	{
		market::Exchange exchange = instrument.m_security.m_market;
		if (market::InstrumentKind::aShare == instrument.m_kind && (market::Exchange::sse == exchange || market::Exchange::szse == exchange))
		{
			stocks.try_emplace(instrument.m_security, &instrument);
		}
	}
	result.m_expected = stocks.size();
	for (const auto& [security, instrument] : stocks)
	{
		if ("halted" == instrument->m_status)
		{
			++result.m_halted;
		}
	}
	std::int64_t day = market::MarketDateIndex(snapshot.m_finished_at);
	for (const auto& quote : snapshot.m_quotes)
	{
		const auto mIter = stocks.find(quote.m_security);
		std::int64_t quoteTime = 0 < quote.m_exchange_time ? quote.m_exchange_time : quote.m_receive_time;
		if (stocks.end() == mIter || "halted" == mIter->second->m_status || quote.m_stale ||
			0 >= quote.m_last_price || 0 >= quote.m_pre_close || 0 >= quoteTime || day != market::MarketDateIndex(quoteTime))
		{
			continue;
		}
		const market::CInstrument& instrument = *mIter->second;
		++result.m_valid;
		result.m_turnover_cents += std::clamp(quote.m_turnover, std::int64_t{ 0 }, (std::numeric_limits<std::int64_t>::max)() - result.m_turnover_cents);
		result.m_rising += quote.m_last_price > quote.m_pre_close;
		result.m_falling += quote.m_last_price < quote.m_pre_close;
		result.m_flat += quote.m_last_price == quote.m_pre_close;
		double percent = 100.0 * static_cast<double>(quote.m_last_price - quote.m_pre_close) / static_cast<double>(quote.m_pre_close);
		std::size_t bucket = static_cast<std::size_t>(std::clamp(std::floor(percent) + 6.0, 0.0, 12.0));
		++result.m_distribution[bucket];
		if (!instrument.m_no_price_limit)
		{
			if (4 != quote.m_price_scale || 0 >= instrument.m_limit_down || instrument.m_limit_down > instrument.m_limit_up)
			{
				result.m_limits_available = false;
			}
			else
			{
				result.m_limit_up += quote.m_last_price == instrument.m_limit_up;
				result.m_limit_down += quote.m_last_price == instrument.m_limit_down;
			}
		}
		stocks.erase(mIter);
	}
	bool covered = result.m_valid + result.m_halted == result.m_expected;
	result.m_complete = 0 < result.m_expected && snapshot.m_directory_verified && covered;
	result.m_limits_available = result.m_limits_available && covered && snapshot.m_directory_verified;
	return result;
}

std::optional<CHQEngine::CMarketOverview> CHQEngine::QueryMarketOverview(std::int64_t now) const
{
	std::shared_lock<std::shared_mutex> lock(m_snapshot_mutex);
	std::int64_t day = market::MarketDateIndex(now);
	if (m_complete_market_overview.has_value() && day == market::MarketDateIndex(m_complete_market_overview->m_snapshot_time))
	{
		return m_complete_market_overview;
	}
	if (m_market_overview.has_value() && day == market::MarketDateIndex(m_market_overview->m_snapshot_time))
	{
		return m_market_overview;
	}
	return m_complete_market_overview.has_value() ? m_complete_market_overview : m_market_overview;
}

CHQEngine::~CHQEngine()
{
	Stop();
}

std::string CHQEngine::MarketMetrics() const
{
	std::ostringstream out;
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		out << "hqmarket_security_directory_ready " << (nullptr != m_security_directory) << '\n';
		if (nullptr != m_security_directory)
		{
			std::array<std::size_t, 5> counts{};
			for (const auto& item : m_security_directory->m_instruments)
			{
				++counts[static_cast<std::size_t>(item.m_security.m_market)];
			}
			for (std::size_t index = 1; counts.size() > index; ++index)
			{
				out << "hqmarket_security_directory_count{market=\"" << market::GetMarketString(static_cast<market::Exchange>(index)) << "\"} " << counts[index] << '\n';
			}
			for (const auto& [dataset, version] : m_security_directory->m_versions)
			{
				out << "hqmarket_security_publication_version{dataset=\"" << dataset << "\"} " << version << '\n';
			}
		}
	}
	out << m_mootdx.Metrics();
	std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch())
						   .count();
	std::shared_lock<std::shared_mutex> lock(m_snapshot_mutex);
	for (std::size_t market = 0; market < m_snapshots.size(); ++market)
	{
		std::string label = 0 == market ? "{market=\"CN\"}" : "{market=\"HK\"}";
		const std::optional<_TyMarketSnapshot>& snapshot = m_snapshots[market];
		out << "hqmarket_snapshot_available" << label << " " << snapshot.has_value() << "\n";
		if (!snapshot.has_value())
		{
			continue;
		}
		out << "hqmarket_snapshot_expected" << label << " " << snapshot->m_expected << "\n"
			<< "hqmarket_snapshot_received" << label << " " << snapshot->m_quotes.size() << "\n"
			<< "hqmarket_snapshot_directory_verified" << label << " " << snapshot->m_directory_verified << "\n"
			<< "hqmarket_snapshot_duration_ms" << label << " " << snapshot->m_finished_at - snapshot->m_started_at << "\n"
			<< "hqmarket_snapshot_age_ms" << label << " " << (std::max)(std::int64_t{ 0 }, now - snapshot->m_finished_at) << "\n";
	}
	return out.str();
}

bool CHQEngine::Initialize(const std::filesystem::path& root)
{
	if (!m_recorder.Open(root / "data" / "hqmarket.db"))
	{
		return false;
	}
	m_mootdx.SetQuoteHandler([this](market::CQuote&& quote)
	{
		market::CSecurity security = quote.m_security;
		std::uint64_t sequence = m_cache.Update(std::move(quote));
		if (0 == sequence)
		{
			return;
		}
		std::optional<market::CQuote> cached = m_cache.GetQuote(security, &sequence);
		if (cached.has_value() && m_quote_handler)
		{
			m_quote_handler(*cached, sequence);
		}
	});
	m_mootdx.SetDepthHandler([this](market::CDepth&& depth)
	{
		if (m_depth_handler)
		{
			m_depth_handler(std::move(depth));
		}
	});
	if (!m_mootdx.Initialize())
	{
		return false;
	}
	const char* scanEnabled = std::getenv("HQMARKET_ENABLE_MARKET_SCAN");
	bool marketScanEnabled = nullptr != scanEnabled && "1" == std::string_view(scanEnabled);
	std::int64_t initialTime = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch())
								   .count();
	m_akshare.Initialize();
	RefreshSecurityDirectory(market::MarketDateIndex(initialTime));
	if (marketScanEnabled)
	{
		{
			std::unique_lock<std::shared_mutex> lock(m_snapshot_mutex);
			m_snapshots[0] = m_recorder.LoadMarketSnapshot();
			m_snapshots[1] = m_recorder.LoadMarketSnapshot(true);
			m_complete_snapshots[0] = m_recorder.LoadMarketSnapshot(false, true);
			m_complete_snapshots[1] = m_recorder.LoadMarketSnapshot(true, true);
			std::optional<_TyMarketSnapshot> overviewSnapshot = m_recorder.LoadMarketSnapshot(false, true, true);
			if (!overviewSnapshot.has_value() && m_complete_snapshots[0].has_value())
			{
				overviewSnapshot = m_complete_snapshots[0];
			}
			if (overviewSnapshot.has_value())
			{
				CMarketOverview overview = BuildMarketOverview(*overviewSnapshot);
				if (overview.m_complete)
				{
					m_complete_market_overview = overview;
				}
			}
			std::optional<_TyMarketSnapshot> latestOverview = m_recorder.LoadMarketSnapshot(false, false, true);
			if (latestOverview.has_value())
			{
				m_market_overview = BuildMarketOverview(*latestOverview);
			}
			else if (m_snapshots[0].has_value())
			{
				m_market_overview = BuildMarketOverview(*m_snapshots[0]);
			}
		}
		ConfigureMarketScan(root);
	}
	m_directory_thread = std::jthread([this, root, marketScanEnabled](std::stop_token stop)
	{
		std::mutex mutex;
		std::condition_variable_any condition;
		std::unique_lock<std::mutex> lock(mutex);
		while (!stop.stop_requested())
		{
			condition.wait_for(lock, stop, std::chrono::minutes(5), []()
			{
				return false;
			});
			if (stop.stop_requested())
			{
				break;
			}
			std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::system_clock::now().time_since_epoch())
								   .count();
			if (RefreshSecurityDirectory(market::MarketDateIndex(now)) && marketScanEnabled)
			{
				ConfigureMarketScan(root);
			}
		}
	});
	m_industry_thread = std::jthread([this](std::stop_token stop)
	{
		std::mutex mutex;
		std::condition_variable_any condition;
		std::unique_lock<std::mutex> lock(mutex);
		while (!stop.stop_requested())
		{
			RefreshIndustryPrices();
			condition.wait_for(lock, stop, std::chrono::minutes(1), []()
			{
				return false;
			});
		}
	});
	return true;
}

bool CHQEngine::RefreshSecurityDirectory(std::int64_t day)
{
	db::_TyDBPtr database = CDBEngine::InstanceRef().GetDBPtr(db::em_database::mysql);
	if (nullptr == database)
	{
		return false;
	}
	std::chrono::year_month_day date{ std::chrono::sys_days{ std::chrono::days{ day } } };
	int dayNumber = static_cast<int>(date.year()) * 10000 + static_cast<int>(static_cast<unsigned>(date.month())) * 100 + static_cast<int>(static_cast<unsigned>(date.day()));
	std::string today = std::to_string(dayNumber);
	std::string inService = "(listed_on IS NULL OR listed_on<= " + today + ") AND (delisted_on IS NULL OR delisted_on> " + today + ")";
	std::string daily = "daily:" + today;
	// One InnoDB consistent read covers the publication markers and all rows.
	std::string sql =
		"SELECT 0,dataset,version,published_at,effective_date,NULL,NULL,NULL,NULL,NULL FROM security_publication "
		"WHERE dataset IN ('directory','industry:sw','" +
		daily + "') "
				"UNION ALL SELECT 1,s.code,s.market,s.name,s.kind,d.trading_status,d.reference_pre_close,d.limit_up,d.limit_down,d.limit_status "
				"FROM security s LEFT JOIN security_daily_status d ON d.code=s.code AND d.market=s.market AND d.trading_day=" +
		today +
		" WHERE " + inService +
		" UNION ALL SELECT 2,code,0,name,0,NULL,NULL,NULL,NULL,NULL FROM industry_dic WHERE scheme='sw' AND level=1 "
		"UNION ALL SELECT 3,r.code,r.market,r.industry_code,0,NULL,NULL,NULL,NULL,NULL "
		"FROM security_industry r JOIN industry_dic i ON i.scheme=r.scheme AND i.code=r.industry_code "
		"WHERE r.scheme='sw' AND i.level=1 AND r.effective_from<=" +
		today +
		" AND (r.effective_to IS NULL OR r.effective_to>" + today + ") ORDER BY 1,2,3,4";
	const db::CQueryTable& table = database->ExecQuery(sql);
	if (table.m_columns.empty())
	{
		CLogger::Write(Level::Warning, "market", "MySQL security directory refresh failed");
		return false;
	}
	std::unique_ptr<CSecurityDirectory> directory = std::make_unique<CSecurityDirectory>();
	directory->m_day = day;
	std::unordered_map<market::CSecurity, std::size_t, market::CSecurityHash> positions;
	std::int64_t industryTime = 0;
	for (const auto& row : table.m_rows)
	{
		int tag = 0;
		if (10 != row.size() || !utility::to_number(db::QueryValueToString(row[0]), tag))
		{
			return false;
		}
		std::string code = db::QueryValueToString(row[1]);
		std::string value = db::QueryValueToString(row[3]);
		if (0 == tag)
		{
			directory->m_versions.emplace(code, db::QueryValueToString(row[2]));
			if ("industry:sw" == code && !utility::to_number(value, industryTime))
			{
				return false;
			}
			continue;
		}
		if (!directory->m_versions.contains("directory"))
		{
			return false;
		}
		if (2 == tag)
		{
			if (0 < industryTime)
			{
				market::CSector sector;
				sector.m_type = market::SectorType::industry;
				sector.m_code = std::move(code);
				sector.m_name = std::move(value);
				sector.m_percent_scale = -1;
				sector.m_snapshot_time = industryTime;
				directory->m_sectors.emplace_back(std::move(sector));
			}
			continue;
		}
		int exchange = 0;
		if (!utility::to_number(db::QueryValueToString(row[2]), exchange) || 1 > exchange || 4 < exchange)
		{
			return false;
		}
		market::CSecurity security{ code, static_cast<market::Exchange>(exchange) };
		if (!security.IsValid())
		{
			return false;
		}
		if (3 == tag)
		{
			const auto mIter = positions.find(security);
			if (positions.end() != mIter && 0 < industryTime)
			{
				directory->m_members[value].push_back(directory->m_instruments[mIter->second]);
			}
			continue;
		}
		int kind = 0;
		if (1 != tag || value.empty() || !utility::to_number(db::QueryValueToString(row[4]), kind) || 1 > kind || 6 < kind ||
			!positions.emplace(security, directory->m_instruments.size()).second)
		{
			return false;
		}
		market::CInstrument instrument;
		instrument.m_security = std::move(security);
		instrument.m_name = std::move(value);
		instrument.m_kind = static_cast<market::InstrumentKind>(kind);
		if (directory->m_versions.contains(daily))
		{
			std::string status = db::QueryValueToString(row[5]);
			instrument.m_status = "2" == status ? "halted" : ("1" == status ? "normal" : "unknown");
			utility::to_number(db::QueryValueToString(row[6]), instrument.m_reference_pre_close);
			utility::to_number(db::QueryValueToString(row[7]), instrument.m_limit_up);
			utility::to_number(db::QueryValueToString(row[8]), instrument.m_limit_down);
			instrument.m_no_price_limit = "2" == db::QueryValueToString(row[9]);
		}
		directory->m_instruments.emplace_back(std::move(instrument));
	}
	database.reset();
	if (directory->m_instruments.empty())
	{
		return false;
	}
	for (auto& sector : directory->m_sectors)
	{
		const auto mIter = directory->m_members.find(sector.m_code);
		if (directory->m_members.end() != mIter)
		{
			sector.m_member_count = static_cast<int>(mIter->second.size());
		}
	}
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		if (nullptr != m_security_directory && day == m_security_directory->m_day && directory->m_versions == m_security_directory->m_versions)
		{
			return false;
		}
	}
	m_akshare.PopulateSecurityAliases(directory->m_instruments);
	for (auto& [code, members] : directory->m_members)
	{
		for (auto& member : members)
		{
			const market::CInstrument& instrument = directory->m_instruments[positions.at(member.m_security)];
			member.m_pinyin_full_aliases = instrument.m_pinyin_full_aliases;
			member.m_pinyin_short_aliases = instrument.m_pinyin_short_aliases;
		}
	}
	std::unique_lock<std::shared_mutex> lock(m_directory_mutex);
	m_security_directory.swap(directory);
	lock.unlock();
	CLogger::Write(Level::Info, "market", "MySQL security directory loaded for " + today);
	return true;
}

void CHQEngine::ConfigureMarketScan(const std::filesystem::path& root)
{
	std::vector<market::CInstrument> instruments;
	std::int64_t directoryDay = 0;
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		if (nullptr != m_security_directory)
		{
			instruments = m_security_directory->m_instruments;
			directoryDay = m_security_directory->m_day;
		}
	}
	std::vector<market::CSecurity> securities;
	securities.reserve(instruments.size());
	for (const auto& instrument : instruments)
	{
		securities.push_back(instrument.m_security);
	}
	std::ranges::sort(securities, [](const market::CSecurity& left, const market::CSecurity& right)
	{
		return left.m_market != right.m_market ? left.m_market < right.m_market : left.m_code < right.m_code;
	});
	securities.erase(std::unique(securities.begin(), securities.end()), securities.end());
	m_mootdx.ConfigureScan(std::move(securities), root / "ini" / "market_sessions.txt", [this, directoryDay, instruments = std::move(instruments), referenceRoot = root / "ini"](bool hongKong, std::size_t expected, std::int64_t started, std::int64_t finished, std::vector<market::CQuote>&& quotes)
	{
		if (quotes.empty() || directoryDay != market::MarketDateIndex(started) || directoryDay != market::MarketDateIndex(finished))
		{
			return;
		}
		for (const auto& quote : quotes)
		{
			m_cache.Update(quote);
		}
		std::uint64_t version = static_cast<std::uint64_t>(finished);
		{
			std::shared_lock<std::shared_mutex> lock(m_snapshot_mutex);
			if (m_snapshots[hongKong].has_value())
			{
				version = (std::max)(version, m_snapshots[hongKong]->m_version + 1);
			}
		}
		std::vector<market::CInstrument> directory;
		std::ranges::copy_if(instruments, std::back_inserter(directory), [hongKong](const market::CInstrument& instrument)
		{
			return hongKong == (market::Exchange::hkex == instrument.m_security.m_market);
		});
		_TyMarketSnapshot snapshot{ version, expected, started, finished, std::move(quotes), std::move(directory) };
		snapshot.m_directory_verified = VerifyReferenceDirectory(referenceRoot / (hongKong ? "market_reference_hk.txt" : "market_reference_cn.txt"), finished, hongKong, snapshot);
		std::unordered_map<market::CSecurity, std::int64_t, market::CSecurityHash> closes;
		for (const auto& instrument : snapshot.m_instruments)
		{
			if (0 < instrument.m_reference_pre_close)
			{
				closes.emplace(instrument.m_security, instrument.m_reference_pre_close);
			}
		}
		for (auto& quote : snapshot.m_quotes)
		{
			const auto mIter = closes.find(quote.m_security);
			if (closes.end() != mIter && 4 == quote.m_price_scale)
			{
				quote.m_pre_close = mIter->second;
			}
		}
		if (!m_recorder.SaveMarketSnapshot(snapshot, hongKong))
		{
			CLogger::Write(Level::Error, "market", "market snapshot persistence failed");
			return;
		}
		std::unordered_set<market::CSecurity, market::CSecurityHash> covered;
		for (const auto& quote : snapshot.m_quotes)
		{
			covered.emplace(quote.m_security);
		}
		for (const auto& instrument : snapshot.m_instruments)
		{
			if ("halted" == instrument.m_status)
			{
				covered.emplace(instrument.m_security);
			}
		}
		bool complete = snapshot.m_directory_verified && covered.size() == snapshot.m_expected;
		bool completeSaved = complete && m_recorder.SaveMarketSnapshot(snapshot, hongKong, true);
		if (complete && !completeSaved)
		{
			CLogger::Write(Level::Error, "market", "complete market snapshot persistence failed");
		}
		std::optional<CMarketOverview> overview;
		if (!hongKong)
		{
			overview = BuildMarketOverview(snapshot);
			if (!m_recorder.SaveMarketSnapshot(snapshot, false, overview->m_complete, true))
			{
				CLogger::Write(Level::Error, "market", "market overview snapshot persistence failed");
			}
		}
		std::unique_lock<std::shared_mutex> lock(m_snapshot_mutex);
		if (overview.has_value())
		{
			m_market_overview = overview;
			if (overview->m_complete)
			{
				m_complete_market_overview = overview;
			}
		}
		if (completeSaved)
		{
			m_complete_snapshots[hongKong] = snapshot;
		}
		m_previous_snapshots[hongKong] = std::move(m_snapshots[hongKong]);
		m_snapshots[hongKong].emplace(std::move(snapshot));
	});
}

std::optional<CHQEngine::_TyMarketSnapshot> CHQEngine::QueryMarketSnapshot(std::uint64_t version, bool hongKong, bool complete) const
{
	std::shared_lock<std::shared_mutex> lock(m_snapshot_mutex);
	if (m_complete_snapshots[hongKong].has_value() && ((0 == version && complete) || m_complete_snapshots[hongKong]->m_version == version))
	{
		return m_complete_snapshots[hongKong];
	}
	if (m_snapshots[hongKong].has_value() && (0 == version || m_snapshots[hongKong]->m_version == version))
	{
		return m_snapshots[hongKong];
	}
	if (m_previous_snapshots[hongKong].has_value() && m_previous_snapshots[hongKong]->m_version == version)
	{
		return m_previous_snapshots[hongKong];
	}
	return std::nullopt;
}

void CHQEngine::Stop()
{
	if (m_directory_thread.joinable())
	{
		m_directory_thread.request_stop();
		m_directory_thread.join();
	}
	if (m_industry_thread.joinable())
	{
		m_industry_thread.request_stop();
		m_industry_thread.join();
	}
	m_mootdx.Stop();
	{
		std::unique_lock<std::shared_mutex> lock(m_directory_mutex);
		m_security_directory.reset();
		m_industry_prices.clear();
	}
	std::lock_guard<std::mutex> fetchLock(m_mtx_historyfetch);
	m_akshare.Stop();
	std::lock_guard<std::mutex> lock(m_mtx_history);
	m_historyRefreshes.clear();
	m_recorder.Close();
}

bool CHQEngine::Subscribe(const std::vector<market::CChannelInfo>& infos)
{
	return m_mootdx.Subscribe(infos);
}

bool CHQEngine::Unsubscribe(const std::vector<market::CChannelInfo>& infos)
{
	return m_mootdx.Unsubscribe(infos);
}

std::optional<market::CQuote> CHQEngine::QueryQuote(const market::CSecurity& security, std::uint64_t* sequence) const
{
	return m_cache.GetQuote(security, sequence);
}

std::vector<market::CBar> CHQEngine::QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime, market::CProviderStatus* queryStatus)
{

	std::string key = security.String() + ":" + std::to_string(static_cast<int>(channel)) + ":" +
					  std::to_string(nBeginTime) + ":" + std::to_string(nEndTime);
	if (0 == nEndTime)
	{
		nEndTime = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch())
					   .count();
	}
	auto isFresh = [this, &key]()
	{
		std::lock_guard<std::mutex> lock(m_mtx_history);
		auto refreshed = m_historyRefreshes.find(key);
		return m_historyRefreshes.end() != refreshed && std::chrono::steady_clock::now() < refreshed->second;
	};
	if (isFresh())
	{
		return m_recorder.QueryBars(security, channel, nBeginTime, nEndTime);
	}
	std::lock_guard<std::mutex> fetchLock(m_mtx_historyfetch);
	std::vector<market::CBar> bars = m_recorder.QueryBars(security, channel, nBeginTime, nEndTime);
	if (isFresh())
	{
		return bars;
	}
	std::vector<market::CBar> providerBars = m_akshare.QueryBars(security, channel, nBeginTime, nEndTime, queryStatus);
	if (!providerBars.empty())
	{
		std::map<std::int64_t, market::CBar> mergedBars;
		for (const market::CBar& bar : bars)
		{
			mergedBars.insert_or_assign(bar.m_begin_time, bar);
		}
		for (market::CBar& bar : providerBars)
		{
			auto previous = mergedBars.find(bar.m_begin_time);
			if (!bar.m_hasTurnover && mergedBars.end() != previous)
			{
				bar.m_turnover = previous->second.m_turnover;
			}
			mergedBars.insert_or_assign(bar.m_begin_time, bar);
		}
		if (!m_recorder.UpsertBars(providerBars))
		{
			CLogger::Write(Level::Error, "history", "Failed to persist bars for ", security.String());
		}
		else
		{
			bool primary = true;
			for (const market::CBar& bar : providerBars)
			{
				primary = primary && ("akshare" == bar.m_source);
			}
			if (primary)
			{
				std::lock_guard<std::mutex> lock(m_mtx_history);
				if (1024 <= m_historyRefreshes.size())
				{
					m_historyRefreshes.clear();
				}
				std::int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::system_clock::now().time_since_epoch())
										 .count();
				auto ttl = nEndTime < nowMs - 86400000 ? std::chrono::seconds(300) : std::chrono::seconds(5);
				m_historyRefreshes.insert_or_assign(std::move(key), std::chrono::steady_clock::now() + ttl);
			}
		}
		bars.clear();
		bars.reserve(mergedBars.size());
		for (const auto& value : mergedBars)
		{
			bars.emplace_back(value.second);
		}
	}
	return bars;
}

std::vector<market::CInstrument> CHQEngine::QueryInstruments() const
{
	std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
	return nullptr == m_security_directory ? std::vector<market::CInstrument>{} : m_security_directory->m_instruments;
}

std::vector<market::CSector> CHQEngine::QuerySectors(market::SectorType type)
{
	std::vector<market::CSector> sectors;
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		if (nullptr == m_security_directory || market::SectorType::industry != type)
		{
			return sectors;
		}
		sectors = m_security_directory->m_sectors;
	}
	for (auto& sector : sectors)
	{
		sector = PriceSector(std::move(sector));
	}
	return sectors;
}

market::CSectorConstituents CHQEngine::QuerySectorConstituents(market::SectorType type, const std::string& strSectorCode)
{
	market::CSectorConstituents result;
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		if (nullptr == m_security_directory || market::SectorType::industry != type)
		{
			return result;
		}
		const auto vIter = std::ranges::find(m_security_directory->m_sectors, strSectorCode, &market::CSector::m_code);
		if (m_security_directory->m_sectors.end() == vIter)
		{
			return result;
		}
		result.m_sector = *vIter;
		const auto mIter = m_security_directory->m_members.find(strSectorCode);
		if (m_security_directory->m_members.end() != mIter)
		{
			result.m_securities = mIter->second;
		}
	}
	result.m_sector = PriceSector(std::move(result.m_sector));
	result.m_snapshot_time = result.m_sector.m_snapshot_time;
	return result;
}

void CHQEngine::RefreshIndustryPrices()
{
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		if (nullptr == m_security_directory || m_security_directory->m_sectors.empty())
		{
			return;
		}
	}
	std::unordered_map<std::string, market::CSector> prices;
	for (auto& sector : m_akshare.QuerySectors(market::SectorType::industry))
	{
		std::string code = sector.m_code;
		prices.emplace(std::move(code), std::move(sector));
	}
	std::unique_lock<std::shared_mutex> lock(m_directory_mutex);
	m_industry_prices.swap(prices);
}

market::CSector CHQEngine::PriceSector(market::CSector sector) const
{
	{
		std::shared_lock<std::shared_mutex> lock(m_directory_mutex);
		const auto mIter = m_industry_prices.find(sector.m_code);
		if (m_industry_prices.end() != mIter)
		{
			sector.m_change_percent = mIter->second.m_change_percent;
			sector.m_percent_scale = mIter->second.m_percent_scale;
			sector.m_snapshot_time = mIter->second.m_snapshot_time;
			return sector;
		}
	}
	std::optional<market::CQuote> quote = QueryQuote(market::CSecurity{ sector.m_code, market::Exchange::sse });
	if (quote.has_value() && !quote->m_stale && 0 < quote->m_last_price && 0 < quote->m_pre_close)
	{
		sector.m_change_percent = std::llround(10000.0 * static_cast<double>(quote->m_last_price - quote->m_pre_close) / static_cast<double>(quote->m_pre_close));
		sector.m_percent_scale = 2;
	}
	return sector;
}

market::CProviderStatus CHQEngine::RealtimeStatus() const
{
	return m_mootdx.GetStatus();
}

market::CProviderStatus CHQEngine::HistoryStatus() const
{
	return m_akshare.GetStatus();
}

bool CHQEngine::IsRecorderOpen() const
{
	return m_recorder.IsOpen();
}

std::size_t CHQEngine::QuoteCount() const
{
	return m_cache.QuoteCount();
}

void CHQEngine::SetQuoteHandler(_TyQuoteHandler handler)
{
	m_quote_handler = std::move(handler);
}

void CHQEngine::SetDepthHandler(_TyDepthHandler handler)
{
	m_depth_handler = std::move(handler);
}
