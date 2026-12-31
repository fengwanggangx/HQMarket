#pragma once
#include "../quote/IHQProvider.h"
#include <mutex>
namespace provider
{
	class CPythonHQProvider : public market::IHQProvider
	{
	public:
		~CPythonHQProvider() override;
		void Stop() override;
		bool Initialize() override;
		const char* Name() const override;
		std::vector<market::CQuoteSnapshot> QueryQuotes(const std::vector<market::CSecurity>& securities) override;
		std::vector<market::CIntradayPoint> QueryIntraday(const market::CSecurity& security, std::int64_t begin, std::int64_t end, market::CProviderStatus& status) override;
		std::vector<market::CBar> QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t begin, std::int64_t end, market::CProviderStatus* status) override;

	protected:
		CPythonHQProvider(const char* name, const char* module, const char* type);
		void* AcquireProviderLockedGil() const;
		void SetStatus(market::CProviderStatus status);
		mutable std::mutex m_state_mutex;
		void* m_provider{ nullptr };

	private:
		const char* m_name;
		const char* m_module;
		const char* m_type;
		mutable std::mutex m_status_mutex;
		market::CProviderStatus m_status;
	};
} // namespace provider
