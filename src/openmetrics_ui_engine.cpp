#include "openmetrics_ui_engine.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace openmetrics_ui_backend {

namespace {

template <class T>
concept HasFailureField = requires(T t) { t.failure; };

template <class Resp, class Fn>
Resp make_ok_resp(Fn&& fill) {
    Resp resp;
    using Var = decltype(resp.arm);
    using T0 = std::variant_alternative_t<0, Var>;
    if constexpr (!HasFailureField<T0>) {
        auto& ok = resp.arm.template emplace<0>();
        fill(ok);
    } else {
        auto& ok = resp.arm.template emplace<1>();
        fill(ok);
    }
    return resp;
}

template <class Resp>
Resp make_err_resp(::openmetrics_ui::Failure f) {
    Resp resp;
    using Var = decltype(resp.arm);
    using T0 = std::variant_alternative_t<0, Var>;
    if constexpr (HasFailureField<T0>) {
        resp.arm.template emplace<0>().failure = std::move(f);
    } else {
        resp.arm.template emplace<1>().failure = std::move(f);
    }
    return resp;
}

std::string clamp_str(std::string s, std::size_t max_len) {
    if (s.size() > max_len) s.resize(max_len);
    return s;
}

std::string to_lower_copy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool contains_icase(std::string_view hay, const std::string& needle_lower) {
    if (needle_lower.empty()) return true;
    const std::string h = to_lower_copy(hay);
    return h.find(needle_lower) != std::string::npos;
}

bool is_storage_module(std::string_view mod) {
    const std::string m = to_lower_copy(mod);
    return m == "storage" || m == "storage_module" || m == "logos_storage" || m.find("storage") != std::string::npos;
}

bool is_delivery_module(std::string_view mod) {
    const std::string m = to_lower_copy(mod);
    return m == "delivery" || m == "delivery_module" || m == "logos_delivery" || m == "waku" ||
           m.find("delivery") != std::string::npos;
}

bool is_blockchain_module(std::string_view mod) {
    const std::string m = to_lower_copy(mod);
    return m == "blockchain" || m == "blockchain_module" || m == "logos_blockchain" || m == "nomos" ||
           m.find("blockchain") != std::string::npos;
}

}  // namespace

OpenmetricsUiEngine::OpenmetricsUiEngine(std::shared_ptr<IOpenmetricsClient> client,
                                         EngineCallbacks callbacks,
                                         ClockFn clock_ms,
                                         EngineLimits limits)
    : client_(std::move(client)),
      callbacks_(std::move(callbacks)),
      clock_ms_(clock_ms ? std::move(clock_ms) : ClockFn(&OpenmetricsUiEngine::default_clock_ms)),
      limits_(limits) {
    state_.running = false;
    state_.listen_host = "127.0.0.1";
    state_.port = 0u;
    state_.targets_total = 0u;
    state_.samples_total = 0u;
    state_.poll_interval_ms = 5000u;
    state_.last_scrape_ms = 0u;
    state_.storage_series = 0u;
    state_.delivery_series = 0u;
    state_.blockchain_series = 0u;
    state_.storage_peers = 0u;
    state_.delivery_peers = 0u;
    state_.blockchain_tip_slot = 0u;

    if (callbacks_.on_targets_delta) {
        targets_.bind_raw_publisher(callbacks_.on_targets_delta, "openmetrics_ui.targets_delta_event");
    }
    if (callbacks_.on_metrics_delta) {
        metrics_.bind_raw_publisher(callbacks_.on_metrics_delta, "openmetrics_ui.metrics_delta_event");
    }
}

std::uint64_t OpenmetricsUiEngine::default_clock_ms() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string OpenmetricsUiEngine::build_scrape_url(const std::string& host, std::uint16_t port) {
    if (host.empty() || port == 0u) return {};
    const bool is_ipv6 = (host.find(':') != std::string::npos);
    std::string url = "http://";
    if (is_ipv6) url += "[" + host + "]";
    else url += host;
    url += ":" + std::to_string(port) + "/metrics";
    return clamp_str(std::move(url), 256u);
}

