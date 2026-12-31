#ifndef __CDISTRIBUTOR_H__
#define __CDISTRIBUTOR_H__
#include <algorithm>
#include <chrono>
#include <shared_mutex>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include "../common/defines.h"
#include "../common/utility.h"

template <bool bAsyn, class _Ty, class _TyHandler>
class CDistributor
{
	using _TyData = Typer<_Ty>::type;
	using _TyDataContainer = std::vector<_TyData>;

public:
	CDistributor() = default;
	~CDistributor()
	{
		StopAndWait();
	}

public:
	void Dispatch(_Ty&& data)
	{
		if constexpr (bAsyn)
		{
			std::lock_guard<std::mutex> taskLock(m_tasks_mutex);
			if (m_stopping)
			{
				return;
			}
			if constexpr (IsContainer<_Ty>)
			{
				m_cache.reserve(m_cache.size() + data.size());
				m_cache.insert(m_cache.end(), std::make_move_iterator(data.begin()),
					std::make_move_iterator(data.end()));
			}
			else
			{
				m_cache.emplace_back(std::move(data));
			}
			if (!m_scheduled)
			{
				m_task = ThreadPoolPtr->PushTask(task_priority::em_normal, 0, [this]()
				{
					Drain();
				});
				m_scheduled = true;
			}
		}
		else
		{
			Execute(std::forward<_Ty>(data));
		}
	}

	void RegisterHandler(_TyHandler&& fun)
	{
		std::unique_lock<std::shared_mutex> lock(m_handler_mutex);
		m_handler.emplace_back(std::forward<_TyHandler>(fun));
	}

	void StopAndWait()
	{
		// 等待所有任务结束，避免异步任务捕获的资源在断线释放后失效。
		if constexpr (bAsyn)
		{
			std::shared_future<void> task;
			{
				std::lock_guard<std::mutex> lock(m_tasks_mutex);
				m_stopping = true;
				task = m_task;
			}
			if (task.valid())
			{
				task.wait();
			}
		}
	}

	void ClearHandlers()
	{
		std::unique_lock<std::shared_mutex> lock(m_handler_mutex);
		m_handler.clear();
	}

private:
	void Drain()
	{
		while (true)
		{
			_TyDataContainer data;
			{
				std::lock_guard<std::mutex> lock(m_tasks_mutex);
				if (m_cache.empty())
				{
					m_scheduled = false;
					return;
				}
				data.swap(m_cache);
			}
			for (const auto& item : data)
			{
				ExecuteA(item);
			}
		}
	}

	int Execute(_Ty&& data)
	{
		int ret = 1;
		if constexpr (IsContainer<_Ty>)
		{
			for (const auto& item : data)
			{
				if (0 == ExecuteA(item))
				{
					ret = 0;
				}
			}
		}
		else
		{
			ret = ExecuteA(data);
		}
		return ret;
	}

	int ExecuteA(const _TyData& data)
	{
		std::shared_lock<std::shared_mutex> lock(m_handler_mutex);
		int ret = 1;
		for (const auto& fun : m_handler)
		{
			if (nullptr == fun)
			{
				ret = 0;
				continue;
			}
			if constexpr (bAsyn)
			{
				try
				{
					if (!fun(data))
					{
						ret = 0;
					}
				}
				catch (...)
				{
					ret = 0;
				}
			}
			else if (!fun(data))
			{
				ret = 0;
			}
		}
		return ret;
	}

private:
	_TyDataContainer m_cache;

	std::shared_mutex m_handler_mutex;
	std::vector<_TyHandler> m_handler;

	std::mutex m_tasks_mutex;
	std::shared_future<void> m_task;
	bool m_scheduled{ false };
	bool m_stopping{ false };
};

#endif
