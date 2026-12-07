#include "logos_openmetrics_client.hpp"

#include "lcn_NS_metrics_source_client.hpp"
#include "lcn_metrics_source_schema.hpp"
#include "openmetrics_module_client.hpp"
#include "openmetrics_module_schema.hpp"

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace openmetrics_ui_backend {

namespace {

using namespace ::logos::sdk;
using ::logos::client::LcnNSMetricsSourceClient;
using ::logos::client::OpenmetricsModuleClient;

template <class T>
concept HasFailureField = requires(T t) { t.failure; };

template <class T>
concept HasReasonField = requires(T t) { t.reason; };

template <class Enum>
std::string enum_to_wire_string(Enum value, std::string_view fallback) {
    auto enc = ::logos::sdk::encode(value);
    if (!enc) return std::string(fallback);
    auto dec = ::logos::sdk::cbor::decode(*enc);
    if (!dec || dec->kind() != ::logos::sdk::cbor::Kind::Text) return std::string(fallback);
    return std::string(dec->text_view());
}

std::string sdk_error_code_to_str(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok:
            return "ok";
        case ErrorCode::MethodNotFound:
            return "method-not-found";
        case ErrorCode::InvalidParams:
            return "invalid-argument";
        case ErrorCode::NotAuthorised:
            return "not-authorised";
        case ErrorCode::Transport:
            return "transport";
        case ErrorCode::Timeout:
            return "timed-out";
        case ErrorCode::VersionMismatch:
            return "version-mismatch";
        case ErrorCode::Module:
            return "module-error";
        case ErrorCode::NotReady:
            return "not-ready";
        case ErrorCode::Cancelled:
            return "cancelled";
    }
    return "unavailable";
}

template <class T>
ClientResult<T> from_sdk_failure(const Failure& f) {
    return ClientResult<T>::failure(sdk_error_code_to_str(f.code), f.message.value_or(""));
}

}  // namespace

LogosOpenmetricsClient::LogosOpenmetricsClient(const Services& services, std::uint64_t call_timeout_ms)
    : route_set_(RouteSet::create(services)),
      openmetrics_schema_cbor_(openmetrics_ui_schemas::kOpenmetricsModuleSchemaCbor.begin(),
                               openmetrics_ui_schemas::kOpenmetricsModuleSchemaCbor.end()),
      metrics_source_schema_cbor_(openmetrics_ui_schemas::kLcnMetricsSourceSchemaCbor.begin(),
                                  openmetrics_ui_schemas::kLcnMetricsSourceSchemaCbor.end()),
      timeout_ms_(call_timeout_ms) {}

LogosOpenmetricsClient::~LogosOpenmetricsClient() { close(); }

void LogosOpenmetricsClient::close() noexcept {
    closed_.store(true, std::memory_order_release);
    std::vector<Route> to_release;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (openmetrics_route_) {
            to_release.push_back(std::move(openmetrics_route_->route));
            openmetrics_route_.reset();
        }
        for (auto& [_, cr] : target_routes_) {
            to_release.push_back(std::move(cr.route));
        }
        target_routes_.clear();
    }
    for (const auto& r : to_release) r.release();
    route_set_.close();
}