::openmetrics_ui::Metric_kind OpenmetricsUiEngine::parse_metric_kind(const std::string& kind) noexcept {
    if (kind == "counter") return ::openmetrics_ui::Metric_kind::Counter;
    if (kind == "gauge") return ::openmetrics_ui::Metric_kind::Gauge;
    if (kind == "histogram") return ::openmetrics_ui::Metric_kind::Histogram;
    if (kind == "gaugehistogram") return ::openmetrics_ui::Metric_kind::Gaugehistogram;
    if (kind == "summary") return ::openmetrics_ui::Metric_kind::Summary;
    if (kind == "info") return ::openmetrics_ui::Metric_kind::Info;
    if (kind == "stateset") return ::openmetrics_ui::Metric_kind::Stateset;
    return ::openmetrics_ui::Metric_kind::Unknown;
}

::openmetrics_ui::Failure OpenmetricsUiEngine::make_failure(const ClientError& err) {
    ::openmetrics_ui::Failure f;
    f.code = err.code.empty() ? "failed" : clamp_str(err.code, 64u);
    if (!err.detail.empty()) f.detail = clamp_str(err.detail, 512u);
    return f;
}

std::uint64_t OpenmetricsUiEngine::parse_u64_clamped(const std::string& value_text) noexcept {
    char* end = nullptr;
    const double v = std::strtod(value_text.c_str(), &end);
    if (end == value_text.c_str() || !std::isfinite(v) || v <= 0.0) return 0u;
    if (v >= static_cast<double>(UINT64_MAX)) return UINT64_MAX;
    return static_cast<std::uint64_t>(v);
}

void OpenmetricsUiEngine::record_error(const std::string& code, const std::string& detail) {
    const std::string msg = detail.empty() ? code : (code + ": " + detail);
    ::openmetrics_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.last_error = clamp_str(msg, 512u);
        ev.last_error = state_.last_error;
    }
    emit_state_change(ev);
    if (callbacks_.on_error) {
        ::openmetrics_ui::Error_event err_ev;
        err_ev.code = code.empty() ? "failed" : clamp_str(code, 64u);
        err_ev.message = clamp_str(msg, 512u);
        callbacks_.on_error(err_ev);
    }
}

void OpenmetricsUiEngine::emit_state_change(const ::openmetrics_ui::View_state_changed_event& ev) const {
    if (callbacks_.on_view_state_changed) {
        callbacks_.on_view_state_changed(ev);
    }
}

::openmetrics_ui::Get_view_state_response OpenmetricsUiEngine::get_view_state() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
}

::openmetrics_ui::Targets_snapshot_response OpenmetricsUiEngine::targets_snapshot(
    const ::openmetrics_ui::Targets_snapshot_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto snap = targets_.snapshot(req.offset.value_or(0u), req.limit.value_or(0u));
    ::openmetrics_ui::Targets_snapshot_response resp;
    resp.revision = snap.revision;
    resp.total = snap.total_count;
    resp.rows = snap.rows;
    return resp;
}

::openmetrics_ui::Metrics_snapshot_response OpenmetricsUiEngine::metrics_snapshot(
    const ::openmetrics_ui::Metrics_snapshot_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto snap = metrics_.snapshot(req.offset.value_or(0u), req.limit.value_or(0u));
    ::openmetrics_ui::Metrics_snapshot_response resp;
    resp.revision = snap.revision;
    resp.total = snap.total_count;
    resp.rows = snap.rows;
    return resp;
}

::openmetrics_ui::Series_history_response OpenmetricsUiEngine::series_history(
    const ::openmetrics_ui::Series_history_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = history_.find(req.series_id);
    if (it == history_.end()) {
        return make_err_resp<::openmetrics_ui::Series_history_response>(
            {"not-found", "no history recorded for series_id"});
    }
    const auto& ring = it->second;
    const std::size_t max_pts =
        req.max_points.has_value() && *req.max_points > 0u ? static_cast<std::size_t>(*req.max_points) : ring.points.size();
    const std::size_t start = ring.points.size() > max_pts ? (ring.points.size() - max_pts) : 0u;
    std::vector<::openmetrics_ui::History_point> pts(ring.points.begin() + static_cast<std::ptrdiff_t>(start),
                                                     ring.points.end());

    return make_ok_resp<::openmetrics_ui::Series_history_response>([&](auto& ok) {
        ok.series_id = ring.series_id;
        ok.name = ring.name;
        ok.module_label = ring.module_label;
        ok.points = std::move(pts);
    });
}

