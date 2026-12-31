#include "CHQRecorder.h"
#include "../common/utility.h"
#include "../database/IDataBase.h"
#include <charconv>
#include <system_error>
#include <unordered_set>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace
{
	std::string Quote(const std::string& value)
	{
		std::string result("'");
		result.reserve(value.size() + 2);
		for (char ch : value)
		{
			result.push_back(ch);
			if ('\'' == ch)
			{
				result.push_back(ch);
			}
		}
		result.push_back('\'');
		return result;
	}
} // namespace

CHQRecorder::~CHQRecorder()
{
	Close();
}

bool CHQRecorder::Exec(const std::string& strSQL)
{
	if (nullptr == m_db)
	{
		return false;
	}
	return 0 == m_db->ExecUpdate(strSQL);
}

bool CHQRecorder::Open(const std::filesystem::path& path)
{
	CDBEngine* pDBEngine = CDBEngine::InstancePtr();
	if (nullptr == pDBEngine)
	{
		return false;
	}

	std::unique_lock<std::shared_mutex> lck(m_db_mutex);
	if (m_open)
	{
		return true;
	}
	std::filesystem::create_directories(path.parent_path());
	m_db = pDBEngine->GetDBPtr(db::em_database::sqlite);
	if (nullptr == m_db)
	{
		db::CConnectParam param("", 0, "", "", path.string(), "");
		if (0 != pDBEngine->Initialize(db::em_database::sqlite, param))
		{
			return false;
		}
		m_db = pDBEngine->GetDBPtr(db::em_database::sqlite);
	}
	if (nullptr == m_db)
	{
		return false;
	}

	m_open = Exec("PRAGMA journal_mode=WAL;") &&
			 Exec("PRAGMA synchronous=NORMAL;") &&
			 Exec("CREATE TABLE IF NOT EXISTS hq_bar(symbol TEXT NOT NULL, exchange INTEGER NOT NULL, channel INTEGER NOT NULL, begin_time INTEGER NOT NULL, open INTEGER NOT NULL, high INTEGER NOT NULL, low INTEGER NOT NULL, close INTEGER NOT NULL, volume INTEGER NOT NULL, turnover INTEGER NOT NULL, has_turnover INTEGER NOT NULL, price_scale INTEGER NOT NULL, adjustment TEXT NOT NULL, source TEXT NOT NULL, end_time INTEGER NOT NULL, completed INTEGER NOT NULL, data_version TEXT NOT NULL, basis_version TEXT NOT NULL, PRIMARY KEY(symbol, exchange, channel, begin_time, adjustment));") &&
			 Exec("CREATE TABLE IF NOT EXISTS hq_screen_window(session INTEGER NOT NULL, days INTEGER NOT NULL, symbol TEXT NOT NULL, exchange INTEGER NOT NULL, high6 INTEGER NOT NULL, volume5 INTEGER NOT NULL, PRIMARY KEY(session,days,symbol,exchange)) WITHOUT ROWID;") &&
			 Exec("CREATE TABLE IF NOT EXISTS sync_state(dataset TEXT PRIMARY KEY, cursor TEXT NOT NULL, updated_at INTEGER NOT NULL);");

	if (!m_open)
	{
		m_db.reset();
	}
	return m_open;
}

void CHQRecorder::Close()
{
	std::unique_lock<std::shared_mutex> lck(m_db_mutex);
	m_db.reset();
	m_open = false;
}

bool CHQRecorder::IsOpen() const
{
	std::shared_lock<std::shared_mutex> lck(m_db_mutex);
	return m_open && (nullptr != m_db);
}

