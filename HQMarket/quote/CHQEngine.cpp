#include "../timer/CTimerManager.h"
#include "CHQEngine.h"
#include "DailyClose.h"
#include "BarAggregation.h"
#include "../common/datetime.h"
#include "../database/IDataBase.h"
#include "../common/utility.h"
#include "../log/CLogger.h"
#include <algorithm>
#include <charconv>
#include <initializer_list>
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
	void ConfirmMinutes(const datetime::TradingCalendar& calendar, const std::vector<market::CBar>& stored,
		std::vector<market::CBar>& fresh, std::int64_t fetchedAt)
	{
		for (auto& bar : fresh)
		{
			std::int64_t stamp = bar.m_begin_time;
			std::int64_t minute = (stamp / 60000 + 480) % 1440;
			if ((0 >= stamp) || (0 != stamp % 60000) || (stamp > fetchedAt) || bar.m_completed || (0 != bar.m_data_version) ||
				!bar.m_basis_version.empty() || bar.m_source.empty() || ("none" != bar.m_adjustment) || (0 >= bar.m_volume) ||
				(0 >= bar.m_low_price) || (bar.m_low_price > std::min(bar.m_open_price, bar.m_close_price)) ||
				(bar.m_high_price < std::max(bar.m_open_price, bar.m_close_price)) ||
				!(((570 < minute) && (690 >= minute)) || ((780 < minute) && (900 >= minute))))
			{
				continue;
			}
			std::chrono::sys_days day{ std::chrono::days{ market::MarketDateIndex(stamp) } };
			if (!calendar.IsTradingDay(day, datetime::Market::Mainland))
			{
				continue;
			}
			// The first post-close read only establishes a candidate. A second read must agree.
			bar.m_basis_version = "cn-none-minute-v1";
			bar.m_end_time = stamp;
			const auto saved = std::ranges::lower_bound(stored, stamp, {}, &market::CBar::m_begin_time);
			if ((stored.end() != saved) && (stamp == saved->m_begin_time) && (stamp == saved->m_end_time) &&
				(bar.m_basis_version == saved->m_basis_version) && (bar.m_source == saved->m_source) &&
				(bar.m_adjustment == saved->m_adjustment) && (bar.m_price_scale == saved->m_price_scale) &&
				(bar.m_volume == saved->m_volume) && (bar.m_open_price == saved->m_open_price) &&
				(bar.m_close_price == saved->m_close_price) && (bar.m_low_price == saved->m_low_price) &&
				(bar.m_high_price == saved->m_high_price))
			{
				bar.m_completed = true;
				bar.m_data_version = 1;
			}
		}
	}

	// Provider daily timestamps encode the market date as UTC midnight.
	void ConfirmHistory(const datetime::TradingCalendar& calendar, const std::vector<market::CBar>& stored,
		std::vector<market::CBar>& fresh, const market::CQuote* snapshot)
	{
		using namespace std::chrono;
		constexpr auto cn = datetime::Market::Mainland;
		constexpr std::int64_t dayMs = 86400000;
		const auto today = floor<days>(system_clock::now() + hours{ 8 });
		auto valid = [&](const market::CBar& bar)
		{
			return bar.m_begin_time > 0 && 0 == bar.m_begin_time % dayMs &&
				   bar.m_adjustment == "none" && bar.m_volume > 0 && bar.m_low_price > 0 &&
				   bar.m_low_price <= bar.m_open_price && bar.m_open_price <= bar.m_high_price &&
				   bar.m_low_price <= bar.m_close_price && bar.m_close_price <= bar.m_high_price &&
				   !bar.m_source.empty();
		};
		for (std::size_t i = 1; i < fresh.size(); ++i)
		{
			if (fresh[i - 1].m_begin_time >= fresh[i].m_begin_time)
			{
				return;
			}
		}
		for (std::size_t i = 0; i < fresh.size(); ++i)
		{
			auto& bar = fresh[i];
			if (bar.m_completed || bar.m_data_version || bar.m_end_time || !bar.m_basis_version.empty() || !valid(bar))
			{
				continue;
			}
			const sys_days date{ days{ bar.m_begin_time / dayMs } };
			if (date > today || !calendar.IsTradingDay(date, cn))
			{
				continue;
			}
			if (date == today && snapshot)
			{
				if (!market::MatchesClosingSnapshot(bar, *snapshot,
						duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count()))
				{
					continue;
				}
			}
			else
			{
				if (i + 1 == fresh.size())
				{
					continue;
				}
				const auto& next = fresh[i + 1];
				const sys_days following{ days{ next.m_begin_time / dayMs } };
				if (!valid(next) || bar.m_source != next.m_source || following > today ||
					calendar.NextTradingDay(date, cn) != following)
				{
					continue;
				}
			}
			auto saved = std::ranges::lower_bound(stored, bar.m_begin_time, {}, &market::CBar::m_begin_time);
			if (saved == stored.end() || saved->m_begin_time != bar.m_begin_time || saved->m_completed ||
				saved->m_data_version || saved->m_end_time || !saved->m_basis_version.empty() ||
				saved->m_source != bar.m_source || saved->m_adjustment != bar.m_adjustment ||
				saved->m_price_scale != bar.m_price_scale || saved->m_volume != bar.m_volume ||
				saved->m_open_price != bar.m_open_price || saved->m_close_price != bar.m_close_price ||
				saved->m_high_price != bar.m_high_price || saved->m_low_price != bar.m_low_price)
			{
				continue;
			}
			// Local revision 1 for a revalidated unadjusted historical close, never a live signal.
			bar.m_completed = true;
			bar.m_end_time = bar.m_begin_time + 7 * 3600000;
			bar.m_data_version = 1;
			bar.m_basis_version = "cn-none-calendar-v1";
		}
	}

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
		std::unordered_map<std::string, market::SecurityKind> reference;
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
			market::SecurityKind classification = market::SecurityKind::unknown;
			if (hongKong)
			{
				if (!(row >> kind) || ("stock" != kind && "other" != kind))
				{
					return false;
				}
				classification = "stock" == kind ? market::SecurityKind::hkStock : market::SecurityKind::hkOther;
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
		for (const auto& info : snapshot.m_security_infos)
		{
			actual.emplace(info.m_security.String());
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
		for (auto& info : snapshot.m_security_infos)
		{
			std::string security = info.m_security.String();
			if (hongKong)
			{
				const auto mIter = reference.find(security);
				if (reference.end() == mIter)
				{
					continue;
				}
				info.m_kind = mIter->second;
			}
			if (hongKong)
			{
				info.m_status = halted.contains(security) ? "halted" : "normal";
			}
			const auto mIter = referenceLimits.find(security);
			if (!hongKong && referenceLimits.end() != mIter)
			{
				info.m_limit_down = mIter->second.first;
				info.m_limit_up = mIter->second.second;
				info.m_no_price_limit = 0 == info.m_limit_up;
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

	std::string FmtSecurityCacheSql(const std::string& today)
	{
		// Read directory and scan requests in the same InnoDB snapshot.
		std::string sql = "SELECT 1,s.code,s.market,s.name,s.kind,d.trading_status,d.reference_pre_close,d.limit_up,d.limit_down,d.limit_status,"
						  "0,s.board,CAST(s.listed_on AS CHAR),CAST(s.delisted_on AS CHAR) "
						  "FROM security s LEFT JOIN security_daily_status d ON d.code=s.code AND d.market=s.market AND d.trading_day=" +
						  today;
		sql += " WHERE (s.listed_on IS NULL OR s.listed_on<=" + today + ") AND (s.delisted_on IS NULL OR s.delisted_on>" + today + ")";
		sql += " UNION ALL SELECT 2,code,0,name,0,NULL,NULL,NULL,NULL,NULL,updated_at,level,parent_code,index_code"
			   " FROM industry_dic WHERE scheme='sw' AND level=1";
		sql += " UNION ALL SELECT 3,r.code,r.market,r.industry_code,0,NULL,NULL,NULL,NULL,NULL,r.updated_at,NULL,"
			   "CAST(r.effective_from AS CHAR),CAST(r.effective_to AS CHAR)"
			   " FROM security_industry r JOIN industry_dic i ON i.scheme=r.scheme AND i.code=r.industry_code"
			   " WHERE r.scheme='sw' AND i.level=1 AND r.effective_from<=" +
			   today;
		sql += " AND (r.effective_to IS NULL OR r.effective_to>" + today + ")";
		sql += " UNION ALL SELECT 4,'',0,'',0,NULL,NULL,NULL,NULL,NULL,CAST(COALESCE(SUM(version),0) AS SIGNED),NULL,NULL,NULL"
			   " FROM security_publication WHERE dataset IN ('daily-scan:" +
			   today + "','daily-open-scan:" + today + "')";
		return sql + " ORDER BY 1,2,3,4,13,14";
	}

	using _TySecurityFields = CHQEngine::_TySecurityFields;
	using _TySecurityWriteResult = CHQEngine::SecurityWriteResult;

	struct CSecurityTableSpec
	{
		std::string_view m_name;
		std::initializer_list<std::string_view> m_keys;
		std::initializer_list<std::string_view> m_required;
		std::initializer_list<std::string_view> m_nullable;
	};

	const CSecurityTableSpec* GetSecurityTableSpec(CHQEngine::SecurityTable table)
	{
		static const CSecurityTableSpec specs[]{
			{ "security", { "code", "market" }, { "name", "kind" }, { "board", "listed_on", "delisted_on" } },
			{ "security_daily_status", { "code", "market", "trading_day" }, { "trading_status", "limit_status" },
				{ "reference_pre_close", "limit_up", "limit_down" } },
			{ "security_industry", { "code", "market", "scheme", "industry_code", "effective_from" }, {}, { "effective_to" } }
		};
		std::size_t index = static_cast<std::size_t>(table);
		return index < std::size(specs) ? &specs[index] : nullptr;
	}

	std::string SecuritySqlHex(const std::string& value)
	{
		std::string hex;
		hex.reserve(value.size() * 2);
		for (unsigned char byte : value)
		{
			hex += "0123456789ABCDEF"[byte >> 4];
			hex += "0123456789ABCDEF"[byte & 15];
		}
		return hex;
	}

	std::string SecuritySqlValue(const std::optional<std::string>& value)
	{
		return value.has_value() ? "CONVERT(X'" + SecuritySqlHex(*value) + "' USING utf8mb4)" : "NULL";
	}

	bool IsValidSecurityChange(const CHQEngine::CSecurityChange& change, const CSecurityTableSpec& spec)
	{
		if (spec.m_keys.size() != change.m_key.size() || (change.m_insert ? !change.m_expected.empty() : change.m_expected.size() != change.m_values.size()))
		{
			return false;
		}
		for (std::string_view key : spec.m_keys)
		{
			const auto mIter = change.m_key.find(std::string(key));
			if (change.m_key.end() == mIter || !mIter->second.has_value() || mIter->second->empty())
			{
				return false;
			}
		}
		if (change.m_insert)
		{
			for (std::string_view required : spec.m_required)
			{
				if (!change.m_values.contains(std::string(required)))
				{
					return false;
				}
			}
		}
		for (const auto& [column, value] : change.m_values)
		{
			if (std::ranges::find(spec.m_nullable, column) == spec.m_nullable.end() &&
				(!value.has_value() || std::ranges::find(spec.m_required, column) == spec.m_required.end()))
			{
				return false;
			}
			if (!change.m_insert && !change.m_expected.contains(column))
			{
				return false;
			}
		}
		return true;
	}

	_TySecurityWriteResult WriteSecurityChange(db::IDataBase& database, const CHQEngine::CSecurityChange& change, const CSecurityTableSpec& spec, const std::string& now)
	{
		std::string where = " WHERE ";
		for (const auto& [column, value] : change.m_key)
		{
			where += column + "=" + SecuritySqlValue(value) + " AND ";
		}
		where.resize(where.size() - 5);
		std::string table(spec.m_name);
		std::string columns = "1";
		for (const auto& [column, value] : change.m_expected)
		{
			columns += ",IFNULL(HEX(CAST(" + column + " AS BINARY)),'-')";
		}
		const db::CQueryTable& result = database.ExecQuery("SELECT " + columns + " FROM " + table + where + " FOR UPDATE");
		if (result.m_columns.size() != 1 + change.m_expected.size() || 1 < result.m_rows.size())
		{
			return _TySecurityWriteResult::database_error;
		}
		if (change.m_insert != result.m_rows.empty())
		{
			return _TySecurityWriteResult::conflict;
		}
		std::string sql;
		if (change.m_insert)
		{
			std::string values = now;
			columns = "updated_at";
			for (const _TySecurityFields* fields : { &change.m_key, &change.m_values })
			{
				for (const auto& [column, value] : *fields)
				{
					columns += "," + column;
					values += "," + SecuritySqlValue(value);
				}
			}
			sql = "INSERT INTO " + table + "(" + columns + ") VALUES (" + values + ")";
		}
		else
		{
			const db::_TyQueryRow& row = result.m_rows.front();
			std::string assignments;
			std::size_t index = 1;
			for (const auto& [column, expected] : change.m_expected)
			{
				std::string actual = db::to_string(row[index++]);
				if (actual != (expected.has_value() ? SecuritySqlHex(*expected) : "-"))
				{
					return _TySecurityWriteResult::conflict;
				}
				const std::optional<std::string>& value = change.m_values.at(column);
				if (expected != value)
				{
					assignments += column + "=" + SecuritySqlValue(value) + ",";
				}
			}
			if (assignments.empty())
			{
				return _TySecurityWriteResult::unchanged;
			}
			sql = "UPDATE " + table + " SET " + assignments + "updated_at=" + now + where;
		}
		return 0 == database.ExecUpdate(sql) ? _TySecurityWriteResult::applied : _TySecurityWriteResult::database_error;
	}

	struct CSecurityTransaction
	{
		db::IDataBase& m_database;
		bool m_active{ true };

		~CSecurityTransaction()
		{
			if (m_active)
			{
				m_database.RollBackTransaction();
			}
		}
	};
} // namespace

struct CSecurityCache
{
	std::string m_date;
	std::int64_t m_scan_revision{ 0 };
	db::CQueryTable::_TyRows m_rows;
	std::vector<market::CSecurityInfo> m_security_infos;
	std::vector<market::CSector> m_sectors;
	std::unordered_map<std::string, std::vector<market::CSecurityInfo>> m_members;
};

CHQEngine::CMarketOverview CHQEngine::BuildMarketOverview(const _TyMarketSnapshot& snapshot)
{
	CMarketOverview result;
	result.m_version = snapshot.m_version;
	result.m_snapshot_time = snapshot.m_finished_at;
	std::unordered_map<market::CSecurity, const market::CSecurityInfo*, market::CSecurityHash> stocks;
	for (const auto& info : snapshot.m_security_infos)
	{
		market::Exchange exchange = info.m_security.m_market;
		if (market::SecurityKind::aShare == info.m_kind && (market::Exchange::sse == exchange || market::Exchange::szse == exchange))
		{
			stocks.try_emplace(info.m_security, &info);
		}
	}
	result.m_expected = stocks.size();
	for (const auto& [security, info] : stocks)
	{
		if ("halted" == info->m_status)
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
		const market::CSecurityInfo& info = *mIter->second;
		++result.m_valid;
		result.m_turnover_cents += std::clamp(quote.m_turnover, std::int64_t{ 0 }, (std::numeric_limits<std::int64_t>::max)() - result.m_turnover_cents);
		result.m_rising += quote.m_last_price > quote.m_pre_close;
		result.m_falling += quote.m_last_price < quote.m_pre_close;
		result.m_flat += quote.m_last_price == quote.m_pre_close;
		double percent = 100.0 * static_cast<double>(quote.m_last_price - quote.m_pre_close) / static_cast<double>(quote.m_pre_close);
		std::size_t bucket = static_cast<std::size_t>(std::clamp(std::floor(percent) + 6.0, 0.0, 12.0));
		++result.m_distribution[bucket];
		if (!info.m_no_price_limit)
		{
			if (4 != quote.m_price_scale || 0 >= info.m_limit_down || info.m_limit_down > info.m_limit_up)
			{
				result.m_limits_available = false;
			}
			else
			{
				result.m_limit_up += quote.m_last_price == info.m_limit_up;
				result.m_limit_down += quote.m_last_price == info.m_limit_down;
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

CHQEngine::CHQEngine() = default;

CHQEngine::~CHQEngine()
{
	Stop();
}

std::string CHQEngine::MarketMetrics() const
{
	std::ostringstream out;
	{
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		out << "hqmarket_security_directory_ready " << (nullptr != m_security_cache) << '\n';
		if (nullptr != m_security_cache)
		{
			std::array<std::size_t, 5> counts{};
			for (const auto& item : m_security_cache->m_security_infos)
			{
				++counts[static_cast<std::size_t>(item.m_security.m_market)];
			}
			for (std::size_t index = 1; counts.size() > index; ++index)
			{
				out << "hqmarket_security_directory_count{market=\"" << market::GetMarketString(static_cast<market::Exchange>(index)) << "\"} " << counts[index] << '\n';
			}
		}
	}
	out << m_providers.Metrics();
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

bool CHQEngine::Initialize(const std::filesystem::path& root, const std::filesystem::path& sqlitePath, bool marketScanEnabled)
{
	if (!m_recorder.Open(sqlitePath))
	{
		return false;
	}
	m_providers.SetQuoteHandler([this](market::CQuote&& quote)
	{
		market::CSecurity security = quote.m_security;
		std::uint64_t sequence = m_cache.Update(std::move(quote));
		if (0 == sequence)
		{
			return;
		}
		std::optional<market::CQuote> cached = m_cache.GetQuote(security, &sequence);
		_TyQuoteHandler handler;
		{
			std::lock_guard<std::mutex> lock(m_handler_mutex);
			handler = m_quote_handler;
		}
		if (cached.has_value() && (nullptr != handler))
		{
			handler(*cached, sequence);
		}
	});
	m_providers.SetDepthHandler([this](market::CDepth&& depth)
	{
		_TyDepthHandler handler;
		{
			std::lock_guard<std::mutex> lock(m_handler_mutex);
			handler = m_depth_handler;
		}
		if (nullptr != handler)
		{
			handler(std::move(depth));
		}
	});
	if (!m_providers.Initialize())
	{
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(m_security_sync_mutex);
		m_market_root = root;
		m_market_scan_enabled = marketScanEnabled;
	}
	RefreshSecurityCache(datetime::GetSysDateTime(datetime::precision::year_day));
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
	{
		std::lock_guard<std::mutex> lock(m_security_sync_mutex);
		m_security_sync_running = true;
	}
	m_security_cache_timer = timer::CTimerManager::Instance().Repeat("security_cache", std::chrono::milliseconds(300000), [this](std::stop_token, timer::_TyTime)
	{
		RefreshSecurityCache(datetime::GetSysDateTime(datetime::precision::year_day));
	});
	m_industry_timer = timer::CTimerManager::Instance().Repeat("industry", std::chrono::milliseconds(60000), [this](std::stop_token, timer::_TyTime)
	{
		RefreshIndustryPrices();
	}, true);
	return true;
}

CHQEngine::SecurityWriteResult CHQEngine::ApplySecurityChanges(const std::vector<CSecurityChange>& changes)
{
	std::vector<const CSecurityChange*> ordered;
	ordered.reserve(changes.size());
	for (const CSecurityChange& change : changes)
	{
		const CSecurityTableSpec* spec = GetSecurityTableSpec(change.m_table);
		if (nullptr == spec || !IsValidSecurityChange(change, *spec))
		{
			return SecurityWriteResult::invalid;
		}
		ordered.push_back(&change);
	}
	std::stable_sort(ordered.begin(), ordered.end(), [](const CSecurityChange* left, const CSecurityChange* right)
	{
		return left->m_table < right->m_table;
	});
	if (ordered.empty())
	{
		return SecurityWriteResult::unchanged;
	}
	std::lock_guard<std::mutex> lock(m_security_sync_mutex);
	if (!m_security_sync_running)
	{
		return SecurityWriteResult::database_error;
	}
	db::_TyDBPtr database = CDBEngine::InstanceRef().GetDBPtr(db::em_database::mysql);
	if (nullptr == database || !database->BeginTransaction())
	{
		return SecurityWriteResult::database_error;
	}
	CSecurityTransaction transaction{ *database };
	std::string now = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch())
			.count());
	bool changed = false;
	for (const CSecurityChange* change : ordered)
	{
		SecurityWriteResult result = WriteSecurityChange(*database, *change, *GetSecurityTableSpec(change->m_table), now);
		if (SecurityWriteResult::applied == result)
		{
			changed = true;
		}
		else if (SecurityWriteResult::unchanged != result)
		{
			return result;
		}
	}
	if (!changed)
	{
		return SecurityWriteResult::unchanged;
	}
	std::unique_ptr<CSecurityCache> cache = LoadSecurityCache(*database, datetime::GetSysDateTime(datetime::precision::year_day));
	if (nullptr == cache || !database->EndTransaction())
	{
		return SecurityWriteResult::database_error;
	}
	transaction.m_active = false;
	database.reset();
	bool scanChanged = false;
	PublishSecurityCache(std::move(cache), scanChanged);
	if (scanChanged && m_market_scan_enabled)
	{
		ConfigureMarketScan(m_market_root);
	}
	return SecurityWriteResult::applied;
}

bool CHQEngine::RefreshSecurityCache(const std::string& date)
{
	std::lock_guard<std::mutex> lock(m_security_sync_mutex);
	db::_TyDBPtr database = CDBEngine::InstanceRef().GetDBPtr(db::em_database::mysql);
	std::unique_ptr<CSecurityCache> cache = nullptr != database ? LoadSecurityCache(*database, date) : nullptr;
	database.reset();
	if (nullptr == cache)
	{
		return false;
	}
	bool scanChanged = false;
	bool changed = PublishSecurityCache(std::move(cache), scanChanged);
	if (scanChanged && m_security_sync_running && m_market_scan_enabled)
	{
		ConfigureMarketScan(m_market_root);
	}
	return changed;
}

std::unique_ptr<CSecurityCache> CHQEngine::LoadSecurityCache(db::IDataBase& database, const std::string& date)
{
	std::string sql = FmtSecurityCacheSql(date);
	const db::CQueryTable& table = database.ExecQuery(sql);
	if (table.m_columns.empty())
	{
		CLogger::Write(Level::Warning, "market", "MySQL security directory refresh failed");
		return nullptr;
	}
	std::unique_ptr<CSecurityCache> cache = std::make_unique<CSecurityCache>();
	cache->m_date = date;
	std::unordered_map<market::CSecurity, std::size_t, market::CSecurityHash> positions;
	std::int64_t industryTime = 0;
	for (const auto& row : table.m_rows)
	{
		int tag = 0;
		if (14 != row.size() || !utility::to_number(db::to_string(row[0]), tag))
		{
			return nullptr;
		}
		std::string code = db::to_string(row[1]);
		std::string value = db::to_string(row[3]);
		std::int64_t updatedAt = 0;
		if (!utility::to_number(db::to_string(row[10]), updatedAt))
		{
			return nullptr;
		}
		if (4 == tag)
		{
			cache->m_scan_revision = updatedAt;
			continue;
		}
		industryTime = std::max(industryTime, updatedAt);
		if (2 == tag)
		{
			market::CSector sector;
			sector.m_type = market::SectorType::industry;
			sector.m_code = std::move(code);
			sector.m_name = std::move(value);
			sector.m_index_code = db::to_string(row[13]);
			sector.m_percent_scale = -1;
			cache->m_sectors.emplace_back(std::move(sector));
			continue;
		}
		int exchange = 0;
		if (!utility::to_number(db::to_string(row[2]), exchange) || 1 > exchange || 4 < exchange)
		{
			return nullptr;
		}
		market::CSecurity security{ code, static_cast<market::Exchange>(exchange) };
		if (!security.IsValid())
		{
			return nullptr;
		}
		if (3 == tag)
		{
			const auto mIter = positions.find(security);
			if (positions.end() != mIter)
			{
				cache->m_members[value].push_back(cache->m_security_infos[mIter->second]);
			}
			continue;
		}
		int kind = 0;
		if (1 != tag || value.empty() || !utility::to_number(db::to_string(row[4]), kind) || 1 > kind || 6 < kind ||
			!positions.emplace(security, cache->m_security_infos.size()).second)
		{
			return nullptr;
		}
		auto& info = cache->m_security_infos.emplace_back();
		info.m_security = std::move(security);
		info.m_name = std::move(value);
		info.m_kind = static_cast<market::SecurityKind>(kind);
		if (!db::to_string(row[5]).empty())
		{
			std::string status = db::to_string(row[5]);
			info.m_status = "2" == status ? "halted" : ("1" == status ? "normal" : "unknown");
			utility::to_number(db::to_string(row[6]), info.m_reference_pre_close);
			utility::to_number(db::to_string(row[7]), info.m_limit_up);
			utility::to_number(db::to_string(row[8]), info.m_limit_down);
			info.m_no_price_limit = "2" == db::to_string(row[9]);
		}
		else
		{
			info.m_status = "unknown";
		}
	}
	cache->m_rows = table.m_rows;
	for (db::_TyQueryRow& row : cache->m_rows)
	{
		row[10] = std::monostate{};
	}
	if (cache->m_security_infos.empty())
	{
		return nullptr;
	}
	for (auto& sector : cache->m_sectors)
	{
		sector.m_snapshot_time = industryTime;
		const auto mIter = cache->m_members.find(sector.m_code);
		if (cache->m_members.end() != mIter)
		{
			sector.m_member_count = static_cast<int>(mIter->second.size());
		}
	}
	return cache;
}

bool CHQEngine::PublishSecurityCache(std::unique_ptr<CSecurityCache> cache, bool& scanChanged)
{
	{
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		scanChanged = nullptr == m_security_cache || cache->m_date != m_security_cache->m_date ||
					  cache->m_scan_revision != m_security_cache->m_scan_revision;
		if (nullptr != m_security_cache && cache->m_date == m_security_cache->m_date && cache->m_rows == m_security_cache->m_rows)
		{
			lock.unlock();
			if (scanChanged)
			{
				std::unique_lock<std::shared_mutex> writeLock(m_security_cache_mutex);
				m_security_cache->m_scan_revision = cache->m_scan_revision;
			}
			return false;
		}
		scanChanged = scanChanged ||
					  !std::ranges::equal(cache->m_security_infos, m_security_cache->m_security_infos,
						  [](const market::CSecurityInfo& left, const market::CSecurityInfo& right)
		{
			return left.m_security == right.m_security && left.m_name == right.m_name && left.m_kind == right.m_kind &&
				   left.m_status == right.m_status && left.m_reference_pre_close == right.m_reference_pre_close &&
				   left.m_limit_up == right.m_limit_up && left.m_limit_down == right.m_limit_down &&
				   left.m_no_price_limit == right.m_no_price_limit;
		});
	}
	std::unordered_map<market::CSecurity, std::size_t, market::CSecurityHash> positions;
	for (std::size_t index = 0; index < cache->m_security_infos.size(); ++index)
	{
		positions.emplace(cache->m_security_infos[index].m_security, index);
	}
	m_providers.PopulateSecurityAliases(cache->m_security_infos);
	for (auto& [code, members] : cache->m_members)
	{
		for (auto& member : members)
		{
			const market::CSecurityInfo& info = cache->m_security_infos[positions.at(member.m_security)];
			member.m_pinyin_full_aliases = info.m_pinyin_full_aliases;
			member.m_pinyin_short_aliases = info.m_pinyin_short_aliases;
		}
	}
	{
		std::unique_lock<std::shared_mutex> lock(m_security_cache_mutex);
		m_security_cache.swap(cache);
		lock.unlock();
	}
	CLogger::Write(Level::Info, "market", "MySQL security directory refreshed");
	return true;
}

void CHQEngine::ConfigureMarketScan(const std::filesystem::path& root)
{
	std::vector<market::CSecurityInfo> securityInfos;
	std::string cacheDate;
	{
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		if (nullptr != m_security_cache)
		{
			securityInfos = m_security_cache->m_security_infos;
			cacheDate = m_security_cache->m_date;
		}
	}
	std::vector<market::CSecurity> securities;
	securities.reserve(securityInfos.size());
	for (const auto& info : securityInfos)
	{
		securities.push_back(info.m_security);
	}
	std::ranges::sort(securities, [](const market::CSecurity& left, const market::CSecurity& right)
	{
		return left.m_market != right.m_market ? left.m_market < right.m_market : left.m_code < right.m_code;
	});
	securities.erase(std::unique(securities.begin(), securities.end()), securities.end());
	m_providers.ConfigureScan(std::move(securities), root / "ini" / "market_sessions.txt", [this, cacheDate, securityInfos = std::move(securityInfos), referenceRoot = root / "ini"](bool hongKong, std::size_t expected, std::int64_t started, std::int64_t finished, std::vector<market::CQuote>&& quotes)
	{
		if (quotes.empty() ||
			cacheDate != datetime::GetDateTime(std::chrono::sys_time<std::chrono::milliseconds>{ std::chrono::milliseconds{ started } }, datetime::precision::year_day) ||
			cacheDate != datetime::GetDateTime(std::chrono::sys_time<std::chrono::milliseconds>{ std::chrono::milliseconds{ finished } }, datetime::precision::year_day))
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
		std::vector<market::CSecurityInfo> directory;
		std::ranges::copy_if(securityInfos, std::back_inserter(directory), [hongKong](const market::CSecurityInfo& info)
		{
			return hongKong == (market::Exchange::hkex == info.m_security.m_market);
		});
		_TyMarketSnapshot snapshot{ version, expected, started, finished, std::move(quotes), std::move(directory) };
		snapshot.m_directory_verified = VerifyReferenceDirectory(referenceRoot / (hongKong ? "market_reference_hk.txt" : "market_reference_cn.txt"), finished, hongKong, snapshot);
		std::unordered_map<market::CSecurity, std::int64_t, market::CSecurityHash> closes;
		for (const auto& info : snapshot.m_security_infos)
		{
			if (0 < info.m_reference_pre_close)
			{
				closes.emplace(info.m_security, info.m_reference_pre_close);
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
		for (const auto& info : snapshot.m_security_infos)
		{
			if ("halted" == info.m_status)
			{
				covered.emplace(info.m_security);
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

CHQRecorder::_TyScreenHistory CHQEngine::QueryScreenHistory(int days, std::int64_t sessionStart)
{
	return m_recorder.QueryScreenHistory(days, sessionStart);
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
	timer::CTimerManager::Instance().CancelAndWait(m_security_cache_timer);
	m_security_cache_timer = 0;
	timer::CTimerManager::Instance().CancelAndWait(m_industry_timer);
	m_industry_timer = 0;
	std::lock_guard<std::mutex> syncLock(m_security_sync_mutex);
	m_security_sync_running = false;
	std::unique_lock<std::shared_mutex> historyLock(m_history_lifetime_mutex);
	m_providers.Stop();
	{
		std::unique_lock<std::shared_mutex> lock(m_security_cache_mutex);
		m_security_cache.reset();
		m_industry_prices.clear();
	}
	std::lock_guard<std::mutex> lock(m_history_mutex);
	m_history_refreshes.clear();
	m_recorder.Close();
}

bool CHQEngine::Subscribe(const std::vector<market::CChannelInfo>& infos)
{
	return m_providers.Subscribe(infos);
}

bool CHQEngine::Unsubscribe(const std::vector<market::CChannelInfo>& infos)
{
	return m_providers.Unsubscribe(infos);
}

std::optional<market::CQuote> CHQEngine::QueryQuote(const market::CSecurity& security, std::uint64_t* sequence) const
{
	return m_cache.GetQuote(security, sequence);
}

std::optional<market::CQuote> CHQEngine::QueryDisplayQuote(const market::CSecurity& security) const
{
	if (auto live = QueryQuote(security))
	{
		return live;
	}
	// A restored snapshot is for display only. Never publish it into the live cache.
	std::shared_lock<std::shared_mutex> lock(m_snapshot_mutex);
	const auto& snapshot = m_snapshots[security.m_market == market::Exchange::hkex];
	if (snapshot)
	{
		for (const auto& quote : snapshot->m_quotes)
		{
			if (quote.m_security == security && quote.m_last_price > 0 && quote.m_exchange_time > 0)
			{
				auto restored = quote;
				restored.m_stale = true;
				return restored;
			}
		}
	}
	return std::nullopt;
}

std::vector<market::CIntradayPoint> CHQEngine::QueryIntraday(const market::CSecurity& security, std::int64_t begin, std::int64_t end, market::CProviderStatus& status, int days)
{
	if (market::Exchange::hkex == security.m_market)
	{
		std::shared_lock<std::shared_mutex> lock(m_history_lifetime_mutex);
		std::lock_guard<std::mutex> fetchLock(m_history_locks[std::hash<std::string>{}(security.String()) % m_history_locks.size()]);
		return m_providers.QueryIntraday(security, begin, end, status, days);
	}
	auto bars = QueryBars(security, market::Channel::bar_1m, begin, end, &status);
	if (bars.empty())
	{
		std::shared_lock<std::shared_mutex> lock(m_history_lifetime_mutex);
		return m_providers.QueryIntraday(security, begin, end, status, days);
	}
	std::vector<market::CIntradayPoint> points;
	points.reserve(bars.size());
	for (auto& bar : bars)
	{
		points.push_back({ bar.m_begin_time, bar.m_close_price, bar.m_volume, std::move(bar.m_source), bar.m_turnover });
	}
	return points;
}

std::vector<market::CBar> CHQEngine::QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime, market::CProviderStatus* queryStatus)
{

	if (0 < market::MinutePeriod(channel) || market::Channel::bar_1w == channel || market::Channel::bar_1mon == channel)
	{
		market::Channel base = 0 < market::MinutePeriod(channel) ? market::Channel::bar_1m : market::Channel::bar_1d;
		return market::AggregateBars(QueryBars(security, base, nBeginTime, nEndTime, queryStatus), channel);
	}
	std::shared_lock<std::shared_mutex> historyLock(m_history_lifetime_mutex);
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
		std::lock_guard<std::mutex> lock(m_history_mutex);
		const auto mIter = m_history_refreshes.find(key);
		return m_history_refreshes.end() != mIter && std::chrono::steady_clock::now() < mIter->second;
	};
	if (isFresh())
	{
		return m_recorder.QueryBars(security, channel, nBeginTime, nEndTime);
	}
	std::lock_guard<std::mutex> fetchLock(m_history_locks[std::hash<std::string>{}(security.String()) % m_history_locks.size()]);
	bool minutes = market::Channel::bar_1m == channel;
	std::int64_t first = minutes ? std::max<std::int64_t>(0, market::MarketDateIndex(nBeginTime) * 86400000 - 28800000) : nBeginTime;
	std::int64_t last = minutes ? market::MarketDateIndex(nEndTime) * 86400000 + 57599999 : nEndTime;
	std::vector<market::CBar> bars = m_recorder.QueryBars(security, channel, first, last);
	auto trim = [&]()
	{
		std::erase_if(bars, [&](const market::CBar& bar)
		{
			return (bar.m_begin_time < nBeginTime) || (bar.m_begin_time > nEndTime);
		});
	};
	if (isFresh())
	{
		trim();
		return bars;
	}
	std::optional<market::CQuote> quote = QueryDisplayQuote(security);
	std::int64_t tradedAt = quote && 0 < quote->m_volume ? quote->m_exchange_time : 0;
	std::int64_t fetchedAt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	std::vector<market::CBar> providerBars = m_providers.QueryBars(security, channel, first, nEndTime, queryStatus, tradedAt);
	std::set<std::int64_t> replacements;
	if (minutes && !providerBars.empty())
	{
		// A feed may fold the auction into 09:31. Replace a whole session atomically or keep its existing feed.
		std::set<std::int64_t> incomplete;
		for (const auto& saved : bars)
		{
			std::int64_t day = market::MarketDateIndex(saved.m_begin_time);
			auto date = [](const market::CBar& bar)
			{
				return market::MarketDateIndex(bar.m_begin_time);
			};
			const auto range = std::ranges::equal_range(providerBars, day, {}, date);
			if (range.empty() || (range.front().m_source == saved.m_source))
			{
				continue;
			}
			if (saved.m_completed)
			{
				incomplete.emplace(day);
				continue;
			}
			replacements.emplace(day);
			std::int64_t auction = day * 86400000 + 5400000;
			if ((range.back().m_begin_time < saved.m_begin_time) ||
				(range.front().m_begin_time > std::max(saved.m_begin_time, auction + 60000)))
			{
				incomplete.emplace(day);
			}
		}
		for (std::int64_t day : incomplete)
		{
			replacements.erase(day);
		}
		std::erase_if(providerBars, [&](const market::CBar& bar)
		{
			return incomplete.contains(market::MarketDateIndex(bar.m_begin_time));
		});
		std::erase_if(bars, [&](const market::CBar& bar)
		{
			return replacements.contains(market::MarketDateIndex(bar.m_begin_time));
		});
		if ((market::Exchange::sse == security.m_market) || (market::Exchange::szse == security.m_market))
		{
			datetime::TradingCalendar calendar;
			if (calendar.Load(m_market_root / "ini" / "system.ini"))
			{
				ConfirmMinutes(calendar, bars, providerBars, fetchedAt);
			}
		}
	}
	if (!providerBars.empty())
	{
		if (channel == market::Channel::bar_1d &&
			(security.m_market == market::Exchange::sse || security.m_market == market::Exchange::szse))
		{
			datetime::TradingCalendar calendar;
			if (calendar.Load(m_market_root / "ini" / "system.ini"))
			{
				std::optional<market::CQuote> closing;
				{
					std::shared_lock lock(m_snapshot_mutex);
					if (m_snapshots[0])
					{
						for (const auto& quote : m_snapshots[0]->m_quotes)
						{
							if (quote.m_security == security)
							{
								closing = quote;
								break;
							}
						}
					}
				}
				ConfirmHistory(calendar, bars, providerBars, closing ? &*closing : nullptr);
			}
		}
		std::map<std::int64_t, market::CBar> mergedBars;
		for (const market::CBar& bar : bars)
		{
			mergedBars.insert_or_assign(bar.m_begin_time, bar);
		}
		for (market::CBar& bar : providerBars)
		{
			const auto mIter = mergedBars.find(bar.m_begin_time);
			// Keep refresh results consistent with the recorder's completed-bar guard.
			if (mergedBars.end() != mIter)
			{
				const auto& saved = mIter->second;
				if (saved.m_completed && saved.m_end_time > saved.IntervalBegin() && saved.m_data_version &&
					(!bar.m_completed || bar.m_end_time <= bar.IntervalBegin() || bar.m_data_version < saved.m_data_version))
				{
					continue;
				}
			}
			if (!bar.m_hasTurnover && mergedBars.end() != mIter)
			{
				bar.m_turnover = mIter->second.m_turnover;
				bar.m_hasTurnover = mIter->second.m_hasTurnover;
			}
			mergedBars.insert_or_assign(bar.m_begin_time, bar);
		}
		if (!m_recorder.UpsertBars(providerBars, replacements))
		{
			CLogger::Write(Level::Error, "history", "Failed to persist bars for ", security.String());
		}
		// A second independent fetch is needed to confirm prior mainland sessions.
		else if (minutes ? std::ranges::none_of(providerBars, [](const market::CBar& bar)
		{
			return !bar.m_completed && ("cn-none-minute-v1" == bar.m_basis_version);
		})
						 : market::Channel::bar_1d != channel || 1 == providerBars.size() || (market::Exchange::sse != security.m_market && market::Exchange::szse != security.m_market) || std::all_of(providerBars.begin(), providerBars.end() - 1, [](const market::CBar& bar)
		{
			return bar.m_completed;
		}))
		{
			std::lock_guard<std::mutex> lock(m_history_mutex);
			if (1024 <= m_history_refreshes.size())
			{
				m_history_refreshes.clear();
			}
			std::int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::system_clock::now().time_since_epoch())
									 .count();
			std::chrono::seconds ttl = nEndTime < nowMs - 86400000 ? std::chrono::seconds(300) : std::chrono::seconds(5);
			m_history_refreshes.insert_or_assign(std::move(key), std::chrono::steady_clock::now() + ttl);
		}
		bars.clear();
		bars.reserve(mergedBars.size());
		for (const auto& value : mergedBars)
		{
			bars.emplace_back(value.second);
		}
	}
	trim();
	return bars;
}

std::vector<market::CSecurityInfo> CHQEngine::QuerySecurityInfos() const
{
	std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
	return nullptr == m_security_cache ? std::vector<market::CSecurityInfo>{} : m_security_cache->m_security_infos;
}

std::vector<market::CSector> CHQEngine::QuerySectors(market::SectorType type)
{
	std::vector<market::CSector> sectors;
	{
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		if (nullptr == m_security_cache || market::SectorType::industry != type)
		{
			return sectors;
		}
		sectors = m_security_cache->m_sectors;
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
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		if (nullptr == m_security_cache || market::SectorType::industry != type)
		{
			return result;
		}
		const auto vIter = std::ranges::find(m_security_cache->m_sectors, strSectorCode, &market::CSector::m_code);
		if (m_security_cache->m_sectors.end() == vIter)
		{
			return result;
		}
		result.m_sector = *vIter;
		const auto mIter = m_security_cache->m_members.find(strSectorCode);
		if (m_security_cache->m_members.end() != mIter)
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
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		if (nullptr == m_security_cache || m_security_cache->m_sectors.empty())
		{
			return;
		}
	}
	std::unordered_map<std::string, market::CSector> prices;
	for (auto& sector : m_providers.QuerySectors(market::SectorType::industry))
	{
		std::string code = sector.m_code;
		prices.emplace(std::move(code), std::move(sector));
	}
	std::unique_lock<std::shared_mutex> lock(m_security_cache_mutex);
	m_industry_prices.swap(prices);
}

market::CSector CHQEngine::PriceSector(market::CSector sector) const
{
	const std::string& indexCode = sector.m_index_code.empty() ? sector.m_code : sector.m_index_code;
	{
		std::shared_lock<std::shared_mutex> lock(m_security_cache_mutex);
		const auto mIter = m_industry_prices.find(indexCode);
		if (m_industry_prices.end() != mIter)
		{
			sector.m_change_percent = mIter->second.m_change_percent;
			sector.m_percent_scale = mIter->second.m_percent_scale;
			sector.m_snapshot_time = mIter->second.m_snapshot_time;
			return sector;
		}
	}
	std::optional<market::CQuote> quote = QueryQuote(market::CSecurity{ indexCode, market::Exchange::sse });
	if (quote.has_value() && !quote->m_stale && 0 < quote->m_last_price && 0 < quote->m_pre_close)
	{
		sector.m_change_percent = std::llround(10000.0 * static_cast<double>(quote->m_last_price - quote->m_pre_close) / static_cast<double>(quote->m_pre_close));
		sector.m_percent_scale = 2;
	}
	return sector;
}

market::CProviderStatus CHQEngine::RealtimeStatus() const
{
	return m_providers.GetStatus();
}

market::CProviderStatus CHQEngine::HistoryStatus() const
{
	return m_providers.HistoryStatus();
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
	std::lock_guard<std::mutex> lock(m_handler_mutex);
	m_quote_handler = std::move(handler);
}

void CHQEngine::SetDepthHandler(_TyDepthHandler handler)
{
	std::lock_guard<std::mutex> lock(m_handler_mutex);
	m_depth_handler = std::move(handler);
}
