#ifndef __CHQ_BROKER_H__
#define __CHQ_BROKER_H__

#include "CHQCache.h"
#include "CHQRecorder.h"
#include "../provider/CHQProviderManager.h"
#include <array>
#include <chrono>
#include <thread>
#include <mutex>
#include <map>
#include <string>
#include <unordered_map>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

namespace db
{
	class IDataBase;
}

struct CSecurityCache;

class CHQEngine final
{
public:
	using _TyQuoteHandler = std::function<void(const market::CQuote&, std::uint64_t)>;
	using _TyDepthHandler = std::function<void(market::CDepth&&)>;

	using _TyMarketSnapshot = CHQRecorder::CMarketSnapshot;

	struct CMarketOverview
	{
		std::uint64_t m_version{ 0 };
		std::int64_t m_snapshot_time{ 0 };
		std::size_t m_expected{ 0 };
		std::size_t m_valid{ 0 };
		std::size_t m_halted{ 0 };
		std::size_t m_rising{ 0 };
		std::size_t m_falling{ 0 };
		std::size_t m_flat{ 0 };
		std::size_t m_limit_up{ 0 };
		std::size_t m_limit_down{ 0 };
		std::int64_t m_turnover_cents{ 0 };
		std::array<std::size_t, 13> m_distribution{};
		bool m_complete{ false };
		bool m_limits_available{ true };
	};

	static CMarketOverview BuildMarketOverview(const _TyMarketSnapshot& snapshot);
	std::optional<CMarketOverview> QueryMarketOverview(std::int64_t now) const;

	enum class SecurityTable
	{
		security,
		daily_status,
		industry_membership
	};

	enum class SecurityWriteResult
	{
		applied,
		unchanged,
		conflict,
		invalid,
		database_error
	};

	using _TySecurityFields = std::map<std::string, std::optional<std::string>>;

	// Map values use MySQL's canonical text form. nullopt represents SQL NULL.
	struct CSecurityChange
	{
		SecurityTable m_table{ SecurityTable::security };
		bool m_insert{ false };
		_TySecurityFields m_key;
		_TySecurityFields m_expected;
		_TySecurityFields m_values;
	};

	SecurityWriteResult ApplySecurityChanges(const std::vector<CSecurityChange>& changes);

	CHQEngine();
	~CHQEngine();
	bool Initialize(const std::filesystem::path& root, const std::filesystem::path& sqlitePath, bool marketScanEnabled);
	void Stop();
	bool Subscribe(const std::vector<market::CChannelInfo>& infos);
	bool Unsubscribe(const std::vector<market::CChannelInfo>& infos);
	std::optional<market::CQuote> QueryQuote(const market::CSecurity& security, std::uint64_t* sequence = nullptr) const;
	std::optional<market::CQuote> QueryDisplayQuote(const market::CSecurity& security) const;
	std::vector<market::CIntradayPoint> QueryIntraday(const market::CSecurity& security, std::int64_t begin, std::int64_t end, market::CProviderStatus& status, int days = 0);
	std::vector<market::CBar> QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime, market::CProviderStatus* queryStatus = nullptr);
	std::vector<market::CSecurityInfo> QuerySecurityInfos() const;
	CHQRecorder::_TyScreenHistory QueryScreenHistory(int days, std::int64_t sessionStart);
	std::optional<_TyMarketSnapshot> QueryMarketSnapshot(std::uint64_t version, bool hongKong, bool complete = false) const;
	std::vector<market::CSector> QuerySectors(market::SectorType type);
	market::CSectorConstituents QuerySectorConstituents(market::SectorType type, const std::string& strSectorCode);
	market::CProviderStatus RealtimeStatus() const;
	market::CProviderStatus HistoryStatus() const;
	bool IsRecorderOpen() const;
	std::size_t QuoteCount() const;
	std::string MarketMetrics() const;
	void SetQuoteHandler(_TyQuoteHandler handler);
	void SetDepthHandler(_TyDepthHandler handler);

private:
	void ConfigureMarketScan(const std::filesystem::path& root);

	void RefreshIndustryPrices();
	std::unique_ptr<CSecurityCache> LoadSecurityCache(db::IDataBase& database, const std::string& date);
	bool PublishSecurityCache(std::unique_ptr<CSecurityCache> cache, bool& scanChanged);
	std::mutex m_security_sync_mutex;
	std::filesystem::path m_market_root;
	bool m_security_sync_running{ false };
	bool m_market_scan_enabled{ false };
	bool RefreshSecurityCache(const std::string& date);
	market::CSector PriceSector(market::CSector sector) const;

	mutable std::shared_mutex m_security_cache_mutex;
	std::unique_ptr<CSecurityCache> m_security_cache;
	std::unordered_map<std::string, market::CSector> m_industry_prices;

	std::uint64_t m_security_cache_timer{ 0 };
	std::uint64_t m_industry_timer{ 0 };
	provider::CHQProviderManager m_providers;
	CHQCache m_cache;
	CHQRecorder m_recorder;
	mutable std::shared_mutex m_snapshot_mutex;
	std::array<std::optional<_TyMarketSnapshot>, 2> m_snapshots;
	std::array<std::optional<_TyMarketSnapshot>, 2> m_previous_snapshots;
	std::array<std::optional<_TyMarketSnapshot>, 2> m_complete_snapshots;
	std::optional<CMarketOverview> m_market_overview;
	std::optional<CMarketOverview> m_complete_market_overview;
	std::mutex m_history_mutex;
	std::shared_mutex m_history_lifetime_mutex;
	std::array<std::mutex, 64> m_history_locks;
	std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_history_refreshes;
	mutable std::mutex m_handler_mutex;
	_TyQuoteHandler m_quote_handler;
	_TyDepthHandler m_depth_handler;
};

#endif
