#ifndef LOGOS_OPENMETRICS_UI_ENGINE_HPP
#define LOGOS_OPENMETRICS_UI_ENGINE_HPP

#include "openmetrics_client_iface.hpp"
#include "openmetrics_parser.hpp"
#include "openmetrics_ui_backend.hpp"

#include <logos/view/cbor_list_source.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace openmetrics_ui_backend {

struct EngineCallbacks {
    std::function<void(const ::openmetrics_ui::View_state_changed_event&)> on_view_state_changed;
    std::function<void(const ::openmetrics_ui::Error_event&)> on_error;
    logos::view::CborListSource<::openmetrics_ui::Target_row>::RawPublishFn on_targets_delta;
    logos::view::CborListSource<::openmetrics_ui::Metric_row>::RawPublishFn on_metrics_delta;
};

struct EngineLimits {
    std::size_t max_history_series = 256u;
    std::size_t max_points_per_series = 120u;
    std::uint32_t min_poll_interval_ms = 500u;
    std::uint32_t max_poll_interval_ms = 300000u;
};

class OpenmetricsUiEngine {
public:
    using ClockFn = std::function<std::uint64_t()>;

    OpenmetricsUiEngine(std::shared_ptr<IOpenmetricsClient> client,
                        EngineCallbacks callbacks = {},
                        ClockFn clock_ms = {},
                        EngineLimits limits = {});

    // View state & reactive models
    ::openmetrics_ui::Get_view_state_response get_view_state() const;
    ::openmetrics_ui::Targets_snapshot_response targets_snapshot(
        const ::openmetrics_ui::Targets_snapshot_request& req) const;
    ::openmetrics_ui::Metrics_snapshot_response metrics_snapshot(
        const ::openmetrics_ui::Metrics_snapshot_request& req) const;

    // Time-series history ring buffer queries
    ::openmetrics_ui::Series_history_response series_history(
        const ::openmetrics_ui::Series_history_request& req) const;
    ::openmetrics_ui::History_snapshot_response history_snapshot(
        const ::openmetrics_ui::History_snapshot_request& req) const;

    // Exporter & scrape operations
    ::openmetrics_ui::Start_exporter_response start_exporter();
    ::openmetrics_ui::Stop_exporter_response stop_exporter();
    ::openmetrics_ui::Refresh_info_response refresh_info();
    ::openmetrics_ui::Scrape_now_response scrape_now();
    ::openmetrics_ui::Collect_target_metrics_response collect_target_metrics(
        const ::openmetrics_ui::Collect_target_metrics_request& req);
    ::openmetrics_ui::Set_poll_interval_response set_poll_interval(
        const ::openmetrics_ui::Set_poll_interval_request& req);
    ::openmetrics_ui::Set_filter_response set_filter(const ::openmetrics_ui::Set_filter_request& req);
    ::openmetrics_ui::Clear_history_response clear_history();

private:
    struct SeriesRing {
        std::string series_id;
        std::string name;
        std::string module_label;
        std::deque<::openmetrics_ui::History_point> points;
    };

    static std::uint64_t default_clock_ms();
    static std::string build_scrape_url(const std::string& host, std::uint16_t port);
    static ::openmetrics_ui::Metric_kind parse_metric_kind(const std::string& kind) noexcept;
    static ::openmetrics_ui::Failure make_failure(const ClientError& err);
    static std::uint64_t parse_u64_clamped(const std::string& value_text) noexcept;

    void record_error(const std::string& code, const std::string& detail);
    void emit_state_change(const ::openmetrics_ui::View_state_changed_event& ev) const;

    bool matches_filter_locked(const ::openmetrics_ui::Metric_row& row) const;
    void rebuild_filtered_metrics_locked();
    void ingest_samples_locked(const std::vector<ParsedSample>& samples,
                               std::uint64_t now_ms,
                               bool replace_all,
                               const std::string& replace_module_label);
    void recompute_summaries_locked(::openmetrics_ui::View_state_changed_event& ev);

    std::shared_ptr<IOpenmetricsClient> client_;
    EngineCallbacks callbacks_;
    ClockFn clock_ms_;
    EngineLimits limits_;

    mutable std::mutex mu_;
    ::openmetrics_ui::Get_view_state_response state_;
    logos::view::CborListSource<::openmetrics_ui::Target_row> targets_;
    logos::view::CborListSource<::openmetrics_ui::Metric_row> metrics_;

    // Unfiltered current samples by insertion/canonical order
    std::vector<::openmetrics_ui::Metric_row> all_samples_;
    // Bounded time-series ring buffers keyed by `series_id`
    std::unordered_map<std::string, SeriesRing> history_;
    std::deque<std::string> history_order_;
};

}  // namespace openmetrics_ui_backend

#endif  // LOGOS_OPENMETRICS_UI_ENGINE_HPP
