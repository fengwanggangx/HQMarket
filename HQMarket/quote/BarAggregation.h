#pragma once
#include "MarketTypes.h"
#include <algorithm>
#include <chrono>
#include <limits>
#include <vector>

namespace market
{
	inline std::int64_t ScalePrice(std::int64_t price, int fromScale, int toScale)
	{
		if (fromScale == toScale)
		{
			return price;
		}
		if (fromScale < toScale)
		{
			std::int64_t result = price;
			for (int i = fromScale; i < toScale; ++i)
			{
				if ((result > (std::numeric_limits<std::int64_t>::max)() / 10) || (result < (std::numeric_limits<std::int64_t>::min)() / 10))
				{
					return result > 0 ? (std::numeric_limits<std::int64_t>::max)() : (std::numeric_limits<std::int64_t>::min)();
				}
				result *= 10;
			}
			return result;
		}
		std::int64_t result = price;
		for (int i = toScale; i < fromScale; ++i)
		{
			result /= 10;
		}
		return result;
	}

	inline std::int64_t SaturatingAdd(std::int64_t left, std::int64_t right)
	{
		if ((0 < right) && (left > (std::numeric_limits<std::int64_t>::max)() - right))
		{
			return (std::numeric_limits<std::int64_t>::max)();
		}
		if ((0 > right) && (left < (std::numeric_limits<std::int64_t>::min)() - right))
		{
			return (std::numeric_limits<std::int64_t>::min)();
		}
		return left + right;
	}

	inline int MinutePeriod(Channel channel)
	{
		switch (channel)
		{
		case Channel::bar_5m:
			return 5;
		case Channel::bar_15m:
			return 15;
		case Channel::bar_30m:
			return 30;
		case Channel::bar_60m:
			return 60;
		default:
			return 0;
		}
	}

	inline std::vector<CBar> AggregateBars(const std::vector<CBar>& bars, Channel channel)
	{
		using namespace std::chrono;
		std::vector<CBar> result;
		std::int64_t previous = -1;
		int period = MinutePeriod(channel);
		for (const auto& bar : bars)
		{
			std::int64_t key = 0;
			if (0 < period)
			{
				// Vendors stamp one-minute bars at the end of the interval.
				std::int64_t minute = bar.m_begin_time / 60000 + 480;
				int local = static_cast<int>(minute % 1440);
				bool hk = Exchange::hkex == bar.m_security.m_market;
				int start = local <= (hk ? 720 : 690) ? 570 : 780;
				if (local < start || (780 == local && 780 == start) || local > (hk ? 960 : 900))
				{
					continue;
				}
				key = local == start ? minute + 1 : minute - (local - start - 1) % period;
			}
			else
			{
				sys_days day = floor<days>(sys_time<milliseconds>{ milliseconds{ bar.m_begin_time } });
				year_month_day date{ day };
				sys_days first = Channel::bar_1w == channel ? day - (weekday{ day } - Monday) : sys_days{ date.year() / date.month() / 1 };
				key = first.time_since_epoch().count();
			}
			if (previous != key || result.empty())
			{
				previous = key;
				CBar& value = result.emplace_back(bar);
				value.m_channel = channel;
				// A completed component does not establish completion of the period.
				value.m_completed = false;
				value.m_data_version = 0;
				value.m_basis_version.clear();
				continue;
			}
			CBar& value = result.back();
			int targetScale = (std::max)(value.m_price_scale, bar.m_price_scale);
			if (value.m_price_scale != targetScale)
			{
				value.m_open_price = ScalePrice(value.m_open_price, value.m_price_scale, targetScale);
				value.m_high_price = ScalePrice(value.m_high_price, value.m_price_scale, targetScale);
				value.m_low_price = ScalePrice(value.m_low_price, value.m_price_scale, targetScale);
				value.m_close_price = ScalePrice(value.m_close_price, value.m_price_scale, targetScale);
				value.m_price_scale = targetScale;
			}
			std::int64_t barHigh = ScalePrice(bar.m_high_price, bar.m_price_scale, targetScale);
			std::int64_t barLow = ScalePrice(bar.m_low_price, bar.m_price_scale, targetScale);
			std::int64_t barClose = ScalePrice(bar.m_close_price, bar.m_price_scale, targetScale);
			value.m_end_time = bar.m_end_time;
			value.m_high_price = (std::max)(value.m_high_price, barHigh);
			value.m_low_price = (std::min)(value.m_low_price, barLow);
			value.m_close_price = barClose;
			value.m_volume = SaturatingAdd(value.m_volume, bar.m_volume);
			value.m_hasTurnover = value.m_hasTurnover && bar.m_hasTurnover;
			value.m_turnover = value.m_hasTurnover ? SaturatingAdd(value.m_turnover, bar.m_turnover) : 0;
			if (value.m_source != bar.m_source)
			{
				value.m_source = "mixed";
			}
		}
		return result;
	}
} // namespace market