::openmetrics_ui::History_snapshot_response OpenmetricsUiEngine::history_snapshot(
    const ::openmetrics_ui::History_snapshot_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    ::openmetrics_ui::History_snapshot_response resp;
    const std::string mod_filter = req.module_label.value_or("");
    const std::size_t max_pts =
        req.max_points.has_value() && *req.max_points > 0u ? static_cast<std::size_t>(*req.max_points) : limits_.max_points_per_series;

    for (const std::string& sid : history_order_) {
        auto it = history_.find(sid);
        if (it == history_.end()) continue;
        const auto& ring = it->second;
        if (!mod_filter.empty() && ring.module_label != mod_filter) continue;

        ::openmetrics_ui::Series_history_entry entry;
        entry.series_id = ring.series_id;
        entry.name = ring.name;
        entry.module_label = ring.module_label;
        const std::size_t start = ring.points.size() > max_pts ? (ring.points.size() - max_pts) : 0u;
        entry.points.assign(ring.points.begin() + static_cast<std::ptrdiff_t>(start), ring.points.end());
        resp.series.push_back(std::move(entry));
    }
    return resp;
}

bool OpenmetricsUiEngine::matches_filter_locked(const ::openmetrics_ui::Metric_row& row) const {
    if (!state_.filter_module.empty() && row.module_label != state_.filter_module) {
        return false;
    }
    if (!state_.filter_query.empty()) {
        const std::string needle = to_lower_copy(state_.filter_query);
        if (!contains_icase(row.name, needle) && !contains_icase(row.help, needle) &&
            !contains_icase(row.labels_text, needle) && !contains_icase(row.module_label, needle)) {
            return false;
        }
    }
    return true;
}

void OpenmetricsUiEngine::rebuild_filtered_metrics_locked() {
    std::vector<::openmetrics_ui::Metric_row> filtered;
    filtered.reserve(all_samples_.size());
    for (const auto& row : all_samples_) {
        if (matches_filter_locked(row)) filtered.push_back(row);
    }
    metrics_.reset(std::move(filtered));
}

void OpenmetricsUiEngine::recompute_summaries_locked(::openmetrics_ui::View_state_changed_event& ev) {
    std::map<std::string, ::openmetrics_ui::Module_summary> by_mod;
    std::uint32_t storage_series = 0u;
    std::uint32_t delivery_series = 0u;
    std::uint32_t blockchain_series = 0u;
    std::uint64_t storage_peers = 0u;
    std::uint64_t delivery_peers = 0u;
    std::uint64_t blockchain_tip_slot = 0u;

    auto is_peer_count_metric = [](const std::string& lname) {
        if (lname.ends_with("_created") || lname.ends_with("_total") ||
            lname.ends_with("_bucket") || lname.ends_with("_count") || lname.ends_with("_sum")) {
            return false;
        }
        return lname == "libp2p_peers" ||
               lname.ends_with("_connected_peers") ||
               lname.find("connected_peers") != std::string::npos ||
               lname.ends_with("_peer_count") ||
               lname.ends_with("_num_peers");
    };

    for (const auto& row : all_samples_) {
        const std::string mod = row.module_label.empty() ? "unlabeled" : row.module_label;
        auto& sum = by_mod[mod];
        if (sum.module_name.empty()) {
            sum.module_name = clamp_str(mod, 128u);
            sum.healthy = true;
            sum.primary_metric_name = clamp_str(row.name, 128u);
            sum.primary_metric_value = clamp_str(row.value_text, 64u);
        }
        ++sum.series_total;

        const std::string lname = to_lower_copy(row.name);
        if (is_storage_module(mod)) {
            ++storage_series;
            if (is_peer_count_metric(lname)) {
                storage_peers = std::max(storage_peers, parse_u64_clamped(row.value_text));
                sum.primary_metric_name = clamp_str(row.name, 128u);
                sum.primary_metric_value = clamp_str(row.value_text, 64u);
            }
        }
        if (is_delivery_module(mod)) {
            ++delivery_series;
            if (is_peer_count_metric(lname)) {
                delivery_peers = std::max(delivery_peers, parse_u64_clamped(row.value_text));
                sum.primary_metric_name = clamp_str(row.name, 128u);
                sum.primary_metric_value = clamp_str(row.value_text, 64u);
            }
        }
        if (is_blockchain_module(mod)) {
            ++blockchain_series;
            if (!lname.ends_with("_created") &&
                (lname.find("slot") != std::string::npos || lname.find("height") != std::string::npos ||
                 lname.find("tip") != std::string::npos)) {
                blockchain_tip_slot = std::max(blockchain_tip_slot, parse_u64_clamped(row.value_text));
                sum.primary_metric_name = clamp_str(row.name, 128u);
                sum.primary_metric_value = clamp_str(row.value_text, 64u);
            }
        }
    }

    std::vector<::openmetrics_ui::Module_summary> summaries;
    summaries.reserve(by_mod.size());
    for (auto& [_, s] : by_mod) summaries.push_back(std::move(s));

    // Update target rows' series_total & last_scrape_ms if targets exist
    if (!targets_.empty()) {
        auto rows = targets_.rows();
        bool changed = false;
        for (auto& tr : rows) {
            auto it = by_mod.find(tr.label);
            const std::uint32_t cnt = (it != by_mod.end()) ? it->second.series_total : 0u;
            if (tr.series_total != cnt || tr.last_scrape_ms != state_.last_scrape_ms) {
                tr.series_total = cnt;
                tr.last_scrape_ms = state_.last_scrape_ms;
                tr.healthy = (cnt > 0u);
                changed = true;
            }
        }
        if (changed) targets_.reset(std::move(rows));
    }

    state_.samples_total = static_cast<std::uint32_t>(all_samples_.size());
    state_.storage_series = storage_series;
    state_.delivery_series = delivery_series;
    state_.blockchain_series = blockchain_series;
    state_.storage_peers = storage_peers;
    state_.delivery_peers = delivery_peers;
    state_.blockchain_tip_slot = blockchain_tip_slot;
    state_.summaries = std::move(summaries);

    ev.samples_total = state_.samples_total;
    ev.last_scrape_ms = state_.last_scrape_ms;
    ev.storage_series = state_.storage_series;
    ev.delivery_series = state_.delivery_series;
    ev.blockchain_series = state_.blockchain_series;
    ev.storage_peers = state_.storage_peers;
    ev.delivery_peers = state_.delivery_peers;
    ev.blockchain_tip_slot = state_.blockchain_tip_slot;
    ev.summaries = state_.summaries;
}

