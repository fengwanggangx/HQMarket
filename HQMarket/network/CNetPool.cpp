#include "../log/CLogger.h"
#include "CNetPool.h"
#include <iostream>
#include <atomic>
#include "common_net.h"
#include "event2/event.h"
#include <event2/buffer.h>
#include <string.h>
#include <utility>
#include <vector>
#include "CFrameBuffer.h"
#include "../request/request.h"
namespace net
{
	namespace
	{
		constexpr std::size_t MaxQueuedBytes = 16 * 1024 * 1024;
		std::atomic<std::uint64_t> queueOverflows{ 0 };

		void ReleaseBufferEvent(struct bufferevent* pEvent)
		{
			if (nullptr == pEvent)
			{
				return;
			}
			bufferevent_disable(pEvent, EV_READ | EV_WRITE);
			evbuffer_drain(bufferevent_get_input(pEvent), -1);
			evbuffer_drain(bufferevent_get_output(pEvent), -1);
			bufferevent_free(pEvent);
		}

		void DeferredRelease_Callback(evutil_socket_t, short, void* pArg)
		{
			ReleaseBufferEvent(static_cast<struct bufferevent*>(pArg));
		}
	} // namespace

	std::uint64_t CNetPool::QueueOverflows()
	{
		return queueOverflows.load(std::memory_order_relaxed);
	}

	struct CNetInfo
	{
		_TyConnectionId m_id{ -1 };
		evutil_socket_t m_fd{ -1 };

		int m_port{ -1 };
		std::string m_address;
		struct sockaddr_storage m_addr{ 0 };
		struct bufferevent* m_event{ nullptr };

		CFrameBuffer m_frames;

		void Empty()
		{
			m_id = -1;
			m_fd = -1;
			if (nullptr != m_event)
			{
				ReleaseBufferEvent(m_event);
				m_event = nullptr;
			}

			m_port = -1;
			m_address.clear();
			memset(&m_addr, 0, sizeof(m_addr));

			m_frames.Reset();
		}

		~CNetInfo()
		{
			Empty();
		}
	};

	CNetPool::CNetPool()
	{
	}

	CNetPool::~CNetPool()
	{
	}

	_TyConnectionId CNetPool::GetConnectionId(struct bufferevent* pEvent) const
	{
		if (nullptr == pEvent)
		{
			return -1;
		}
		std::shared_lock<std::shared_mutex> lock(m_pool_mutex);
		const auto mIter = m_event_ids.find(pEvent);
		return m_event_ids.end() == mIter ? -1 : mIter->second;
	}

	_TyConnectionId CNetPool::RegisterAConnection(evutil_socket_t fd, struct bufferevent* pEvent, struct sockaddr* pAddr)
	{
		if ((nullptr == pAddr) || (nullptr == pEvent))
		{
			return -1;
		}

		_TyConnectionId id = m_next_id.fetch_add(1, std::memory_order_relaxed);
		std::unique_ptr<CNetInfo> pInfo = std::make_unique<CNetInfo>();
		pInfo->m_id = id;
		pInfo->m_fd = fd;
		pInfo->m_event = pEvent;
		SockAddrSafeCopy(pInfo->m_addr, *pAddr);
		ParseSockAddr(pInfo->m_address, pInfo->m_port, *pAddr);

		std::unique_lock<std::shared_mutex> lock(m_pool_mutex);
		m_pool.emplace(id, std::move(pInfo));
		m_event_ids.insert_or_assign(pEvent, id);
		return id;
	}

	_TyConnectionId CNetPool::RegisterAConnection(struct bufferevent* pEvent)
	{
		if (nullptr == pEvent)
		{
			return -1;
		}
		evutil_socket_t fd = bufferevent_getfd(pEvent);

		sockaddr_storage addr{};
		ev_socklen_t nLen = sizeof(addr);
		if (0 != getpeername(fd, reinterpret_cast<sockaddr*>(&addr), &nLen))
		{
			return -1;
		}

		if (nullptr == RegisterAConnection(fd, pEvent, &addr))
		{
			return -1;
		}
		return GetConnectionId(pEvent);
	}

