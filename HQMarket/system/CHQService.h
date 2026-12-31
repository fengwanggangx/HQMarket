#include "../common/datetime.h"
#ifndef HQMARKET_SYSTEM_CHQSERVICE_H
#define HQMARKET_SYSTEM_CHQSERVICE_H

#include "../quote/CHQEngine.h"
#include "../request/request.h"
#include "CSubscriptionMgr.h"
#include <mutex>
#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

class CPythonRuntime;

class CHQService final
{
	friend class CHQRoutingTests;

public:
	using _TyQuoteHandler = CHQEngine::_TyQuoteHandler;
	using _TyDepthHandler = CHQEngine::_TyDepthHandler;
	using _TyBroadcastHandler = std::function<void(const std::vector<net::_TyConnectionId>&, const CRequest&)>;
	using _TyReplyHandler = std::function<bool(net::_TyConnectionId, const CRequest&)>;

	explicit CHQService(CPythonRuntime* pPythonRuntime);
	~CHQService();
	CHQService(const CHQService& arg) = delete;
	CHQService& operator=(const CHQService& arg) = delete;

	void Stop();
	bool Initialize(const std::filesystem::path& root, const std::filesystem::path& sqlitePath, bool marketScanEnabled);
	bool OnRequest(const CRequest& req);
	void HandleClientDisconnected(net::_TyConnectionId id);

	void OnDepth(market::CDepth&& depth);
	void OnQuote(const market::CQuote& quote, std::uint64_t nSequence);

	void SetReplyHandler(_TyReplyHandler&& handler);
	void SetBroadcastHandler(_TyBroadcastHandler&& handler);
	void SetQuoteHandler(_TyQuoteHandler&& handler);
	void SetDepthHandler(_TyDepthHandler&& handler);

	std::string HealthJson() const;
	std::string SecurityInfosJson() const;
	std::string MetricsText(std::size_t nClients) const;
	std::string QuoteJson(const std::string& strSecurity) const;
	std::string MarketOverviewJson() const;
	std::string MarketSnapshotJson(std::uint64_t version, std::size_t offset, std::size_t limit, const std::string& board, const std::string& scope, bool allowPartial, _TyMarketSnapshotPage* page = nullptr) const;
	std::string BarsJson(const std::string& strSecurity, const std::string& strChannel, const std::string& strBeginTime, const std::string& strEndTime, int& status, std::optional<std::pair<std::int64_t, std::int64_t>>& returnedRange);

private:
	struct CBarFeed
	{
		market::CChannelInfo m_info;
		std::uint64_t m_generation{ 0 };
		std::int64_t m_next_poll{ 0 };
		std::string m_last_update;
		std::string m_last_close;
	};

	void PollBars(std::stop_token stop);
	void UpdateBarFeeds(const std::vector<market::CChannelInfo>& changes, bool subscribe);
	void PublishBar(const market::CBar& bar, std::uint64_t generation);

	bool HandleScreen(net::_TyConnectionId id, const CRequest& req);
	bool HandleQuery(net::_TyConnectionId id, const CRequest& req);
	bool HandleSubscription(net::_TyConnectionId id, const CRequest& req);
	bool SendResponse(net::_TyConnectionId id, const CRequest& req) const;
	void SendError(net::_TyConnectionId id, const CRequest& req, int code, const std::string& message) const;

	CHQEngine m_engine;
	std::mutex m_screen_mutex;
	// Sending can synchronously report a disconnect back to this service.
	std::recursive_mutex m_subscriptions_mutex;
	CSubscriptionMgr m_subscriptions;
	std::vector<CBarFeed> m_bar_feeds;
	std::uint64_t m_bar_generation{ 0 };
	std::uint64_t m_bar_sequence{ 0 };
	std::uint64_t m_bar_timer{ 0 };
	datetime::TradingCalendar m_bar_calendar;
	std::atomic_uint64_t m_depth_sequence{ 0 };
	mutable std::mutex m_reply_mutex;
	_TyReplyHandler m_handler_reply;
	_TyBroadcastHandler m_broadcastHandler;
	CPythonRuntime* m_python_runtime{ nullptr }; // Borrowed from BootLoader; providers stop before Python finalizes.
};

#endif
