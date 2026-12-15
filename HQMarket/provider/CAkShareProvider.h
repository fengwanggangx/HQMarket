#pragma once
#include "CPythonHQProvider.h"
#include <chrono>
#include <unordered_map>
namespace provider
{
	class CAkShareProvider final : public CPythonHQProvider
	{
	public:
		CAkShareProvider() : CPythonHQProvider("akshare", "providers.akshare_provider", "AkShareProvider")
		{
		}

		bool Supports(market::Exchange exchange, market::Channel channel) const override
		{
			bool hk = market::Exchange::hkex == exchange;
			bool quote = market::Channel::quote == channel || market::Channel::depth == channel;
			return (hk && (quote || market::Channel::intraday == channel)) || market::Channel::bar_1d == channel || market::Channel::bar_1m == channel;
		}
		std::vector<market::CSecurityInfo> QuerySecurityInfos() const;
		bool RefreshSecurityInfos(bool marketScanEnabled = false);
		void PopulateSecurityAliases(std::vector<market::CSecurityInfo>& securityInfos);
		std::vector<market::CSector> QuerySectors(market::SectorType type);
		market::CSectorConstituents QuerySectorConstituents(market::SectorType type, const std::string& strSectorCode);

	private:
		std::vector<market::CSecurityInfo> m_security_infos;
		std::vector<market::CSector> m_sectors;
		std::unordered_map<std::string, market::CSectorConstituents> m_sector_constituents;
		std::chrono::steady_clock::time_point m_sector_expiry;
		std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_sector_constituent_expiry;
	};
} // namespace provider