bool CHQRecorder::SaveMarketSnapshot(const CMarketSnapshot& snapshot, bool hongKong, bool complete, bool overview)
{
	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	writer.StartArray();
	writer.Uint64(snapshot.m_version);
	writer.Uint64(snapshot.m_expected);
	writer.Int64(snapshot.m_started_at);
	writer.Int64(snapshot.m_finished_at);
	writer.StartArray();
	for (const auto& info : snapshot.m_security_infos)
	{
		writer.StartArray();
		writer.String(info.m_security.m_code.c_str());
		writer.Int(static_cast<int>(info.m_security.m_market));
		writer.Int(static_cast<int>(info.m_kind));
		writer.String(info.m_status.c_str());
		if (overview)
		{
			writer.Int64(info.m_limit_up);
			writer.Int64(info.m_limit_down);
			writer.Bool(info.m_no_price_limit);
		}
		writer.String(info.m_name.c_str());
		writer.EndArray();
	}
	writer.EndArray();
	writer.StartArray();
	for (const auto& quote : snapshot.m_quotes)
	{
		writer.StartArray();
		writer.String(quote.m_security.m_code.c_str());
		writer.Int(static_cast<int>(quote.m_security.m_market));
		writer.String(quote.m_source.c_str());
		for (std::int64_t value : { quote.m_exchange_time, quote.m_receive_time, quote.m_last_price, quote.m_open_price,
				 quote.m_high_price, quote.m_low_price, quote.m_pre_close, quote.m_volume, quote.m_turnover,
				 static_cast<std::int64_t>(quote.m_price_scale) })
		{
			writer.Int64(value);
		}
		if (overview)
		{
			writer.Bool(quote.m_stale);
		}
		writer.EndArray();
	}
	writer.EndArray();
	writer.Bool(snapshot.m_directory_verified);
	writer.EndArray();
	std::string key = overview ? "market_overview_cn_v2" : (hongKong ? "market_snapshot_hk_v2" : "market_snapshot_cn_v3");
	if (complete)
	{
		key += "_complete";
	}
	std::string sql = "INSERT OR REPLACE INTO sync_state(dataset,cursor,updated_at) VALUES(" + Quote(key) + "," +
					  Quote(buffer.GetString()) + "," + std::to_string(snapshot.m_finished_at) + ");";
	std::unique_lock<std::shared_mutex> lock(m_db_mutex);
	return m_open && Exec(sql);
}

