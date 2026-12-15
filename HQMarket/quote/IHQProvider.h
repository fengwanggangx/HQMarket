#ifndef __IHQ_PROVIDER_H__
#define __IHQ_PROVIDER_H__
#include "MarketTypes.h"
#include <functional>
#include <string>
#include <vector>
namespace market
{
	struct CProviderStatus
	{
		bool m_healthy{ false };
		std::string m_detail;
	};
	struct CQuoteSnapshot
	{
		CQuote m_quote;
		CDepth m_depth;
	};

	class IHQProvider
	{
	public:
		using _TyQuoteHandler = std::function<void(CQuote&&)>;
		using _TyDepthHandler = std::function<void(CDepth&&)>;
		virtual ~IHQProvider() = default;
		virtual const char* Name() const = 0;
		virtual bool Initialize() = 0;
		virtual bool Supports(Exchange exchange, Channel channel) const = 0;
		virtual std::vector<CQuoteSnapshot> QueryQuotes(const std::vector<CSecurity>& securities) = 0;
		virtual std::vector<CIntradayPoint> QueryIntraday(const CSecurity& security, std::int64_t begin, std::int64_t end, CProviderStatus& status) = 0;
		virtual std::vector<CBar> QueryBars(const CSecurity& security, Channel channel, std::int64_t begin, std::int64_t end, CProviderStatus* status) = 0;
		virtual void Stop() = 0;
	};
} // namespace market
#endif
