#ifndef __DATETIME_H__
#define __DATETIME_H__
#include <chrono>
#include <string>
#include <filesystem>
#include <set>
#include <optional>

namespace datetime
{
	enum class Market
	{
		Mainland,
		HongKong
	};

	class TradingCalendar
	{
	public:
		using Date = std::chrono::sys_days;
		bool Load(const std::filesystem::path& systemIni);
		bool IsTradingDay(Date date, Market market) const;
		bool Covers(Date date, Market market) const;
		std::optional<Date> PreviousTradingDay(Date date, Market market) const;
		std::optional<Date> NextTradingDay(Date date, Market market) const;

	private:
		struct Schedule
		{
			std::set<Date> holidays;
			std::set<std::chrono::year> years;
			bool Parse(const std::string& value);
		};
		Schedule mainland, hongKong;
	};

	enum class precision
	{
		year = 0,
		year_day,
		year_seconds,
		month,
		month_day,
		month_seconds,
		day_seconds,
		day
	};

	std::string GetSysDateTime(datetime::precision pr);
	std::string GetDateTime(std::chrono::system_clock::time_point time, datetime::precision pr);
} // namespace datetime

#endif