Result<Route> LogosOpenmetricsClient::ensure_openmetrics_route(bool* was_cached) {
    if (was_cached) *was_cached = false;
    if (closed_.load(std::memory_order_acquire) || !route_set_) {
        return unexpected(Failure(ErrorCode::NotReady, "openmetrics_ui_backend is stopping"));
    }
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (openmetrics_route_ && openmetrics_route_->alive &&
            openmetrics_route_->alive->load(std::memory_order_acquire)) {
            if (was_cached) *was_cached = true;
            return openmetrics_route_->route;
        }
    }

    std::lock_guard<std::mutex> open_lock(route_open_mu_);
    if (closed_.load(std::memory_order_acquire) || !route_set_) {
        return unexpected(Failure(ErrorCode::NotReady, "openmetrics_ui_backend is stopping"));
    }
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (openmetrics_route_ && openmetrics_route_->alive &&
            openmetrics_route_->alive->load(std::memory_order_acquire)) {
            if (was_cached) *was_cached = true;
            return openmetrics_route_->route;
        }
    }

    static std::atomic<std::uint64_t> rk_seq{0};
    static const std::uint64_t rk_nonce = [] {
        std::random_device rd;
        const auto t = static_cast<std::uint64_t>(
            std::chrono::system_clock::now().time_since_epoch().count());
        return (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd()) ^ t;
    }();
    RouteRequest req;
    req.cardinality = RouteCardinality::Single;
    req.contract_root = ::logos::sdk::gen::doc_openmetrics::document.root;
    req.schema_cbor = openmetrics_schema_cbor_;
    req.request_key = "omui-" + std::to_string(rk_nonce) + "-" +
                      std::to_string(rk_seq.fetch_add(1, std::memory_order_relaxed) + 1);

    auto alive = std::make_shared<std::atomic<bool>>(true);
    auto opened = route_set_.open_route(req, [alive](ErrorCode) {
        alive->store(false, std::memory_order_release);
    });
    if (!opened) return unexpected(std::move(opened).error());

    std::optional<Route> chosen;
    std::optional<Failure> first_err;
    std::vector<Route> extras;
    for (auto& o : opened->routes) {
        if (!o.route) {
            if (!first_err) first_err = o.route.error();
            continue;
        }
        if (!chosen) {
            chosen = std::move(*o.route);
        } else {
            extras.push_back(std::move(*o.route));
        }
    }
    for (const auto& extra : extras) extra.release();
    if (!chosen) {
        if (first_err) return unexpected(std::move(*first_err));
        return unexpected(Failure(ErrorCode::NotReady, "no openmetrics_module provider available"));
    }

    std::optional<Route> replaced;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (openmetrics_route_) replaced = std::move(openmetrics_route_->route);
        openmetrics_route_ = CachedRoute{*chosen, std::move(alive)};
    }
    if (replaced) replaced->release();
    return *chosen;
}

void LogosOpenmetricsClient::invalidate_openmetrics_route(std::uint64_t route_id) noexcept {
    std::optional<Route> to_release;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (openmetrics_route_ && openmetrics_route_->route.route_id() == route_id) {
            to_release = std::move(openmetrics_route_->route);
            openmetrics_route_.reset();
        }
    }
    if (to_release) to_release->release();
}

Result<Route> LogosOpenmetricsClient::ensure_target_route(const std::string& target_name, bool* was_cached) {
    if (was_cached) *was_cached = false;
    if (closed_.load(std::memory_order_acquire) || !route_set_) {
        return unexpected(Failure(ErrorCode::NotReady, "openmetrics_ui_backend is stopping"));
    }
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        auto it = target_routes_.find(target_name);
        if (it != target_routes_.end() && it->second.alive && it->second.alive->load(std::memory_order_acquire)) {
            if (was_cached) *was_cached = true;
            return it->second.route;
        }
    }

    std::lock_guard<std::mutex> open_lock(route_open_mu_);
    if (closed_.load(std::memory_order_acquire) || !route_set_) {
        return unexpected(Failure(ErrorCode::NotReady, "openmetrics_ui_backend is stopping"));
    }
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        auto it = target_routes_.find(target_name);
        if (it != target_routes_.end() && it->second.alive && it->second.alive->load(std::memory_order_acquire)) {
            if (was_cached) *was_cached = true;
            return it->second.route;
        }
    }

    static std::atomic<std::uint64_t> rk_ms_seq{0};
    static const std::uint64_t rk_ms_nonce = [] {
        std::random_device rd;
        const auto t = static_cast<std::uint64_t>(
            std::chrono::system_clock::now().time_since_epoch().count());
        return (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd()) ^ t;
    }();
    RouteRequest req;
    req.cardinality = RouteCardinality::AllRuntimeVisible;
    req.contract_root = ::logos::sdk::gen::doc_lcn_NS_metrics_source::document.root;
    req.schema_cbor = metrics_source_schema_cbor_;
    req.request_key = "omms-" + std::to_string(rk_ms_nonce) + "-" +
                      std::to_string(rk_ms_seq.fetch_add(1, std::memory_order_relaxed) + 1);

    auto opened = route_set_.open_route(req);
    if (!opened) return unexpected(std::move(opened).error());

    std::optional<Route> matched;
    std::vector<Route> unused;
    for (auto& o : opened->routes) {
        if (!o.route) continue;
        if (!matched && o.record.module == target_name) {
            auto alive = std::make_shared<std::atomic<bool>>(true);
            o.route->set_on_end([alive](ErrorCode) { alive->store(false, std::memory_order_release); });
            matched = std::move(*o.route);
            std::optional<Route> replaced;
            {
                std::lock_guard<std::mutex> lock(route_mu_);
                if (auto it = target_routes_.find(target_name); it != target_routes_.end()) {
                    replaced = std::move(it->second.route);
                }
                target_routes_[target_name] = CachedRoute{*matched, std::move(alive)};
            }
            if (replaced) replaced->release();
        } else {
            unused.push_back(std::move(*o.route));
        }
    }
    for (const auto& u : unused) u.release();

    if (!matched) {
        return unexpected(Failure(ErrorCode::NotReady, "target module not found: " + target_name));
    }
    return *matched;
}

