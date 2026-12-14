// Offline boundaries: the real center, service, engine, cache and SQLite recorder are linked.
// No TCP connections, Python interpreter or external market data are started by this executable.
#include "HQTestBoundaries.h"
#include "../../network/CHttpServer.h"
#include "../../network/CNetPool.h"
#include "../../network/CNetTools.h"
#include "../../provider/CMooTdxProvider.h"
#include "../../provider/CAkShareProvider.h"
#include "../../python/CPythonRuntime.h"
#include <utility>

namespace hqtest
{
	CBoundaryState& State()
	{
		static CBoundaryState state;
		return state;
	}
} // namespace hqtest

namespace net
{
	CNet::CNet() = default;
	CNet::~CNet() = default;
	CHttpServer::CHttpServer(int nPort) : m_port(nPort)
	{
	}
	CHttpServer::~CHttpServer() = default;
	void CHttpServer::RegisterHandler(HttpMethod, const std::string&, _TyHandler&& handler)
	{
		CHttpRequest request;
		hqtest::State().m_http_response = handler(request);
	}
	struct CNetInfo
	{
	};
	CNetPool::CNetPool() = default;
	CNetPool::~CNetPool() = default;
	std::size_t CNetPool::Count() const
	{
		return 123;
	}
	_TyConnectionId CNetPool::CloseAConnection(_TyConnectionId id)
	{
		hqtest::State().m_closed.emplace(id);
		return id;
	}
	std::uint64_t CNetPool::QueueOverflows()
	{
		return 0;
	}
	bool CNetPool::Send(_TyConnectionId id, const char* data, std::size_t length)
	{
		CRequest req;
		return length > sizeof(std::uint32_t) &&
			   req.Deserialize(std::string(data + sizeof(std::uint32_t), length - sizeof(std::uint32_t))) && net::SendRequest(id, req);
	}
	bool SendRequest(_TyConnectionId id, const CRequest& req)
	{
		if (hqtest::State().m_failed_connection == id)
		{
			return false;
		}
		hqtest::State().m_sent.emplace_back(id, req);
		return true;
	}
	void SetError(CRequest& req, int code, const std::string& message)
	{
		req.SetErrorInfo(code, message);
	}
	void SetError(CRequest& response, const CRequest& req, int code, const std::string& message)
	{
		response = CRequest();
		response.SetId(req.GetId());
		response.SetType(req.GetType());
		response.SetErrorInfo(code, message);
	}
	void SendError(_TyConnectionId id, const CRequest& req, int code, const std::string& message)
	{
		CRequest response;
		SetError(response, req, code, message);
		SendRequest(id, response);
	}
	std::string CHttpRequest::GetQuery(const std::string& name) const
	{
		const auto mIter = hqtest::State().m_query.find(name);
		return hqtest::State().m_query.end() == mIter ? std::string() : mIter->second;
	}
	CNetEvent::CNetEvent(em_event event) : m_event(event)
	{
	}
	CNetEvent::CNetEvent(em_event event, _TyConnectionId id) : m_event(event), m_connection_id(id)
	{
	}
	CNetEvent::~CNetEvent() = default;
	CNetEvent::CNetEvent(CNetEvent&&) noexcept = default;
	CNetEvent& CNetEvent::operator=(CNetEvent&&) noexcept = default;
} // namespace net

CPythonRuntime::~CPythonRuntime() = default;
bool CPythonRuntime::IsInitialized() const
{
	return true;
}

