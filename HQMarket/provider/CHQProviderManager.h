#ifndef HQ_PROVIDER_MANAGER_H
#define HQ_PROVIDER_MANAGER_H
#include "../quote/IHQProvider.h"
#include <memory>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <array>
#include <algorithm>
#include <sstream>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
namespace provider
{
	class CHQProviderManager final
	{
	public:
		using _TyQuoteHandler = market::IHQProvider::_TyQuoteHandler;
		using _TyDepthHandler = market::IHQProvider::_TyDepthHandler;
		using _TyScanHandler = std::function<void(bool, std::size_t, std::int64_t, std::int64_t, std::vector<market::CQuote>&&)>;

		~CHQProviderManager();

		bool Initialize();
		bool Subscribe(const std::vector<market::CChannelInfo>& subscriptions);
		bool Unsubscribe(const std::vector<market::CChannelInfo>& subscriptions);
		std::vector<market::CIntradayPoint> QueryIntraday(const market::CSecurity& security, std::int64_t begin, std::int64_t end, market::CProviderStatus& status, int days = 0);
		std::vector<market::CBar> QueryBars(const market::CSecurity& security, market::Channel channel, std::int64_t begin, std::int64_t end, market::CProviderStatus* status, std::int64_t tradedAt);
		market::CProviderStatus HistoryStatus() const;
		std::vector<market::CSector> QuerySectors(market::SectorType type);
		void PopulateSecurityAliases(std::vector<market::CSecurityInfo>& infos);
		market::CProviderStatus GetStatus() const;
		void SetQuoteHandler(_TyQuoteHandler handler);
		void SetDepthHandler(_TyDepthHandler handler);
		void Stop();
		std::string Metrics() const
		{
			std::vector<std::int64_t> samples;
			std::vector<std::int64_t> intervals;
			std::uint64_t failures = 0;
			{
				std::lock_guard<std::mutex> lock(m_state_mutex);
				samples.assign(m_request_durations.begin(), m_request_durations.begin() + m_duration_count);
				intervals.assign(m_refresh_intervals.begin(), m_refresh_intervals.begin() + m_interval_count);
				failures = m_subscription_failures;
			}
			std::ranges::sort(samples);
			std::ranges::sort(intervals);
			std::ostringstream out;
			out << "hqmarket_subscription_request_failures_total " << failures << "\n";
			for (int percentile : { 95, 99 })
			{
				out << "hqmarket_subscription_request_duration_ms{quantile=\"0." << percentile << "\"} ";
				if (samples.empty())
				{
					out << "NaN";
				}
				else
				{
					out << samples[(samples.size() * percentile + 99) / 100 - 1];
				}
				out << "\n";
				out << "hqmarket_subscription_refresh_interval_ms{quantile=\"0." << percentile << "\"} ";
				if (intervals.empty())
				{
					out << "NaN";
				}
				else
				{
					out << intervals[(intervals.size() * percentile + 99) / 100 - 1];
				}
				out << "\n";
			}
			AppendMetrics(out);
			return out.str();
		}
		void ConfigureScan(std::vector<market::CSecurity> securities, const std::filesystem::path& calendar, _TyScanHandler&& handler)
		{
			std::lock_guard<std::mutex> lock(m_state_mutex);
			m_scan_securities = std::move(securities);
			m_scan_calendar = calendar;
			m_scan_handler = std::move(handler);
			++m_scan_revision;
		}

	private:
		void Run();
		void Wait(std::chrono::milliseconds duration);
		std::size_t Poll(const std::vector<market::CSecurity>& securities, std::vector<market::CQuote>* scan = nullptr);
		static std::string MakeKey(const market::CChannelInfo& subscription);

	private:
		std::atomic_bool m_running{ false };
		std::thread m_thread;
		std::mutex m_wait_mutex;
		std::condition_variable m_wait_condition;
		mutable std::mutex m_state_mutex;
		std::unordered_map<std::string, market::CChannelInfo> m_subscriptions;
		std::vector<market::CSecurity> m_scan_securities;
		std::filesystem::path m_scan_calendar;
		_TyScanHandler m_scan_handler;
		std::uint64_t m_scan_revision{ 0 };
		_TyQuoteHandler m_quote_handler;
		_TyDepthHandler m_depth_handler;
		market::CProviderStatus m_status;
		std::array<std::int64_t, 1024> m_request_durations{};
		std::size_t m_duration_count{ 0 };
		std::size_t m_duration_cursor{ 0 };
		std::uint64_t m_subscription_failures{ 0 };
		std::array<std::int64_t, 1024> m_refresh_intervals{};
		std::size_t m_interval_count{ 0 };
		std::size_t m_interval_cursor{ 0 };
		std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_last_refresh;
		struct CRoute
		{
			market::IHQProvider* m_provider;
			market::Exchange m_exchange;
			market::Channel m_channel;
			std::string m_label;
			std::chrono::steady_clock::time_point m_retry{};
			std::uint64_t m_requests{ 0 };
			std::uint64_t m_errors{ 0 };
			int m_failures{ 0 };
			int m_pending{ 0 };
		};

		bool Acquire(CRoute& route);
		void Finish(CRoute& route, market::HQResult result);
		void AppendMetrics(std::ostringstream& out) const;
		void AddRoute(market::Exchange exchange, market::Channel channel, const char* key, const char* defaults);

		int m_threshold{ 2 };
		int m_cooldown{ 30 };
		mutable std::mutex m_route_mutex;
		market::CProviderStatus m_history_status;
		std::vector<CRoute> m_routes;
		std::vector<std::unique_ptr<market::IHQProvider>> m_providers;
		class CAkShareProvider* m_catalog{ nullptr };
	};
} // namespace provider
#endif
