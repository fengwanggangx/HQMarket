#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

class CStockScreenService final
{
public:
	struct CCandidate
	{
		std::string m_code;
		std::string m_exchange;
		std::optional<bool> m_st;
		std::optional<std::int64_t> m_last_price;
		std::optional<std::int64_t> m_completed_period_high;
		std::optional<double> m_volume_ratio;
	};

	struct CCriteria
	{
		std::optional<double> m_minimum_volume_ratio;
		bool m_exclude_st{ false };
		bool m_sort_by_volume_ratio{ false };
	};

	struct CResult
	{
		std::vector<std::size_t> m_rows;
		std::size_t m_missing_data_count{ 0 };
	};

	static std::optional<CResult> Screen(std::span<const CCandidate> candidates, const CCriteria& criteria)
	{
		if (criteria.m_minimum_volume_ratio && (!std::isfinite(*criteria.m_minimum_volume_ratio) || 0 > *criteria.m_minimum_volume_ratio))
		{
			return std::nullopt;
		}

		CResult result;
		for (std::size_t index = 0; index < candidates.size(); ++index)
		{
			const CCandidate& candidate = candidates[index];
			if (criteria.m_exclude_st && candidate.m_st.value_or(false))
			{
				continue;
			}

			bool validRatio = candidate.m_volume_ratio && std::isfinite(*candidate.m_volume_ratio) && 0 <= *candidate.m_volume_ratio;
			if ((criteria.m_exclude_st && !candidate.m_st.has_value()) ||
				!candidate.m_last_price || 0 >= *candidate.m_last_price ||
				!candidate.m_completed_period_high || 0 >= *candidate.m_completed_period_high ||
				(criteria.m_minimum_volume_ratio && !validRatio))
			{
				++result.m_missing_data_count;
				continue;
			}

			if (*candidate.m_last_price > *candidate.m_completed_period_high &&
				(!criteria.m_minimum_volume_ratio || *candidate.m_volume_ratio >= *criteria.m_minimum_volume_ratio))
			{
				result.m_rows.push_back(index);
			}
		}

		if (criteria.m_sort_by_volume_ratio)
		{
			std::stable_sort(result.m_rows.begin(), result.m_rows.end(), [candidates](std::size_t left, std::size_t right)
			{
				return Rank(candidates[left]) > Rank(candidates[right]);
			});
		}
		return result;
	}

private:
	static double Rank(const CCandidate& candidate)
	{
		double ratio = candidate.m_volume_ratio.value_or(-1);
		return std::isfinite(ratio) && 0 <= ratio ? ratio : -1;
	}
};