namespace provider
{
	CMooTdxProvider::~CMooTdxProvider()
	{
		Stop();
	}
	const char* CMooTdxProvider::Name() const
	{
		return "offline-realtime";
	}
	bool CMooTdxProvider::Initialize()
	{
		return true;
	}
	bool CMooTdxProvider::Subscribe(const std::vector<market::CChannelInfo>& infos)
	{
		++hqtest::State().m_subscribe_calls;
		for (const auto& info : infos)
		{
			hqtest::State().m_subscriptions.emplace(info.String());
		}
		return true;
	}
	bool CMooTdxProvider::Unsubscribe(const std::vector<market::CChannelInfo>& infos)
	{
		++hqtest::State().m_unsubscribe_calls;
		for (const auto& info : infos)
		{
			hqtest::State().m_subscriptions.erase(info.String());
		}
		return true;
	}
	std::vector<market::CBar> CMooTdxProvider::QueryBars(const market::CSecurity&, market::Channel, std::int64_t, std::int64_t)
	{
		return {};
	}
	market::CProviderStatus CMooTdxProvider::GetStatus() const
	{
		return { true, "offline" };
	}
	void CMooTdxProvider::SetQuoteHandler(_TyQuoteHandler handler)
	{
		hqtest::State().m_quote_handler = std::move(handler);
	}
	void CMooTdxProvider::SetDepthHandler(_TyDepthHandler handler)
	{
		hqtest::State().m_depth_handler = std::move(handler);
	}
	void CMooTdxProvider::Stop()
	{
		hqtest::State().m_quote_handler = {};
		hqtest::State().m_depth_handler = {};
	}
	CAkShareProvider::~CAkShareProvider()
	{
		Stop();
	}
	const char* CAkShareProvider::Name() const
	{
		return "offline-history";
	}
	bool CAkShareProvider::Initialize()
	{
		return true;
	}
	void CAkShareProvider::PopulateSecurityAliases(std::vector<market::CSecurityInfo>&)
	{
	}

	bool CAkShareProvider::RefreshSecurityInfos(bool)
	{
		return true;
	}
	bool CAkShareProvider::Subscribe(const std::vector<market::CChannelInfo>&)
	{
		return false;
	}
	bool CAkShareProvider::Unsubscribe(const std::vector<market::CChannelInfo>&)
	{
		return false;
	}
	std::vector<market::CBar> CAkShareProvider::QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t begin, std::int64_t end, market::CProviderStatus* status)
	{
		++hqtest::State().m_historyCalls;
		if ("600000" == security.m_code)
		{
			if (nullptr != status)
			{
				*status = { false, "offline fixture failure" };
			}
			return {};
		}
		if ("600999" == security.m_code)
		{
			market::CBar bar;
			bar.m_security = security;
			bar.m_channel = channel;
			bar.m_begin_time = 1767916800000; // 2026-01-09 UTC
			bar.m_open_price = bar.m_low_price = 10000;
			bar.m_close_price = bar.m_high_price = 12000;
			bar.m_volume = 1234;
			bar.m_source = "tencent";
			auto next = bar;
			next.m_begin_time += 3 * 86400000;
			return { bar, next };
		}
		if (begin > 1700000000000 || end < 1700000000000)
		{
			return {};
		}
		market::CBar bar;
		bar.m_security = security;
		bar.m_channel = channel;
		bar.m_begin_time = 1700000000000;
		bar.m_close_price = 123450;
		bar.m_source = "akshare";
		return { bar };
	}
	market::CProviderStatus CAkShareProvider::GetStatus() const
	{
		return { true, "offline" };
	}
	void CAkShareProvider::SetQuoteHandler(_TyQuoteHandler)
	{
	}
	void CAkShareProvider::SetDepthHandler(_TyDepthHandler)
	{
	}
	void CAkShareProvider::Stop()
	{
	}
	std::vector<market::CSecurityInfo> CAkShareProvider::QuerySecurityInfos() const
	{
		market::CSecurityInfo info;
		info.m_security = { "600519", market::Exchange::sse };
		info.m_name = "Sample \"name\" \\ exchange";
		return { info };
	}
	std::vector<market::CSector> CAkShareProvider::QuerySectors(market::SectorType)
	{
		return {};
	}
	market::CSectorConstituents CAkShareProvider::QuerySectorConstituents(market::SectorType, const std::string&)
	{
		return {};
	}
} // namespace provider
