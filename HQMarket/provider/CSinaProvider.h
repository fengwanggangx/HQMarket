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
			bool mainland = market::Exchange::sse == exchange || market::Exchange::szse == exchange || market::Exchange::bse == exchange;
			return mainland && (market::Channel::bar_1m == channel || market::Channel::bar_1d == channel);
		}
	};
} // namespace provider