std::optional<CHQRecorder::CMarketSnapshot> CHQRecorder::LoadMarketSnapshot(bool hongKong, bool complete, bool overview)
{
	std::string payload;
	{
		std::unique_lock<std::shared_mutex> lock(m_db_mutex);
		if (!m_open)
		{
			return std::nullopt;
		}
		std::string key = overview ? "market_overview_cn_v2" : (hongKong ? "market_snapshot_hk_v2" : "market_snapshot_cn_v3");
		if (complete)
		{
			key += "_complete";
		}
		const db::CQueryTable::_TyRows& rows = m_db->ExecQuery("SELECT cursor FROM sync_state WHERE dataset=" + Quote(key) + ";").m_rows;
		if (rows.empty() || rows.front().empty())
		{
			return std::nullopt;
		}
		payload = db::to_string(rows.front().front());
	}
	rapidjson::Document data;
	data.Parse(payload.c_str());
	if (!data.IsArray() || (6 != data.Size() && 7 != data.Size()) || !data[0].IsUint64() || !data[1].IsUint64() ||
		!data[2].IsInt64() || !data[3].IsInt64() || !data[4].IsArray() || !data[5].IsArray())
	{
		return std::nullopt;
	}
	CMarketSnapshot snapshot;
	snapshot.m_version = data[0].GetUint64();
	snapshot.m_expected = data[1].GetUint64();
	snapshot.m_started_at = data[2].GetInt64();
	snapshot.m_finished_at = data[3].GetInt64();
	snapshot.m_directory_verified = 7 == data.Size() && data[6].IsTrue();
	for (const auto& row : data[4].GetArray())
	{
		if (!row.IsArray())
		{
			return std::nullopt;
		}
		const auto size = row.Size();
		const bool hasLimits = size == 7 || size == 8;
		const bool hasName = size == 5 || size == 8;
		if ((size != 3 && size != 4 && !hasLimits && !hasName) ||
			!row[0].IsString() || !row[1].IsInt() || !row[2].IsInt() ||
			(size >= 4 && !row[3].IsString()) || (hasName && !row[size - 1].IsString()) ||
			(hasLimits && (!row[4].IsInt64() || !row[5].IsInt64() || !row[6].IsBool())))
		{
			return std::nullopt;
		}
		market::CSecurityInfo info;
		info.m_security = market::CSecurity(row[0].GetString(), static_cast<market::Exchange>(row[1].GetInt()));
		info.m_kind = static_cast<market::SecurityKind>(row[2].GetInt());
		if (4 <= row.Size())
		{
			info.m_status = row[3].GetString();
		}
		if (hasName)
		{
			info.m_name = row[size - 1].GetString();
		}
		if (hasLimits)
		{
			info.m_limit_up = row[4].GetInt64();
			info.m_limit_down = row[5].GetInt64();
			info.m_no_price_limit = row[6].GetBool();
		}
		snapshot.m_security_infos.emplace_back(std::move(info));
	}
	for (const auto& row : data[5].GetArray())
	{
		if (!row.IsArray() || (13 != row.Size() && 14 != row.Size()) || !row[0].IsString() || !row[1].IsInt() || !row[2].IsString() || !row[12].IsInt() || (14 == row.Size() && !row[13].IsBool()))
		{
			return std::nullopt;
		}
		for (rapidjson::SizeType field = 3; field < 12; ++field)
		{
			if (!row[field].IsInt64())
			{
				return std::nullopt;
			}
		}
		market::CQuote quote;
		quote.m_security = market::CSecurity(row[0].GetString(), static_cast<market::Exchange>(row[1].GetInt()));
		quote.m_source = row[2].GetString();
		quote.m_exchange_time = row[3].GetInt64();
		quote.m_receive_time = row[4].GetInt64();
		quote.m_last_price = row[5].GetInt64();
		quote.m_open_price = row[6].GetInt64();
		quote.m_high_price = row[7].GetInt64();
		quote.m_low_price = row[8].GetInt64();
		quote.m_pre_close = row[9].GetInt64();
		quote.m_volume = row[10].GetInt64();
		quote.m_turnover = row[11].GetInt64();
		quote.m_price_scale = row[12].GetInt();
		quote.m_stale = 14 == row.Size() && row[13].GetBool();
		snapshot.m_quotes.emplace_back(std::move(quote));
	}
	return snapshot;
}

