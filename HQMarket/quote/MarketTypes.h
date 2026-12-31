#ifndef __MARKET_TYPES_H__
#define __MARKET_TYPES_H__
#include <cstdint>
#include <string>
#include <vector>
namespace market
{
	// 沪深京和港股市场均使用 UTC+8。返回本地日序号，用于阻止跨日快照混用。
	inline std::int64_t MarketDateIndex(std::int64_t timestamp)
	{
		return (timestamp + 8 * 60 * 60 * 1000) / (24 * 60 * 60 * 1000);
	}

	// 交易所或市场类型。
	enum class Exchange
	{
		unknown = 0, // 未知市场。
		sse = 1,	 // 上海证券交易所。
		szse = 2,	 // 深圳证券交易所。
		bse = 3,	 // 北京证券交易所。
		hkex = 4,	 // 香港交易所。
		cffex,		 // 中国金融期货交易所。
		shfe,		 // 上海期货交易所。
		dce,		 // 大连商品交易所。
		czce,		 // 郑州商品交易所。
		ine,		 // 上海国际能源交易中心。
		gfex,		 // 广州期货交易所。
		nasdaq,		 // 纳斯达克证券交易所。
		nyse,		 // 纽约证券交易所。
		crypto		 // 数字货币市场。
	};

	// 行情数据通道或数据周期。
	enum class Channel
	{
		unknown = 0,   // 未知数据类型。
		quote,		   // 最新行情快照。
		depth,		   // 买卖盘口深度。
		trade,		   // 逐笔成交。
		bar_1m,		   // 一分钟K线。
		bar_1d,		   // 日K线。
		market_status, // 市场开盘、休市或收盘等状态。
		intraday,
		bar_5m,
		bar_15m,
		bar_30m,
		bar_60m,
		bar_1w,
		bar_1mon
	};

	struct CSecurity
	{
		std::string m_code;
		Exchange m_market{ Exchange::unknown };

		CSecurity() = default;
		CSecurity(const std::string& strCode, market::Exchange mk);
		CSecurity(const CSecurity& arg);
		CSecurity& operator=(const CSecurity& arg);
		bool operator==(const CSecurity& arg) const;

		bool IsValid() const;
		std::string String() const;
	};

	enum class SecurityKind
	{
		unknown = 0,
		aShare = 1,
		index = 2,
		fund = 3,
		convertibleBond = 4,
		hkStock = 5,
		hkOther = 6
	};

	struct CSecurityInfo
	{
		CSecurity m_security;
		std::string m_name;
		std::string m_status{ "normal" };
		std::vector<std::string> m_pinyin_full_aliases;
		std::vector<std::string> m_pinyin_short_aliases;
		SecurityKind m_kind{ SecurityKind::unknown };
		std::int64_t m_limit_up{ 0 };
		std::int64_t m_limit_down{ 0 };
		bool m_no_price_limit{ false };
		std::int64_t m_reference_pre_close{ 0 };
	};

	enum class SectorType
	{
		unknown = 0,
		industry,
		conceptSector,
		region
	};

	struct CSector
	{
		SectorType m_type{ SectorType::unknown };
		std::string m_code;
		std::string m_name;
		std::string m_index_code;
		std::int64_t m_change_percent{ 0 };
		int m_percent_scale{ 2 };
		int m_rising_count{ 0 };
		int m_falling_count{ 0 };
		int m_flat_count{ 0 };
		int m_member_count{ 0 };
		CSecurity m_leading_security;
		std::string m_leading_name;
		std::int64_t m_snapshot_time{ 0 };
	};

	struct CSectorConstituents
	{
		CSector m_sector;
		std::vector<CSecurityInfo> m_securities;
		std::int64_t m_snapshot_time{ 0 };
	};

	std::string GetMarketString(Exchange mk);
	std::string FmtSecurityString(const std::string& strCode, Exchange mk);

	// 盘口中的一个价格档位；价格采用定点整数表示。
	struct CPriceLevel
	{
		std::int64_t m_price{ 0 };	// 档位价格，实际值为m_price / 10^m_price_scale。
		std::int64_t m_volume{ 0 }; // 档位委托数量，A 股单位为股。
		int m_price_scale{ 4 };		// 价格的小数位数。
	};

