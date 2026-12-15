#pragma once
#include "MarketTypes.h"

namespace market
{
	// Caller selects the same instrument and checks the mainland trading calendar.
	inline bool MatchesClosingSnapshot(const CBar& bar, const CQuote& quote, std::int64_t now)
	{
		const auto close = bar.m_begin_time + 7 * 3600000;
		return now >= close + 300000 && now < bar.m_begin_time + 16 * 3600000 &&
			   !quote.m_stale && quote.m_exchange_time >= close && quote.m_exchange_time <= quote.m_receive_time &&
			   quote.m_receive_time <= now && quote.m_source == bar.m_source &&
			   quote.m_price_scale == bar.m_price_scale && quote.m_last_price == bar.m_close_price &&
			   quote.m_open_price == bar.m_open_price && quote.m_high_price == bar.m_high_price &&
			   quote.m_low_price == bar.m_low_price && quote.m_volume == bar.m_volume;
	}
} // namespace market
