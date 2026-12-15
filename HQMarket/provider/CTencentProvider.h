#pragma once
#include "CPythonHQProvider.h"
#include <chrono>
#include <unordered_map>
namespace provider
{
	class CTencentProvider final : public CPythonHQProvider
	{
	public:
		CTencentProvider() : CPythonHQProvider("tencent", "providers.tencent_provider", "TencentProvider")
		{
		}

		bool Supports(market::Exchange exchange, market::Channel channel) const override
		{
			bool hk = market::Exchange::hkex == exchange;
			bool quote = market::Channel::quote == channel || market::Channel::depth == channel;
			return (hk && market::Channel::intraday == channel) || quote || market::Channel::bar_1d == channel || (!hk && market::Channel::bar_1m == channel);
		}
	};
} // namespace provider