void LogosOpenmetricsClient::invalidate_target_route(const std::string& target_name,
                                                     std::uint64_t route_id) noexcept {
    std::optional<Route> to_release;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        auto it = target_routes_.find(target_name);
        if (it != target_routes_.end() && it->second.route.route_id() == route_id) {
            to_release = std::move(it->second.route);
            target_routes_.erase(it);
        }
    }
    if (to_release) to_release->release();
}

template <class Resp, class PrepareFn>
Result<Resp> LogosOpenmetricsClient::call_prepared(PrepareFn&& prepare_fn, std::uint64_t timeout_ms) {
    struct WaitState {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        Result<Resp> result = unexpected(Failure(ErrorCode::Timeout, "RPC timed out"));
    };
    auto wait = std::make_shared<WaitState>();
    auto prepared = prepare_fn([wait](Result<Resp> r) {
        {
            std::lock_guard<std::mutex> lock(wait->mu);
            wait->result = std::move(r);
            wait->done = true;
        }
        wait->cv.notify_one();
    });
    if (!prepared) return unexpected(std::move(prepared).error());
    if (auto sub = prepared->submit(); !sub) {
        prepared->release();
        return unexpected(std::move(sub).error());
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms + 1500u);
    std::unique_lock<std::mutex> lock(wait->mu);
    while (!wait->done) {
        const auto now = std::chrono::steady_clock::now();
        if (closed_.load(std::memory_order_acquire) || now >= deadline) {
            lock.unlock();
            prepared->cancel();
            prepared->release();
            return closed_.load(std::memory_order_acquire)
                       ? unexpected(Failure(ErrorCode::Cancelled, "module shutting down"))
                       : unexpected(Failure(ErrorCode::Timeout, "RPC timed out"));
        }
        wait->cv.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(50)));
    }
    Result<Resp> out = std::move(wait->result);
    lock.unlock();
    prepared->release();
    return out;
}

template <class Resp, class PrepareFn>
Result<Resp> LogosOpenmetricsClient::invoke_openmetrics(PrepareFn&& prepare_fn, std::uint64_t timeout_ms) {
    auto is_stale = [](ErrorCode c) {
        return c == ErrorCode::NotReady || c == ErrorCode::Transport || c == ErrorCode::NotAuthorised;
    };
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool was_cached = false;
        auto route = ensure_openmetrics_route(&was_cached);
        if (!route) return unexpected(std::move(route).error());
        const std::uint64_t rid = route->route_id();
        OpenmetricsModuleClient client(*route);
        auto r = call_prepared<Resp>(
            [&](auto&& cb) { return prepare_fn(client, std::forward<decltype(cb)>(cb)); }, timeout_ms);
        if (!r && is_stale(r.error().code)) {
            invalidate_openmetrics_route(rid);
            if (attempt == 0 && was_cached) continue;
        }
        return r;
    }
    return unexpected(Failure(ErrorCode::NotReady, "openmetrics_module route unavailable"));
}