bool CHQRecorder::UpsertBars(const std::vector<market::CBar>& bars, const std::set<std::int64_t>& replacements)
{
	std::unique_lock<std::shared_mutex> lck(m_db_mutex);
	if (!m_open || (nullptr == m_db))
	{
		return false;
	}

	if (!m_db->BeginTransaction())
	{
		return false;
	}
	for (std::int64_t day : replacements)
	{
		std::int64_t start = day * 86400000 - 28800000;
		if (bars.empty() || !Exec("DELETE FROM hq_bar WHERE symbol=" + Quote(bars.front().m_security.m_code) +
								  " AND exchange=" + std::to_string(static_cast<int>(bars.front().m_security.m_market)) +
								  " AND channel=" + std::to_string(static_cast<int>(market::Channel::bar_1m)) +
								  " AND completed=0 AND adjustment IN ('','none') AND begin_time BETWEEN " + std::to_string(start) + " AND " + std::to_string(start + 86399999)))
		{
			m_db->RollBackTransaction();
			return false;
		}
	}
	bool bOk = true;
	for (const market::CBar& bar : bars)
	{
		std::string sql = "INSERT INTO hq_bar(symbol,exchange,channel,begin_time,open,high,low,close,volume,turnover,price_scale,adjustment,source,end_time,completed,data_version,basis_version,has_turnover) VALUES(" +
						  Quote(bar.m_security.m_code) + "," + std::to_string(static_cast<int>(bar.m_security.m_market)) + "," +
						  std::to_string(static_cast<int>(bar.m_channel)) + "," + std::to_string(bar.m_begin_time) + "," +
						  std::to_string(bar.m_open_price) + "," + std::to_string(bar.m_high_price) + "," +
						  std::to_string(bar.m_low_price) + "," + std::to_string(bar.m_close_price) + "," +
						  std::to_string(bar.m_volume) + "," + std::to_string(bar.m_turnover) + "," +
						  std::to_string(bar.m_price_scale) + "," + Quote(bar.m_adjustment) + "," + Quote(bar.m_source) + "," +
						  std::to_string(bar.m_end_time) + "," + std::to_string(bar.m_completed) + "," +
						  Quote(std::to_string(bar.m_data_version)) + "," + Quote(bar.m_basis_version) + "," + std::to_string(bar.m_hasTurnover) +
						  ") ON CONFLICT(symbol,exchange,channel,begin_time,adjustment) DO UPDATE SET open=excluded.open,high=excluded.high,low=excluded.low,close=excluded.close,volume=excluded.volume,has_turnover=MAX(hq_bar.has_turnover,excluded.has_turnover),turnover=" +
						  (bar.m_hasTurnover ? "excluded.turnover" : "hq_bar.turnover") + ",price_scale=excluded.price_scale,source=excluded.source,end_time=excluded.end_time,completed=excluded.completed,data_version=excluded.data_version,basis_version=excluded.basis_version"
																						  " WHERE hq_bar.completed=0 OR (hq_bar.end_time<=hq_bar.begin_time AND hq_bar.basis_version<>'cn-none-minute-v1') OR hq_bar.data_version='0'"
																						  " OR (excluded.completed=1 AND (excluded.end_time>excluded.begin_time OR excluded.basis_version='cn-none-minute-v1') AND excluded.data_version<>'0'"
																						  " AND (length(excluded.data_version)>length(hq_bar.data_version) OR"
																						  " (length(excluded.data_version)=length(hq_bar.data_version) AND excluded.data_version>=hq_bar.data_version)))";
		if (!Exec(sql))
		{
			bOk = false;
			break;
		}
	}

	if (bOk && m_db->EndTransaction())
	{
		return true;
	}
	m_db->RollBackTransaction();
	return false;
}

std::vector<market::CBar> CHQRecorder::QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime)
{
	std::string sql = "SELECT begin_time,open,high,low,close,volume,turnover,price_scale,adjustment,source,end_time,completed,data_version,basis_version,has_turnover FROM hq_bar WHERE symbol=" +
					  Quote(security.m_code) + " AND exchange=" + std::to_string(static_cast<int>(security.m_market)) +
					  " AND channel=" + std::to_string(static_cast<int>(channel)) + " AND adjustment IN ('','none') AND begin_time BETWEEN " +
					  std::to_string(nBeginTime) + " AND " + std::to_string(nEndTime);
	sql += " ORDER BY begin_time, adjustment DESC";

	std::vector<market::CBar> result;
	std::unique_lock<std::shared_mutex> lck(m_db_mutex);
	if (!m_open || (nullptr == m_db))
	{
		return result;
	}
	const db::CQueryTable::_TyRows& rows = m_db->ExecQuery(sql).m_rows;
	result.reserve(rows.size());
	for (const auto& row : rows)
	{
		if (15 != row.size())
		{
			continue;
		}

		market::CBar bar;
		bar.m_security = security;
		bar.m_channel = channel;
		if (!utility::to_number(db::to_string(row[0]), bar.m_begin_time) || !utility::to_number(db::to_string(row[1]), bar.m_open_price) ||
			!utility::to_number(db::to_string(row[2]), bar.m_high_price) || !utility::to_number(db::to_string(row[3]), bar.m_low_price) ||
			!utility::to_number(db::to_string(row[4]), bar.m_close_price) || !utility::to_number(db::to_string(row[5]), bar.m_volume) ||
			!utility::to_number(db::to_string(row[6]), bar.m_turnover) || !utility::to_number(db::to_string(row[7]), bar.m_price_scale))
		{
			continue;
		}
		int completed = 0;
		if (!utility::to_number(db::to_string(row[10]), bar.m_end_time) ||
			!utility::to_number(db::to_string(row[11]), completed) ||
			!utility::to_number(db::to_string(row[12]), bar.m_data_version))
		{
			continue;
		}
		bar.m_hasTurnover = "1" == db::to_string(row[14]);
		bar.m_completed = 0 != completed;
		bar.m_basis_version = db::to_string(row[13]);
		bar.m_adjustment = db::to_string(row[8]);
		bar.m_source = db::to_string(row[9]);
		if (result.empty() || result.back().m_begin_time != bar.m_begin_time)
		{
			result.emplace_back(std::move(bar));
		}
	}
	return result;
}