void OpenmetricsUiEngine::ingest_samples_locked(const std::vector<ParsedSample>& samples,
                                                std::uint64_t now_ms,
                                                bool replace_all,
                                                const std::string& replace_module_label) {
    if (replace_all) {
        all_samples_.clear();
    } else if (!replace_module_label.empty()) {
        all_samples_.erase(
            std::remove_if(all_samples_.begin(), all_samples_.end(),
                           [&](const ::openmetrics_ui::Metric_row& r) { return r.module_label == replace_module_label; }),
            all_samples_.end());
    }

    for (const auto& s : samples) {
        ::openmetrics_ui::Metric_row row;
        row.series_id = clamp_str(s.series_id, 256u);
        row.name = clamp_str(s.name, 128u);
        row.module_label = clamp_str(s.module_label, 128u);
        row.kind = parse_metric_kind(s.kind);
        row.help = clamp_str(s.help, 512u);
        row.labels_text = clamp_str(s.labels_text, 512u);
        row.value_text = clamp_str(s.value_text.empty() ? "0" : s.value_text, 64u);
        row.updated_ms = s.timestamp_ms.value_or(now_ms);
        all_samples_.push_back(row);

        // Append to bounded time-series ring buffer
        auto it = history_.find(row.series_id);
        if (it == history_.end()) {
            while (history_order_.size() >= limits_.max_history_series && !history_order_.empty()) {
                history_.erase(history_order_.front());
                history_order_.pop_front();
            }
            SeriesRing ring;
            ring.series_id = row.series_id;
            ring.name = row.name;
            ring.module_label = row.module_label;
            auto [ins_it, _] = history_.emplace(row.series_id, std::move(ring));
            history_order_.push_back(row.series_id);
            it = ins_it;
        }
        auto& pts = it->second.points;
        pts.push_back({row.updated_ms, row.value_text});
        while (pts.size() > limits_.max_points_per_series) {
            pts.pop_front();
        }
    }

    state_.last_scrape_ms = now_ms;
    rebuild_filtered_metrics_locked();
}

