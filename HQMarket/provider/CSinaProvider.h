#pragma once
#include "CPythonHQProvider.h"
#include <chrono>
#include <unordered_map>
namespace provider
{
	class CSinaProvider final : public CPythonHQProvider
	{
	public:
		CSinaProvider() : CPythonHQProvider("sina", "providers.sina_provider", "SinaProvider")
		{
		}

		bool Supports(market::Exchange exchange, market::Channel channel) const override
		{
			bool hk = market::Exchange::hkex == exchange;
			return !hk && market::Exchange::bse != exchange && market::Channel::bar_1m == channel;
		}
	};
} // namespace provider
