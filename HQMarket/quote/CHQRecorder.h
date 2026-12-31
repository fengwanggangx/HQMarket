#pragma once

#include "../database/CDBEngine.h"
#include "MarketTypes.h"
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

class CHQRecorder final
{
public:
	struct CMarketSnapshot
	{
		std::uint64_t m_version{ 0 };
		std::size_t m_expected{ 0 };
		std::int64_t m_started_at{ 0 };
		std::int64_t m_finished_at{ 0 };
		std::vector<market::CQuote> m_quotes;
		std::vector<market::CSecurityInfo> m_security_infos;
		bool m_directory_verified{ false };
	};

	struct CScreenHistory
	{
		std::int64_t m_high{ 0 };
		std::optional<double> m_average_volume;
	};
	using _TyScreenHistory = std::unordered_map<std::string, CScreenHistory>;

	CHQRecorder() = default;
	~CHQRecorder();
	bool Open(const std::filesystem::path& path);
	void Close();
	bool UpsertBars(const std::vector<market::CBar>& bars, const std::set<std::int64_t>& replacements = {});
	std::vector<market::CBar> QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime);
	bool IsOpen() const;
	_TyScreenHistory QueryScreenHistory(int days, std::int64_t sessionStart);
	bool SaveMarketSnapshot(const CMarketSnapshot& snapshot, bool hongKong = false, bool complete = false, bool overview = false);
	std::optional<CMarketSnapshot> LoadMarketSnapshot(bool hongKong = false, bool complete = false, bool overview = false);

private:
	bool Exec(const std::string& strSQL);

private:
	mutable std::shared_mutex m_db_mutex;
	db::_TyDBPtr m_db;
	bool m_open{ false };
};
