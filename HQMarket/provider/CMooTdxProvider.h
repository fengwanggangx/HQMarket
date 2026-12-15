#pragma once
#include "CPythonHQProvider.h"
#include <chrono>
#include <unordered_map>
namespace provider
{
	class CMooTdxProvider final : public CPythonHQProvider
	{
	public:
		CMooTdxProvider() : CPythonHQProvider("mootdx", "providers.mootdx_provider", "MooTdxProvider")
		{
		}

		bool Supports(market::Exchange exchange, market::Channel channel) const override
		{
			bool hk = market::Exchange::hkex == exchange;
			bool quote = market::Channel::quote == channel || market::Channel::depth == channel;
			return (!hk && quote) || (market::Channel::intraday == channel && (market::Exchange::sse == exchange || market::Exchange::szse == exchange));
		}
	};
} // namespace provider