::openmetrics_ui::Start_exporter_response OpenmetricsUiEngine::start_exporter() {
    if (!client_) {
        return make_err_resp<::openmetrics_ui::Start_exporter_response>(
            {"unavailable", "openmetrics client not configured"});
    }
    auto res = client_->start_exporter();
    if (!res.ok) {
        record_error(res.error.code, res.error.detail);
        return make_err_resp<::openmetrics_ui::Start_exporter_response>(make_failure(res.error));
    }

    const std::string host = clamp_str(res.value.listen_host, 64u);
    const std::string url = build_scrape_url(host, res.value.port);
    ::openmetrics_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.running = true;
        state_.listen_host = host;
        state_.port = res.value.port;
        state_.scrape_url = url;
        state_.last_error.clear();
        ev.running = true;
        ev.listen_host = host;
        ev.port = res.value.port;
        ev.scrape_url = url;
        ev.last_error = state_.last_error;
    }
    emit_state_change(ev);

    return make_ok_resp<::openmetrics_ui::Start_exporter_response>([&](auto& ok) {
        ok.running = true;
        ok.listen_host = host;
        ok.port = res.value.port;
        ok.scrape_url = url;
    });
}

::openmetrics_ui::Stop_exporter_response OpenmetricsUiEngine::stop_exporter() {
    if (!client_) {
        return make_err_resp<::openmetrics_ui::Stop_exporter_response>(
            {"unavailable", "openmetrics client not configured"});
    }
    auto res = client_->stop_exporter();
    if (!res.ok) {
        record_error(res.error.code, res.error.detail);
        return make_err_resp<::openmetrics_ui::Stop_exporter_response>(make_failure(res.error));
    }

    ::openmetrics_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.running = false;
        state_.scrape_url.clear();
        ev.running = false;
        ev.scrape_url = state_.scrape_url;
    }
    emit_state_change(ev);

    return make_ok_resp<::openmetrics_ui::Stop_exporter_response>([](auto& ok) { ok.running = false; });
}

::openmetrics_ui::Refresh_info_response OpenmetricsUiEngine::refresh_info() {
    if (!client_) {
        return make_err_resp<::openmetrics_ui::Refresh_info_response>(
            {"unavailable", "openmetrics client not configured"});
    }
    auto res = client_->get_info();
    if (!res.ok) {
        record_error(res.error.code, res.error.detail);
        return make_err_resp<::openmetrics_ui::Refresh_info_response>(make_failure(res.error));
    }

    const std::string host = clamp_str(res.value.listen_host, 64u);
    const std::string url = res.value.running ? build_scrape_url(host, res.value.port) : std::string{};

    ::openmetrics_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        std::unordered_map<std::string, std::uint32_t> existing_series;
        for (const auto& s : state_.summaries) existing_series[s.module_name] = s.series_total;

        std::vector<::openmetrics_ui::Target_row> trows;
        trows.reserve(res.value.targets.size());
        for (const auto& t : res.value.targets) {
            ::openmetrics_ui::Target_row row;
            row.name = clamp_str(t.name, 128u);
            row.label = clamp_str(t.label, 128u);
            row.format = t.rendered_text ? ::openmetrics_ui::Target_format::Text : ::openmetrics_ui::Target_format::Data;
            row.series_total = existing_series.contains(row.label) ? existing_series[row.label] : 0u;
            row.last_scrape_ms = state_.last_scrape_ms;
            row.healthy = res.value.running;
            trows.push_back(std::move(row));
        }
        targets_.reset(std::move(trows));

        state_.running = res.value.running;
        state_.listen_host = host;
        state_.port = res.value.port;
        state_.scrape_url = url;
        state_.targets_total = static_cast<std::uint32_t>(targets_.size());
        state_.last_error.clear();

        ev.running = state_.running;
        ev.listen_host = state_.listen_host;
        ev.port = state_.port;
        ev.scrape_url = state_.scrape_url;
        ev.targets_total = state_.targets_total;
        ev.last_error = state_.last_error;
    }
    emit_state_change(ev);

    return make_ok_resp<::openmetrics_ui::Refresh_info_response>([&](auto& ok) {
        ok.running = res.value.running;
        ok.listen_host = host;
        ok.port = res.value.port;
        ok.scrape_url = url;
        ok.targets_total = static_cast<std::uint32_t>(res.value.targets.size());
    });
}