ClientResult<ExporterStartInfo> LogosOpenmetricsClient::start_exporter() {
    ::openmetrics::Start_request req;
    auto r = invoke_openmetrics<::openmetrics::Start_response>(
        [&](OpenmetricsModuleClient& client, auto&& cb) {
            return client.prepare_start(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<ExporterStartInfo>(r.error());
    return std::visit(
        [](const auto& arm) -> ClientResult<ExporterStartInfo> {
            using Arm = std::decay_t<decltype(arm)>;
            if constexpr (HasReasonField<Arm>) {
                return ClientResult<ExporterStartInfo>::failure("failed", arm.reason);
            } else {
                return ClientResult<ExporterStartInfo>::success({arm.listen_host, arm.port});
            }
        },
        r->arm);
}

ClientResult<Unit> LogosOpenmetricsClient::stop_exporter() {
    ::openmetrics::Stop_request req;
    auto r = invoke_openmetrics<::openmetrics::Stop_response>(
        [&](OpenmetricsModuleClient& client, auto&& cb) {
            return client.prepare_stop(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<Unit>(r.error());
    return std::visit(
        [](const auto& arm) -> ClientResult<Unit> {
            using Arm = std::decay_t<decltype(arm)>;
            if constexpr (HasReasonField<Arm>) {
                return ClientResult<Unit>::failure("failed", arm.reason);
            } else {
                return ClientResult<Unit>::success({});
            }
        },
        r->arm);
}

ClientResult<ExporterInfo> LogosOpenmetricsClient::get_info() {
    ::openmetrics::Get_info_request req;
    auto r = invoke_openmetrics<::openmetrics::Get_info_response>(
        [&](OpenmetricsModuleClient& client, auto&& cb) {
            return client.prepare_get_info(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<ExporterInfo>(r.error());
    ExporterInfo out;
    out.running = r->running;
    out.listen_host = r->listen_host;
    out.port = r->port;
    out.targets.reserve(r->targets.size());
    for (const auto& t : r->targets) {
        out.targets.push_back({
            t.name,
            t.label,
            enum_to_wire_string(t.format, "data") == "text",
        });
    }
    return ClientResult<ExporterInfo>::success(std::move(out));
}

ClientResult<std::string> LogosOpenmetricsClient::scrape() {
    ::openmetrics::Scrape_request req;
    auto r = invoke_openmetrics<::openmetrics::Scrape_response>(
        [&](OpenmetricsModuleClient& client, auto&& cb) {
            return client.prepare_scrape(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<std::string>(r.error());
    return ClientResult<std::string>::success(std::move(r->text));
}

ClientResult<std::vector<CollectedMetric>> LogosOpenmetricsClient::collect_target_data(const std::string& target_name) {
    auto route = ensure_target_route(target_name);
    if (!route) return from_sdk_failure<std::vector<CollectedMetric>>(route.error());
    const std::uint64_t rid = route->route_id();
    LcnNSMetricsSourceClient client(*route);
    ::lcn::metrics_source::Collect_metrics_request req;
    auto r = call_prepared<::lcn::metrics_source::Collect_metrics_response>(
        [&](auto&& cb) { return client.prepare_collect_metrics(req, timeout_ms_, std::forward<decltype(cb)>(cb)); },
        timeout_ms_);
    if (!r) {
        if (r.error().code == ErrorCode::NotReady || r.error().code == ErrorCode::Transport) {
            invalidate_target_route(target_name, rid);
        }
        return from_sdk_failure<std::vector<CollectedMetric>>(r.error());
    }
    return std::visit(
        [](const auto& arm) -> ClientResult<std::vector<CollectedMetric>> {
            using Arm = std::decay_t<decltype(arm)>;
            if constexpr (HasFailureField<Arm>) {
                return ClientResult<std::vector<CollectedMetric>>::failure(
                    enum_to_wire_string(arm.failure.code, "failed"),
                    arm.failure.detail.value_or(""));
            } else {
                std::vector<CollectedMetric> out;
                out.reserve(arm.metrics.size());
                for (const auto& m : arm.metrics) {
                    CollectedMetric cm;
                    cm.name = m.name;
                    cm.kind = enum_to_wire_string(m.kind, "unknown");
                    cm.help = m.help;
                    cm.value = m.value;
                    cm.labels.reserve(m.labels.size());
                    for (const auto& lbl : m.labels) {
                        cm.labels.push_back({lbl.name, lbl.value});
                    }
                    out.push_back(std::move(cm));
                }
                return ClientResult<std::vector<CollectedMetric>>::success(std::move(out));
            }
        },
        r->arm);
}

ClientResult<std::string> LogosOpenmetricsClient::collect_target_text(const std::string& target_name) {
    auto route = ensure_target_route(target_name);
    if (!route) return from_sdk_failure<std::string>(route.error());
    const std::uint64_t rid = route->route_id();
    LcnNSMetricsSourceClient client(*route);
    ::lcn::metrics_source::Collect_open_metrics_text_request req;
    auto r = call_prepared<::lcn::metrics_source::Collect_open_metrics_text_response>(
        [&](auto&& cb) {
            return client.prepare_collect_open_metrics_text(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) {
        if (r.error().code == ErrorCode::NotReady || r.error().code == ErrorCode::Transport) {
            invalidate_target_route(target_name, rid);
        }
        return from_sdk_failure<std::string>(r.error());
    }
    return std::visit(
        [](const auto& arm) -> ClientResult<std::string> {
            using Arm = std::decay_t<decltype(arm)>;
            if constexpr (HasFailureField<Arm>) {
                return ClientResult<std::string>::failure(
                    enum_to_wire_string(arm.failure.code, "failed"),
                    arm.failure.detail.value_or(""));
            } else {
                return ClientResult<std::string>::success(arm.text);
            }
        },
        r->arm);
}

}  // namespace openmetrics_ui_backend