	struct bufferevent* CNetPool::RegisterAConnection(evutil_socket_t fd, struct bufferevent* pEvent, struct sockaddr_storage* pAddr)
	{
		if ((nullptr == pAddr) || (nullptr == pEvent))
		{
			return nullptr;
		}

		_TyConnectionId id = m_next_id.fetch_add(1, std::memory_order_relaxed);
		std::unique_ptr<CNetInfo> pInfo = std::make_unique<CNetInfo>();
		pInfo->m_id = id;
		pInfo->m_fd = fd;
		pInfo->m_event = pEvent;
		memcpy(&pInfo->m_addr, pAddr, sizeof(*pAddr));
		ParseSockAddr(pInfo->m_address, pInfo->m_port, *pAddr);

		std::unique_lock<std::shared_mutex> lock(m_pool_mutex);
		m_pool.emplace(id, std::move(pInfo));
		m_event_ids.insert_or_assign(pEvent, id);
		return pEvent;
	}

	struct bufferevent* CNetPool::RegisterConnect(evutil_socket_t fd, struct event_base* pNet, struct sockaddr* pAddr, int nLength, bufferevent_data_cb readcb, bufferevent_data_cb writecb, bufferevent_event_cb eventcb, void* cbarg)
	{
		if (!CheckSockAddress(pAddr, nLength))
		{
			evutil_closesocket(fd);
			return nullptr;
		}

		int nOptions = (BEV_OPT_CLOSE_ON_FREE | BEV_OPT_DEFER_CALLBACKS | BEV_OPT_UNLOCK_CALLBACKS);
		if (net::IsThreadEnable())
		{
			nOptions |= BEV_OPT_THREADSAFE;
		}

		struct bufferevent* pBuffer = bufferevent_socket_new(pNet, fd, nOptions);
		if (nullptr == pBuffer)
		{
			CLogger::Write(Level::Error, "network", "Failed to create bufferevent");
			evutil_closesocket(fd);
			return nullptr;
		}

		bufferevent_setcb(pBuffer, readcb, writecb, eventcb, cbarg);
		if (0 > RegisterAConnection(fd, pBuffer, pAddr))
		{
			bufferevent_free(pBuffer);
			return nullptr;
		}
		bufferevent_enable(pBuffer, EV_READ | EV_WRITE);
		return pBuffer;
	}

	bool CNetPool::CloseAConnection(CNetInfo& info, bool bDeferFree)
	{
		struct bufferevent* pEvent = info.m_event;
		if (nullptr == pEvent)
		{
			return false;
		}

		info.m_event = nullptr;
		if (bDeferFree)
		{
			struct event_base* pBase = bufferevent_get_base(pEvent);
			timeval immediate{ 0, 0 };
			if ((nullptr != pBase) && (0 == event_base_once(pBase, -1, EV_TIMEOUT, DeferredRelease_Callback, pEvent, &immediate)))
			{
				return true;
			}
		}

		ReleaseBufferEvent(pEvent);
		return true;
	}

	net::_TyConnectionId CNetPool::CloseAConnection(_TyConnectionId id)
	{
		std::unique_ptr<CNetInfo> pInfo;
		{
			std::unique_lock<std::shared_mutex> lock(m_pool_mutex);
			auto mIter = m_pool.find(id);
			if (mIter == m_pool.end())
			{
				return -1;
			}
			pInfo = std::move(mIter->second);
			m_pool.erase(mIter);
			if ((nullptr != pInfo) && (nullptr != pInfo->m_event))
			{
				m_event_ids.erase(pInfo->m_event);
			}
		}

		CloseAConnection(*pInfo, true);
		return id;
	}

	net::_TyConnectionId CNetPool::CloseAConnection(struct bufferevent* pEvent)
	{
		if (nullptr == pEvent)
		{
			return -1;
		}

		std::unique_ptr<CNetInfo> pInfo;
		_TyConnectionId id = -1;
		{
			std::unique_lock<std::shared_mutex> lock(m_pool_mutex);
			auto idIter = m_event_ids.find(pEvent);
			if (m_event_ids.end() == idIter)
			{
				return -1;
			}
			id = idIter->second;
			m_event_ids.erase(idIter);
			auto mIter = m_pool.find(id);
			if (m_pool.end() == mIter)
			{
				return -1;
			}
			pInfo = std::move(mIter->second);
			m_pool.erase(mIter);
		}

		CloseAConnection(*pInfo, false);
		return id;
	}