::openmetrics_ui::Scrape_now_response OpenmetricsUiEngine::scrape_now() {
    if (!client_) {
        return make_err_resp<::openmetrics_ui::Scrape_now_response>(
            {"unavailable", "openmetrics client not configured"});
    }
    auto res = client_->scrape();
    if (!res.ok) {
        record_error(res.error.code, res.error.detail);
        return make_err_resp<::openmetrics_ui::Scrape_now_response>(make_failure(res.error));
    }

    const std::uint64_t now_ms = clock_ms_();
    const auto parsed = parse_openmetrics_text(res.value);
    const std::uint32_t raw_bytes = static_cast<std::uint32_t>(res.value.size());

    ::openmetrics_ui::View_state_changed_event ev;
    std::uint32_t targets_total = 0u;
    std::uint32_t samples_total = 0u;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ingest_samples_locked(parsed.samples, now_ms, /*replace_all=*/true, "");

        // If `targets_` has not been populated via `refresh_info`, synthesize target rows from discovered modules
        if (targets_.empty()) {
            std::map<std::string, std::uint32_t> discovered;
            for (const auto& s : parsed.samples) {
                if (!s.module_label.empty()) ++discovered[s.module_label];
            }
            std::vector<::openmetrics_ui::Target_row> trows;
            trows.reserve(discovered.size());
            for (const auto& [mod, cnt] : discovered) {
                ::openmetrics_ui::Target_row tr;
                tr.name = clamp_str(mod, 128u);
                tr.label = clamp_str(mod, 128u);
                tr.format = ::openmetrics_ui::Target_format::Data;
                tr.series_total = cnt;
                tr.last_scrape_ms = now_ms;
                tr.healthy = true;
                trows.push_back(std::move(tr));
            }
            if (!trows.empty()) {
                targets_.reset(std::move(trows));
                state_.targets_total = static_cast<std::uint32_t>(targets_.size());
                ev.targets_total = state_.targets_total;
            }
        }

        state_.last_error.clear();
        ev.last_error = state_.last_error;
        recompute_summaries_locked(ev);
        targets_total = state_.targets_total;
        samples_total = state_.samples_total;
    }
    emit_state_change(ev);

    return make_ok_resp<::openmetrics_ui::Scrape_now_response>([&](auto& ok) {
        ok.samples_total = samples_total;
        ok.targets_total = targets_total;
        ok.scraped_at_ms = now_ms;
        ok.raw_bytes = raw_bytes;
    });
}