CHQRecorder::_TyScreenHistory CHQRecorder::QueryScreenHistory(int days, std::int64_t sessionStart)
{
	if (0 >= days || 60 < days || 0 >= sessionStart)
	{
		return {};
	}

	std::string sql =
		"WITH unadjusted AS (SELECT symbol,exchange,begin_time,high,volume,price_scale,source,"
		" ROW_NUMBER() OVER (PARTITION BY symbol,exchange,begin_time ORDER BY adjustment DESC) AS revision"
		" FROM hq_bar WHERE channel=5 AND exchange IN (1,2) AND adjustment IN ('','none') AND completed=1"
		" AND begin_time>= " +
		std::to_string(sessionStart - 86400000LL * (3 * (std::max)(days, 5) + 14)) +
		" AND begin_time<" + std::to_string(sessionStart) + " AND end_time>begin_time AND end_time<=" + std::to_string(sessionStart) +
		"), ranked AS (SELECT *, ROW_NUMBER() OVER (PARTITION BY symbol,exchange ORDER BY begin_time DESC) AS day"
		" FROM unadjusted WHERE revision=1)"
		" SELECT symbol,exchange,"
		" MAX(CASE WHEN day<=" +
		std::to_string(days) +
		" AND high>0 THEN high * CASE price_scale WHEN 0 THEN 1000000 WHEN 1 THEN 100000 WHEN 2 THEN 10000"
		" WHEN 3 THEN 1000 WHEN 4 THEN 100 WHEN 5 THEN 10 WHEN 6 THEN 1 END END),"
		" COUNT(CASE WHEN day<=" +
		std::to_string(days) + " AND high>0 AND price_scale BETWEEN 0 AND 6 THEN 1 END),"
							   " AVG(CASE WHEN day<=5 AND volume>0 THEN volume END),"
							   " COUNT(CASE WHEN day<=5 AND volume>0 THEN 1 END)"
							   " FROM ranked WHERE day<=" +
		std::to_string((std::max)(days, 5)) + " GROUP BY symbol,exchange"
											  " UNION ALL SELECT symbol,exchange,high6,days,volume5/5.0,CASE WHEN volume5>0 THEN 5 ELSE 0 END"
											  " FROM hq_screen_window WHERE days=" +
		std::to_string(days) +
		" AND session=CAST(strftime('%Y%m%d'," + std::to_string(sessionStart / 1000) +
		",'unixepoch','+8 hours') AS INTEGER) AND high6>0 AND exchange IN (1,2)";

	_TyScreenHistory result;
	std::unique_lock<std::shared_mutex> lock(m_db_mutex);
	if (!m_open || (nullptr == m_db))
	{
		return result;
	}
	for (const auto& row : m_db->ExecQuery(sql).m_rows)
	{
		if (6 != row.size())
		{
			continue;
		}
		int exchange = 0;
		int coverage = 0;
		CScreenHistory entry;
		if (!utility::to_number(db::to_string(row[1]), exchange) ||
			!utility::to_number(db::to_string(row[2]), entry.m_high) ||
			!utility::to_number(db::to_string(row[3]), coverage) || days != coverage)
		{
			continue;
		}
		double average = 0;
		if ("5" == db::to_string(row[5]) && utility::to_number(db::to_string(row[4]), average) && 0 < average)
		{
			entry.m_average_volume = average;
		}
		result.insert_or_assign(market::FmtSecurityString(db::to_string(row[0]), static_cast<market::Exchange>(exchange)), std::move(entry));
	}
	return result;
}