	void CNetPool::CloseByEventBase(struct event_base* pBase)
	{
		if (nullptr == pBase)
		{
			return;
		}
		std::vector<std::unique_ptr<CNetInfo>> closing;
		{
			std::unique_lock<std::shared_mutex> lock(m_pool_mutex);
			for (auto mIter = m_pool.begin(); m_pool.end() != mIter;)
			{
				if ((nullptr != mIter->second) && (nullptr != mIter->second->m_event) && (pBase == bufferevent_get_base(mIter->second->m_event)))
				{
					m_event_ids.erase(mIter->second->m_event);
					closing.emplace_back(std::move(mIter->second));
					mIter = m_pool.erase(mIter);
				}
				else
				{
					++mIter;
				}
			}
		}
		for (auto& info : closing)
		{
			if (nullptr != info)
			{
				CloseAConnection(*info, false);
			}
		}
	}

	std::pair<RecvFrameResult, std::vector<std::string>> CNetPool::GetRecvFrames(_TyConnectionId id, struct bufferevent* pEvent, const char* data, std::size_t nLength)
	{
		std::pair<RecvFrameResult, std::vector<std::string>> ret = { RecvFrameResult::ConnectionNotFound, {} };

		if ((nullptr == pEvent) || ((nullptr == data) && (0 != nLength)))
		{
			return ret;
		}

		std::optional<std::vector<std::string>> frames{ std::nullopt };

		{
			std::unique_lock<std::shared_mutex> lock(m_pool_mutex);
			const auto mIter = m_pool.find(id);
			if ((mIter == m_pool.end()) || (mIter->second->m_event != pEvent))
			{
				return ret;
			}
			frames = mIter->second->m_frames.Decode(data, nLength);
		}
		if (!frames.has_value())
		{
			ret.first = RecvFrameResult::ProtocolError;
			return ret;
		}

		return { RecvFrameResult::Ok, std::move(*frames) };
	}

	bool CNetPool::Send(_TyConnectionId id, const char* data, size_t nLength)
	{
		if ((nullptr == data) || (0 == nLength))
		{
			return false;
		}

		std::shared_lock<std::shared_mutex> lock(m_pool_mutex);
		const auto mIter = m_pool.find(id);
		if (mIter == m_pool.end())
		{
			return false;
		}
		return Send(mIter->second->m_event, data, nLength);
	}

	bool CNetPool::Send(struct bufferevent* pEvent, const char* data, size_t nLength)
	{
		if ((nullptr == pEvent) || (nullptr == data) || (0 == nLength))
		{
			return false;
		}
		struct evbuffer* pBuffer = bufferevent_get_output(pEvent);
		if (nullptr == pBuffer)
		{
			return false;
		}

		evbuffer_lock(pBuffer);
		bool exceedsLimit = nLength > MaxQueuedBytes || evbuffer_get_length(pBuffer) > MaxQueuedBytes - nLength;
		bool sent = !exceedsLimit && 0 == evbuffer_add(pBuffer, data, nLength);
		evbuffer_unlock(pBuffer);
		if (exceedsLimit)
		{
			queueOverflows.fetch_add(1, std::memory_order_relaxed);
		}
		return sent;
	}

	bool CNetPool::SendRequest(net::_TyConnectionId id, const CRequest& request)
	{
		std::string strPayload;
		if (!request.Serialize(&strPayload))
		{
			return false;
		}
		auto ret = net::CFrameBuffer::Encode(strPayload);
		if (!ret.has_value())
		{
			return false;
		}

		std::shared_lock<std::shared_mutex> lock(m_pool_mutex);
		const auto mIter = m_pool.find(id);
		if (mIter == m_pool.end())
		{
			return false;
		}
		return Send(mIter->second->m_event, ret->data(), ret->size());
	}

	std::size_t CNetPool::Count() const
	{
		std::shared_lock<std::shared_mutex> lock(m_pool_mutex);
		return m_pool.size();
	}

} // namespace net
