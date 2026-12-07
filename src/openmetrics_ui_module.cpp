// openmetrics_ui_module.cpp — Qt-free C++20 Logos Core provider for `openmetrics_ui_backend`.
//
// Runs inside `logos-module-host` under `placement: "sandbox"`, `permissions: []`.
// Eliminates `curl | tar` binary downloads and `QProcess` spawning ([SEC-0010]).

#include "logos_openmetrics_client.hpp"
#include "openmetrics_ui_backend.hpp"
#include "openmetrics_ui_engine.hpp"

#include <memory>
#include <span>
#include <string_view>

namespace {

using namespace ::logos::sdk;
using ::logos::module::OpenmetricsUiBackendBase;
using ::openmetrics_ui_backend::EngineCallbacks;
using ::openmetrics_ui_backend::LogosOpenmetricsClient;
using ::openmetrics_ui_backend::OpenmetricsUiEngine;

class OpenmetricsUiBackendModule final : public OpenmetricsUiBackendBase {
public:
    explicit OpenmetricsUiBackendModule(const Services& svc)
        : client_(std::make_shared<LogosOpenmetricsClient>(svc)),
          engine_(client_, make_callbacks(svc)) {}

    void destroy() noexcept override {
        if (client_) client_->close();
    }

    Result<::openmetrics_ui::Get_view_state_response> get_view_state(
        Invocation&, const ::openmetrics_ui::Get_view_state_request&) override {
        return engine_.get_view_state();
    }

    Result<::openmetrics_ui::Targets_snapshot_response> targets_snapshot(
        Invocation&, const ::openmetrics_ui::Targets_snapshot_request& req) override {
        return engine_.targets_snapshot(req);
    }

    Result<::openmetrics_ui::Metrics_snapshot_response> metrics_snapshot(
        Invocation&, const ::openmetrics_ui::Metrics_snapshot_request& req) override {
        return engine_.metrics_snapshot(req);
    }

    Result<::openmetrics_ui::Series_history_response> series_history(
        Invocation&, const ::openmetrics_ui::Series_history_request& req) override {
        return engine_.series_history(req);
    }

    Result<::openmetrics_ui::History_snapshot_response> history_snapshot(
        Invocation&, const ::openmetrics_ui::History_snapshot_request& req) override {
        return engine_.history_snapshot(req);
    }

    Result<::openmetrics_ui::Start_exporter_response> start_exporter(
        Invocation&, const ::openmetrics_ui::Start_exporter_request&) override {
        return engine_.start_exporter();
    }

    Result<::openmetrics_ui::Stop_exporter_response> stop_exporter(
        Invocation&, const ::openmetrics_ui::Stop_exporter_request&) override {
        return engine_.stop_exporter();
    }

    Result<::openmetrics_ui::Refresh_info_response> refresh_info(
        Invocation&, const ::openmetrics_ui::Refresh_info_request&) override {
        return engine_.refresh_info();
    }

    Result<::openmetrics_ui::Scrape_now_response> scrape_now(
        Invocation&, const ::openmetrics_ui::Scrape_now_request&) override {
        return engine_.scrape_now();
    }

    Result<::openmetrics_ui::Collect_target_metrics_response> collect_target_metrics(
        Invocation&, const ::openmetrics_ui::Collect_target_metrics_request& req) override {
        return engine_.collect_target_metrics(req);
    }

    Result<::openmetrics_ui::Set_poll_interval_response> set_poll_interval(
        Invocation&, const ::openmetrics_ui::Set_poll_interval_request& req) override {
        return engine_.set_poll_interval(req);
    }

    Result<::openmetrics_ui::Set_filter_response> set_filter(
        Invocation&, const ::openmetrics_ui::Set_filter_request& req) override {
        return engine_.set_filter(req);
    }

    Result<::openmetrics_ui::Clear_history_response> clear_history(
        Invocation&, const ::openmetrics_ui::Clear_history_request&) override {
        return engine_.clear_history();
    }

private:
    static EngineCallbacks make_callbacks(const Services& svc) {
        EngineCallbacks cb;
        cb.on_view_state_changed = [svc](const ::openmetrics_ui::View_state_changed_event& ev) {
            (void)svc.publish("openmetrics_ui.view_state_changed_event", ev);
        };
        cb.on_error = [svc](const ::openmetrics_ui::Error_event& ev) {
            (void)svc.publish("openmetrics_ui.error_event", ev);
        };
        cb.on_targets_delta = [svc](std::string_view event_id, std::span<const std::uint8_t> bytes) {
            return svc.publish_encoded(event_id, bytes);
        };
        cb.on_metrics_delta = [svc](std::string_view event_id, std::span<const std::uint8_t> bytes) {
            return svc.publish_encoded(event_id, bytes);
        };
        return cb;
    }

    std::shared_ptr<LogosOpenmetricsClient> client_;
    OpenmetricsUiEngine engine_;
};

}  // namespace

namespace logos {
namespace module LOGOS_SDK_HIDDEN {

::logos::sdk::Result<std::unique_ptr<OpenmetricsUiBackendBase>> create_openmetrics_ui_backend(
    const ::logos::sdk::ModuleInit& init) {
    return std::unique_ptr<OpenmetricsUiBackendBase>(std::make_unique<OpenmetricsUiBackendModule>(init.services));
}

}  // namespace module
}  // namespace logos