	// 单个标的的最新行情快照。
	struct CQuote
	{
		CSecurity m_security;			   // 标的信息。
		std::int64_t m_exchange_time{ 0 }; // 交易所生成行情的毫秒时间戳。
		std::int64_t m_receive_time{ 0 };  // 服务接收行情的毫秒时间戳。
		std::int64_t m_last_price{ 0 };	   // 最新成交价。
		std::int64_t m_open_price{ 0 };	   // 当日开盘价。
		std::int64_t m_high_price{ 0 };	   // 当日最高价。
		std::int64_t m_low_price{ 0 };	   // 当日最低价。
		std::int64_t m_pre_close{ 0 };	   // 前一交易日收盘价。
		std::int64_t m_volume{ 0 };		   // 累计成交量，A 股单位为股。
		std::int64_t m_turnover{ 0 };	   // 累计成交额，单位为分。
		int m_price_scale{ 4 };			   // 所有价格字段的小数位数。
		std::string m_source;			   // 行情数据来源。
		bool m_stale{ false };			   // 行情是否已过期。
	};

	// 单个标的的买卖盘口深度。
	struct CDepth
	{
		CSecurity m_security;			   // 标的信息。
		std::int64_t m_exchange_time{ 0 }; // 交易所生成行情的毫秒时间戳。
		std::int64_t m_receive_time{ 0 };  // 服务接收行情的毫秒时间戳。
		std::vector<CPriceLevel> m_bids;   // 买盘档位，通常从买一开始排列。
		std::vector<CPriceLevel> m_asks;   // 卖盘档位，通常从卖一开始排列。
		std::string m_source;			   // 行情数据来源。
		bool m_stale{ false };			   // 盘口数据是否已过期。
	};

	struct CIntradayPoint
	{
		std::int64_t m_time{ 0 };
		std::int64_t m_price{ 0 };
		std::int64_t m_volume{ 0 };
		std::string m_source;
		std::int64_t m_turnover{ 0 };
	};

	// 一个时间周期内的K线数据。
	struct CBar
	{
		// Minute feeds and the recorder use the closing stamp as their lookup key.
		std::int64_t IntervalBegin() const
		{
			return (Channel::bar_1m == m_channel) && ("cn-none-minute-v1" == m_basis_version) ? m_begin_time - 60000 : m_begin_time;
		}

		std::int64_t m_end_time{ 0 };
		bool m_completed{ false };
		std::uint64_t m_data_version{ 0 };
		std::string m_basis_version;
		CSecurity m_security;				   // 标的信息。
		Channel m_channel{ Channel::unknown }; // K线周期，例如一分钟或一天。
		std::int64_t m_begin_time{ 0 };		   // K线周期开始的毫秒时间戳。
		std::int64_t m_open_price{ 0 };		   // 开盘价。
		std::int64_t m_high_price{ 0 };		   // 最高价。
		std::int64_t m_low_price{ 0 };		   // 最低价。
		std::int64_t m_close_price{ 0 };	   // 收盘价。
		std::int64_t m_volume{ 0 };			   // 周期内成交量，A 股单位为股。
		std::int64_t m_turnover{ 0 };		   // 周期内成交额，单位为分。
		int m_price_scale{ 4 };				   // 所有价格字段的小数位数。
		bool m_hasTurnover{ true };
		std::string m_adjustment{ "none" }; // 复权方式，none表示不复权。
		std::string m_source;				// 行情数据来源。
	};

	// 客户端对某个标的、某类行情数据的订阅项。
	struct CChannelInfo
	{
		CSecurity m_security;				   // 订阅的标的。
		Channel m_channel{ Channel::unknown }; // 订阅的数据通道
		std::string String() const;
	};

	// CSecurity的哈希计算器，用于unordered_map等哈希容器。
	struct CSecurityHash
	{
		std::size_t operator()(const CSecurity& security) const;
	};
} // namespace market
#endif
