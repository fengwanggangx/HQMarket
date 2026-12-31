#ifndef __CNETPOOL_H__
#define __CNETPOOL_H__

#include <atomic>
#include <unordered_map>
#include <mutex>
#include <cstdint>
#include <shared_mutex>
#include <memory>
#include <vector>
#include <string>
#include <utility>
#include "../common/ISingleton.h"
#include "CNet.h"
#include "event2/bufferevent.h"
#include "common_net.h"

namespace net
{
	enum class RecvFrameResult
	{
		Ok,
		ConnectionNotFound,
		ProtocolError
	};

	struct CNetInfo;
	class CNetPool final : public ISingleton<CNetPool>
	{
		DECLARE_SINGLE_DFAULT(CNetPool)

	public:
		std::size_t Count() const;
		static std::uint64_t QueueOverflows();

		_TyConnectionId GetConnectionId(struct bufferevent* pEvent) const;
		std::pair<RecvFrameResult, std::vector<std::string>> GetRecvFrames(_TyConnectionId id, struct bufferevent* pEvent, const char* data, std::size_t nLength);

		net::_TyConnectionId CloseAConnection(_TyConnectionId id);
		net::_TyConnectionId CloseAConnection(struct bufferevent* pEvent);
		void CloseByEventBase(struct event_base* pBase);

		bool Send(_TyConnectionId id, const char* data, size_t nLength);
		bool SendRequest(net::_TyConnectionId id, const CRequest& request);

		struct bufferevent* RegisterConnect(evutil_socket_t fd, struct event_base* pNet, struct sockaddr* pAddr, int nLength, bufferevent_data_cb readcb, bufferevent_data_cb writecb, bufferevent_event_cb eventcb, void* cbarg);

		_TyConnectionId RegisterAConnection(struct bufferevent* pEvent);
		struct bufferevent* RegisterAConnection(evutil_socket_t fd, struct bufferevent* pEvent, struct sockaddr_storage* pAddr);

	private:
		bool CloseAConnection(CNetInfo& info, bool bDeferFree);
		_TyConnectionId RegisterAConnection(evutil_socket_t fd, struct bufferevent* pEvent, struct sockaddr* pAddr);

		bool Send(struct bufferevent* pEvent, const char* data, size_t nLength);

	private:
		mutable std::shared_mutex m_pool_mutex;
		std::atomic<std::int64_t> m_next_id{ 1 };
		std::unordered_map<_TyConnectionId, std::unique_ptr<CNetInfo>> m_pool;
		std::unordered_map<struct bufferevent*, _TyConnectionId> m_event_ids;
	};
} // namespace net
#endif
