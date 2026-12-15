#include "datetime.h"
#include <chrono>
#include <unordered_map>
#include <format>
#include <fstream>
#include <sstream>
#include <utility>
#include <string_view>
namespace datetime
{
	static std::optional<std::chrono::sys_days> ParseDate(const std::string& text)
	{
		if (text.size() != 8 || text.find_first_not_of("0123456789") != std::string::npos)
		{
			return {};
		}
		const int n = std::stoi(text);
		auto date = std::chrono::year{ n / 10000 } / (n / 100 % 100) / (n % 100);
		if (n < 10000101 || !date.ok())
		{
			return {};
		}
		return std::chrono::sys_days{ date };
	}

	bool TradingCalendar::Schedule::Parse(const std::string& value)
	{
		std::istringstream input(value);
		std::string token;
		while (std::getline(input, token, ';'))
		{
			if (token.empty())
			{
				continue;
			}
			auto split = token.find('-');
			auto first = ParseDate(token.substr(0, split));
			auto last = split == std::string::npos ? first : ParseDate(token.substr(split + 1));
			if (!first || !last || *first > *last || *last - *first > std::chrono::days{ 366 })
			{
				return false;
			}
			for (auto d = *first; d <= *last; d += std::chrono::days{ 1 })
			{
				holidays.insert(d);
				years.insert(std::chrono::year_month_day{ d }.year());
			}
		}
		return !years.empty();
	}

	bool TradingCalendar::Load(const std::filesystem::path& systemIni)
	{
		std::ifstream file(systemIni);
		std::string line;
		TradingCalendar parsed;
		bool system = false;
		while (std::getline(file, line))
		{
			if (line.starts_with("\xEF\xBB\xBF"))
			{
				line.erase(0, 3);
			}
			std::erase_if(line, [](char c)
			{
				return c == ' ' || c == '\t' || c == '\r';
			});
			if (line.starts_with('['))
			{
				system = line == "[System]";
			}
			if (!system)
			{
				continue;
			}
			for (auto key : { "holiday_list=", "holiday_list_hk=" })
			{
				if (!line.starts_with(key))
				{
					continue;
				}
				auto& schedule = line.starts_with("holiday_list_hk=") ? parsed.hongKong : parsed.mainland;
				if (!schedule.years.empty() || !schedule.Parse(line.substr(std::string_view(key).size())))
				{
					return false;
				}
			}
		}
		if (file.bad() || parsed.mainland.years.empty() || parsed.hongKong.years.empty())
		{
			return false;
		}
		*this = std::move(parsed);
		return true;
	}

	bool TradingCalendar::Covers(Date date, Market market) const
	{
		const auto& schedule = market == Market::HongKong ? hongKong : mainland;
		return schedule.years.contains(std::chrono::year_month_day{ date }.year());
	}

	bool TradingCalendar::IsTradingDay(Date date, Market market) const
	{
		const auto& schedule = market == Market::HongKong ? hongKong : mainland;
		return Covers(date, market) && std::chrono::weekday{ date }.iso_encoding() <= 5 && !schedule.holidays.contains(date);
	}

	std::optional<TradingCalendar::Date> TradingCalendar::PreviousTradingDay(Date date, Market market) const
	{
		while (Covers(--date, market))
		{
			if (IsTradingDay(date, market))
			{
				return date;
			}
		}
		return {};
	}

	std::optional<TradingCalendar::Date> TradingCalendar::NextTradingDay(Date date, Market market) const
	{
		while (Covers(++date, market))
		{
			if (IsTradingDay(date, market))
			{
				return date;
			}
		}
		return {};
	}

	std::string_view GetDateTimeFmt(datetime::precision pr)
	{
		static std::unordered_map<precision, std::string> s_format{
			{ datetime::precision::year, "{:%Y}" },
			{ datetime::precision::year_day, "{:%Y%m%d}" },
			{ datetime::precision::year_seconds, "{:%Y%m%d%H%M%S}" },
			{ datetime::precision::month, "{:%m}" },
			{ datetime::precision::month_day, "{:%m%d}" },
			{ datetime::precision::month_seconds, "{:%m%d%H%M%S}" },
			{ datetime::precision::day_seconds, "{:%d%H%M%S}" },
			{ datetime::precision::day, "{:%d}" },
		};
		const auto& mIter = s_format.find(pr);
		if (mIter == s_format.end())
		{
			return "";
		}
		return mIter->second;
	}

	std::string GetSysDateTime(datetime::precision pr)
	{
		return GetDateTime(std::chrono::system_clock::now(), pr);
	}

	std::string GetDateTime(std::chrono::system_clock::time_point time, datetime::precision pr)
	{
		std::string_view strFmt = GetDateTimeFmt(pr);
		if (strFmt.empty())
		{
			return "";
		}
		std::chrono::time_point<std::chrono::system_clock, std::chrono::seconds> localSeconds =
			std::chrono::floor<std::chrono::seconds>(time + std::chrono::hours{ 8 });
		return std::vformat(strFmt, std::make_format_args(localSeconds));
	}
} // namespace datetime
