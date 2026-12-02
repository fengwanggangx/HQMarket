#ifndef __CAKSHARE_PROVIDER_H__
#define __CAKSHARE_PROVIDER_H__
#include "../quote/IMarketProvider.h"
#include <chrono>
#include <mutex>
#include <unordered_map>
namespace provider
{
	class CAkShareProvider final : public market::IMarketProvider
	{
	public:
		~CAkShareProvider() override;
		const char* Name() const override;
		bool Initialize() override;
		bool Subscribe(const std::vector<market::CChannelInfo>&) override;
		bool Unsubscribe(const std::vector<market::CChannelInfo>&) override;
		std::vector<market::CBar> QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime) override
		{
			return QueryBars(security, channel, nBeginTime, nEndTime, nullptr);
		}
		std::vector<market::CBar> QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t nBeginTime, std::int64_t nEndTime, market::CProviderStatus* queryStatus);
		market::CProviderStatus GetStatus() const override;
		void SetQuoteHandler(_TyQuoteHandler) override;
		void SetDepthHandler(_TyDepthHandler) override;
		void Stop() override;
		std::vector<market::CSecurityInfo> QuerySecurityInfos() const;
		bool RefreshSecurityInfos(bool marketScanEnabled = false);
		void PopulateSecurityAliases(std::vector<market::CSecurityInfo>& securityInfos);
		std::vector<market::CSector> QuerySectors(market::SectorType type);
		market::CSectorConstituents QuerySectorConstituents(market::SectorType type, const std::string& strSectorCode);

	private:
		mutable std::mutex m_state_mutex;
		mutable std::mutex m_status_mutex;
		market::CProviderStatus m_status;
		void SetStatus(market::CProviderStatus status);
		void* m_provider{ nullptr };
		std::vector<market::CSecurityInfo> m_security_infos;
		std::vector<market::CSector> m_sectors;
		std::unordered_map<std::string, market::CSectorConstituents> m_sector_constituents;
		std::chrono::steady_clock::time_point m_sector_expiry;
		std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_sector_constituent_expiry;
	};
} // namespace provider
#endif