::openmetrics_ui::Collect_target_metrics_response OpenmetricsUiEngine::collect_target_metrics(
    const ::openmetrics_ui::Collect_target_metrics_request& req) {
    if (!client_) {
        return make_err_resp<::openmetrics_ui::Collect_target_metrics_response>(
            {"unavailable", "openmetrics client not configured"});
    }

    const bool use_text = (req.format.has_value() && *req.format == ::openmetrics_ui::Target_format::Text);
    const std::uint64_t now_ms = clock_ms_();
    std::vector<ParsedSample> parsed_samples;

    if (use_text) {
        auto res = client_->collect_target_text(req.target_name);
        if (!res.ok) {
            record_error(res.error.code, res.error.detail);
            return make_err_resp<::openmetrics_ui::Collect_target_metrics_response>(make_failure(res.error));
        }
        auto pr = parse_openmetrics_text(res.value);
        for (auto& s : pr.samples) {
            if (s.module_label.empty()) {
                s.module_label = req.target_name;
                s.labels.push_back({"module", req.target_name});
                auto [sid, ltxt] = format_series_identity(s.name, s.labels);
                s.series_id = std::move(sid);
                s.labels_text = std::move(ltxt);
            }
        }
        parsed_samples = std::move(pr.samples);
    } else {
        auto res = client_->collect_target_data(req.target_name);
        if (!res.ok) {
            record_error(res.error.code, res.error.detail);
            return make_err_resp<::openmetrics_ui::Collect_target_metrics_response>(make_failure(res.error));
        }
        parsed_samples.reserve(res.value.size());
        for (const auto& m : res.value) {
            ParsedSample s;
            s.name = m.name;
            s.family_name = m.name;
            s.kind = m.kind.empty() ? "unknown" : m.kind;
            s.help = m.help;
            s.value_text = m.value;
            s.module_label = req.target_name;
            s.labels = m.labels;
            bool has_module_lbl = false;
            for (auto& lbl : s.labels) {
                if (lbl.name == "module") {
                    lbl.value = req.target_name;
                    has_module_lbl = true;
                }
            }
            if (!has_module_lbl) s.labels.push_back({"module", req.target_name});
            auto [sid, ltxt] = format_series_identity(s.name, s.labels);
            s.series_id = std::move(sid);
            s.labels_text = std::move(ltxt);
            parsed_samples.push_back(std::move(s));
        }
    }

    ::openmetrics_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ingest_samples_locked(parsed_samples, now_ms, /*replace_all=*/false, req.target_name);

        // Ensure target row exists and reflects updated sample count
        bool found_target = false;
        const auto& rows = targets_.rows();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].name == req.target_name || rows[i].label == req.target_name) {
                auto upd = rows[i];
                upd.series_total = static_cast<std::uint32_t>(parsed_samples.size());
                upd.last_scrape_ms = now_ms;
                upd.healthy = true;
                targets_.update(i, std::move(upd), {"series_total", "last_scrape_ms", "healthy"});
                found_target = true;
                break;
            }
        }
        if (!found_target) {
            ::openmetrics_ui::Target_row tr;
            tr.name = clamp_str(req.target_name, 128u);
            tr.label = clamp_str(req.target_name, 128u);
            tr.format = use_text ? ::openmetrics_ui::Target_format::Text : ::openmetrics_ui::Target_format::Data;
            tr.series_total = static_cast<std::uint32_t>(parsed_samples.size());
            tr.last_scrape_ms = now_ms;
            tr.healthy = true;
            targets_.push_back(std::move(tr));
            state_.targets_total = static_cast<std::uint32_t>(targets_.size());
            ev.targets_total = state_.targets_total;
        }

        state_.last_error.clear();
        ev.last_error = state_.last_error;
        recompute_summaries_locked(ev);
    }
    emit_state_change(ev);

    return make_ok_resp<::openmetrics_ui::Collect_target_metrics_response>([&](auto& ok) {
        ok.target_name = clamp_str(req.target_name, 128u);
        ok.samples_total = static_cast<std::uint32_t>(parsed_samples.size());
        ok.collected_at_ms = now_ms;
    });
}

::openmetrics_ui::Set_poll_interval_response OpenmetricsUiEngine::set_poll_interval(
    const ::openmetrics_ui::Set_poll_interval_request& req) {
    if (req.poll_interval_ms < limits_.min_poll_interval_ms || req.poll_interval_ms > limits_.max_poll_interval_ms) {
        return make_err_resp<::openmetrics_ui::Set_poll_interval_response>(
            {"invalid-argument", "poll_interval_ms must be between 500 and 300000"});
    }
    ::openmetrics_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.poll_interval_ms = req.poll_interval_ms;
        ev.poll_interval_ms = req.poll_interval_ms;
    }
    emit_state_change(ev);
    return make_ok_resp<::openmetrics_ui::Set_poll_interval_response>(
        [&](auto& ok) { ok.poll_interval_ms = req.poll_interval_ms; });
}

::openmetrics_ui::Set_filter_response OpenmetricsUiEngine::set_filter(const ::openmetrics_ui::Set_filter_request& req) {
    ::openmetrics_ui::View_state_changed_event ev;
    ::openmetrics_ui::Set_filter_response resp;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (req.module_label.has_value()) {
            state_.filter_module = clamp_str(*req.module_label, 128u);
            ev.filter_module = state_.filter_module;
        }
        if (req.query.has_value()) {
            state_.filter_query = clamp_str(*req.query, 128u);
            ev.filter_query = state_.filter_query;
        }
        rebuild_filtered_metrics_locked();
        resp.filter_module = state_.filter_module;
        resp.filter_query = state_.filter_query;
        resp.matched_total = static_cast<std::uint32_t>(metrics_.size());
    }
    emit_state_change(ev);
    return resp;
}

::openmetrics_ui::Clear_history_response OpenmetricsUiEngine::clear_history() {
    ::openmetrics_ui::Clear_history_response resp;
    {
        std::lock_guard<std::mutex> lock(mu_);
        resp.cleared_series = static_cast<std::uint32_t>(history_.size());
        history_.clear();
        history_order_.clear();
    }
    return resp;
}

}  // namespace openmetrics_ui_backend
