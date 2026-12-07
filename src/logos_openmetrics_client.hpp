#ifndef LOGOS_OPENMETRICS_UI_LOGOS_CLIENT_HPP
#define LOGOS_OPENMETRICS_UI_LOGOS_CLIENT_HPP

#include "openmetrics_client_iface.hpp"

#include <logos/sdk/consumer.hpp>
#include <logos/sdk/provider.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace openmetrics_ui_backend {

// Concrete `IOpenmetricsClient` communicating over Logos Core Runtime routes with:
//   1. `openmetrics_module` v1 (`openmetrics.start`, `stop`, `get_info`, `scrape`)
//   2. Direct `lcn.metrics_source` targets (`collect_metrics`, `collect_open_metrics_text`)
class LogosOpenmetricsClient final : public IOpenmetricsClient {
public:
    explicit LogosOpenmetricsClient(const ::logos::sdk::Services& services,
                                    std::uint64_t call_timeout_ms = 10000u);
    ~LogosOpenmetricsClient() override;

    void close() noexcept;

    ClientResult<ExporterStartInfo> start_exporter() override;
    ClientResult<Unit> stop_exporter() override;
    ClientResult<ExporterInfo> get_info() override;
    ClientResult<std::string> scrape() override;

    ClientResult<std::vector<CollectedMetric>> collect_target_data(const std::string& target_name) override;
    ClientResult<std::string> collect_target_text(const std::string& target_name) override;

private:
    struct CachedRoute {
        ::logos::sdk::Route route;
        std::shared_ptr<std::atomic<bool>> alive;
    };

    ::logos::sdk::Result<::logos::sdk::Route> ensure_openmetrics_route(bool* was_cached = nullptr);
    void invalidate_openmetrics_route(std::uint64_t route_id) noexcept;

    ::logos::sdk::Result<::logos::sdk::Route> ensure_target_route(const std::string& target_name,
                                                                  bool* was_cached = nullptr);
    void invalidate_target_route(const std::string& target_name, std::uint64_t route_id) noexcept;

    template <class Resp, class PrepareFn>
    ::logos::sdk::Result<Resp> call_prepared(PrepareFn&& prepare_fn, std::uint64_t timeout_ms);
    template <class Resp, class PrepareFn>
    ::logos::sdk::Result<Resp> invoke_openmetrics(PrepareFn&& prepare_fn, std::uint64_t timeout_ms);

    ::logos::sdk::RouteSet route_set_;
    std::vector<std::uint8_t> openmetrics_schema_cbor_;
    std::vector<std::uint8_t> metrics_source_schema_cbor_;
    std::uint64_t timeout_ms_ = 10000u;
    std::atomic<bool> closed_{false};

    mutable std::mutex route_open_mu_;
    mutable std::mutex route_mu_;
    std::optional<CachedRoute> openmetrics_route_;
    std::unordered_map<std::string, CachedRoute> target_routes_;
};

}  // namespace openmetrics_ui_backend

#endif  // LOGOS_OPENMETRICS_UI_LOGOS_CLIENT_HPP
