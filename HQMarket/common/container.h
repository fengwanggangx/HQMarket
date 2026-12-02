#pragma once
/**********************************************************
 * @Date   : 2025.12.26
 * @Author : fengwanggang
 * @desc   : 主要用于容器操作
 **********************************************************/

#ifndef _CONTAINER_UTILITY_H_
#define _CONTAINER_UTILITY_H_

#include <algorithm>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "traits.h"
#include "container_traits.h"

namespace trade
{
	namespace container
	{
		template <class _TyContainer>
		concept MapContainer = traits::is_associative_container<_TyContainer>::value && requires { typename _TyContainer::mapped_type; };

		// 删除容器索引数据
		template <class _TyContainer, class _TyIdx, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value && traits::is_sequence_container<_TyIdx>::value, int> = 0>
		void remove_idx(_TyContainer& container, const _TyIdx& idx)
		{
			static_assert(traits::is_container<_TyContainer>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			using _TyItem = typename _TyContainer::value_type;
			typename _TyContainer::size_type index = 0;
			const auto vIter = std::remove_if(container.begin(), container.end(), [&](const _TyItem&)
			{
				return std::find(idx.begin(), idx.end(), index++) != idx.end();
			});
			container.erase(vIter, container.end());
		}

		template <class _TyContainer, class _TyIdx, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value && traits::is_associative_container<_TyIdx>::value, int> = 0>
		void remove_idx(_TyContainer& container, const _TyIdx& idx)
		{
			static_assert(traits::is_container<_TyContainer>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			using _TyItem = typename _TyContainer::value_type;
			typename _TyContainer::size_type index = 0;
			const auto vIter = std::remove_if(container.begin(), container.end(), [&](const _TyItem&)
			{
				return idx.find(index++) != idx.end();
			});
			container.erase(vIter, container.end());
		}

		template <class _TyContainer, class _Deletor, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value, int> = 0>
		void remove_at(_TyContainer& container, _Deletor&& del)
		{
			static_assert(traits::is_container<_TyContainer>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			const auto vIter = std::remove_if(container.begin(), container.end(), std::forward<_Deletor>(del));
			container.erase(vIter, container.end());
		}

		template <class _TyContainer, class _Deletor, typename std::enable_if_t<traits::is_associative_container<_TyContainer>::value, int> = 0>
		void remove_at(_TyContainer& container, _Deletor&& del)
		{
			auto mIter = container.begin();
			while (container.end() != mIter)
			{
				if (del(*mIter))
				{
					mIter = container.erase(mIter);
				}
				else
				{
					++mIter;
				}
			}
		}

		template <class _TyContainer, class _TyKey, typename std::enable_if_t<traits::is_associative_container<_TyContainer>::value, int> = 0>
		bool with(const _TyContainer& container, const _TyKey& key)
		{
			const auto mIter = container.find(key);
			return (container.end() != mIter);
		}

		template <class _TyContainer, class _TyKey, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value, int> = 0>
		bool with(const _TyContainer& container, const _TyKey& key)
		{
			const auto mIter = std::find(container.begin(), container.end(), key);
			return (container.end() != mIter);
		}

		template <class _TyContainer, class _TyKey, class _Cmp>
		bool with(const _TyContainer& container, const _TyKey& key, _Cmp&& func)
		{
			for (const auto& v : container)
			{
				if (func(v, key))
				{
					return true;
				}
			}
			return false;
		}

		template <class _TyContainer, class _TyKey = typename _TyContainer::key_type, typename std::enable_if_t<MapContainer<_TyContainer>, int> = 0>
		const auto& vfind(const _TyContainer& container, const _TyKey& key)
		{
			const auto mIter = container.find(key);
			if (container.end() != mIter)
			{
				return mIter->second;
			}

			using _TyRet = typename _TyContainer::mapped_type;
			static _TyRet s;
			return s;
		}

		template <class _TyContainer, class _TyKey, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value, int> = 0>
		const typename _TyContainer::value_type& vfind(const _TyContainer& container, const _TyKey& key)
		{
			static_assert(std::is_same<typename _TyContainer::reference, typename _TyContainer::value_type&>::value, "This interface requires a real element reference; std::vector<bool> is not supported.");
			const auto mIter = std::find(container.begin(), container.end(), key);
			if (container.end() != mIter)
			{
				return *mIter;
			}

			static typename _TyContainer::value_type s;
			return s;
		}

		template <class _TyContainer, class _TyKey, typename std::enable_if_t<MapContainer<_TyContainer>, int> = 0>
		const typename _TyContainer::mapped_type& vfind(const _TyContainer& container, const _TyKey& key, const typename _TyContainer::mapped_type& def)
		{
			using _TyVal = typename _TyContainer::mapped_type;
			const auto mIter = container.find(key);
			if (container.end() != mIter)
			{
				return mIter->second;
			}
			thread_local _TyVal s;
			s = def;
			return s;
		}

		template <class _TyContainer, class _TyKey, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value, int> = 0>
		const typename _TyContainer::value_type& vfind(const _TyContainer& container, const _TyKey& key, const typename _TyContainer::value_type& def)
		{
			static_assert(std::is_same<typename _TyContainer::reference, typename _TyContainer::value_type&>::value, "This interface requires a real element reference; std::vector<bool> is not supported.");
			using _TyVal = typename _TyContainer::value_type;
			const auto mIter = std::find(container.begin(), container.end(), key);
			if (container.end() != mIter)
			{
				return *mIter;
			}

			thread_local _TyVal s;
			s = def;
			return s;
		}

		template <class _TyContainer, class _TyKey, class _TyVal = typename _TyContainer::mapped_type, typename std::enable_if_t<MapContainer<_TyContainer>, int> = 0>
		bool try_vfind(const _TyContainer& container, const _TyKey& key, _TyVal& val)
		{
			const auto mIter = container.find(key);
			if (container.end() != mIter)
			{
				val = mIter->second;
				return true;
			}

			thread_local _TyVal s;
			val = s;
			return false;
		}

		template <class _TyContainer, class _TyKey, class _TyVal = typename _TyContainer::value_type, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value, int> = 0>
		bool try_vfind(const _TyContainer& container, const _TyKey& key, _TyVal& val)
		{
			const auto mIter = std::find(container.begin(), container.end(), key);
			if (container.end() != mIter)
			{
				val = *mIter;
				return true;
			}
			thread_local _TyVal s;
			val = s;
			return false;
		}

		template <class _TyContainer, class _TyKey, class _Creator, typename std::enable_if_t<MapContainer<_TyContainer> && traits::is_invocable_v<typename _TyContainer::mapped_type, _Creator>, int> = 0>
		const auto& vfind(_TyContainer& container, const _TyKey& key, _Creator&& creator)
		{
			const auto mIter = container.find(key);
			if (container.end() != mIter)
			{
				return mIter->second;
			}

			// using _TyItem = typename _TyContainer::mapped_type;
			//_vTy v = std::forward<_Creator>(creator)();
			container.try_emplace(key, std::forward<_Creator>(creator)());
			return vfind(container, key);
		}

		template <class _TyContainer, class _TyKey, class _Creator, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value && traits::is_invocable_v<typename _TyContainer::value_type, _Creator>, int> = 0>
		typename _TyContainer::value_type& vfind(_TyContainer& container, const _TyKey& key, _Creator&& creator)
		{
			static_assert(std::is_same<typename _TyContainer::reference, typename _TyContainer::value_type&>::value, "This interface requires a real element reference; std::vector<bool> is not supported.");
			static_assert(traits::is_container<_TyContainer>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			const auto vIter = std::find(container.begin(), container.end(), key);
			if (container.end() != vIter)
			{
				return *vIter;
			}

			container.push_back(std::forward<_Creator>(creator)());
			return container.back();
		}

		template <class _TyContainer, typename std::enable_if_t<MapContainer<_TyContainer>, int> = 0>
		void vcopy(_TyContainer& dest, const _TyContainer& src, bool bReplace)
		{
			if (&dest == &src || src.empty())
			{
				return;
			}

			if (dest.empty())
			{
				dest = src;
				return;
			}

			if (bReplace)
			{
				for (const auto& v : src)
				{
					dest.insert_or_assign(v.first, v.second);
				}
				return;
			}

			for (const auto& v : src)
			{
				dest.try_emplace(v.first, v.second);
			}
		}

		template <class _TyContainer0, class _TyContainer1, typename std::enable_if_t<traits::is_sequence_container<_TyContainer0>::value && MapContainer<_TyContainer1>, int> = 0>
		void copy_k(_TyContainer0& dest, const _TyContainer1& src)
		{
			static_assert(traits::is_container<_TyContainer0>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			for (const auto& v : src)
			{
				dest.emplace_back(v.first);
			}
		}

		template <class _TyContainer0, class _TyContainer1, typename std::enable_if_t<traits::is_sequence_container<_TyContainer0>::value && MapContainer<_TyContainer1>, int> = 0>
		void copy_v(_TyContainer0& dest, const _TyContainer1& src)
		{
			static_assert(traits::is_container<_TyContainer0>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			for (const auto& v : src)
			{
				dest.emplace_back(v.second);
			}
		}

		template <class _TyContainer, class... _Args, typename std::enable_if_t<traits::is_sequence_container<_TyContainer>::value, int> = 0>
		auto& emplace_back(_TyContainer& container, _Args&&... args)
		{
			static_assert(std::is_same<typename _TyContainer::reference, typename _TyContainer::value_type&>::value, "This interface requires a real element reference; std::vector<bool> is not supported.");
			static_assert(traits::is_container<_TyContainer>::value, "This interface requires std::vector, std::list or std::deque; std::array is not supported.");
			container.emplace_back(std::forward<_Args>(args)...);
			return container.back();
		}

		template <class _TyContainer, class... _Args, typename std::enable_if_t<MapContainer<_TyContainer>, int> = 0>
		auto& emplace_back(_TyContainer& container, _Args&&... args)
		{
			return container.emplace(std::forward<_Args>(args)...).first->second;
		}
	} // namespace container
} // namespace trade

#endif
