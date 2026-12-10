// Comprehensive C++20 unit + C ABI contract test suite for `openmetrics_ui_backend`
// (`openmetrics-ui` v2 on `logos-core-nim`, `placement: "sandbox"`, `permissions: []`).

#include "lcn_NS_metrics_source_client.hpp"
#include "openmetrics_client_iface.hpp"
#include "openmetrics_module_client.hpp"
#include "openmetrics_parser.hpp"
#include "openmetrics_ui_backend.hpp"
#include "openmetrics_ui_engine.hpp"
#include "route_retry.hpp"

#include <logos/sdk/abi.hpp>
#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n"; \
            std::abort();                                                                \
        }                                                                                \
        ++g_checks;                                                                      \
    } while (0)

template <class T>
concept HasFailureField = requires(T t) { t.failure; };

template <class Resp, class Fn>
void with_ok(const Resp& r, Fn&& fn) {
    std::visit(
        [&](const auto& arm) {
            if constexpr (!HasFailureField<std::decay_t<decltype(arm)>>) {
                fn(arm);
            } else {
                std::cerr << "Expected OK arm, got failure: " << arm.failure.code << "\n";
                std::abort();
            }
        },
        r.arm);
}

template <class Resp>
::openmetrics_ui::Failure get_failure(const Resp& r) {
    ::openmetrics_ui::Failure out;
    std::visit(
        [&](const auto& arm) {
            if constexpr (HasFailureField<std::decay_t<decltype(arm)>>) {
                out = arm.failure;
            } else {
                std::cerr << "Expected failure arm, got OK\n";
                std::abort();
            }
        },
        r.arm);
    return out;
}

void test_openmetrics_parser() {
    std::cout << "[1/3] Testing OpenMetrics/Prometheus C++20 text parser...\n";
    const std::string doc =
        "# HELP storage_peers_connected Active storage peers\\nconnected\n"
        "# TYPE storage_peers_connected gauge\n"
        "storage_peers_connected{module=\"storage_module\",region=\"eu-west\\\"1\\\"\"} 14 1700000000.5\n"
        "# HELP http_request_duration_seconds Latency histogram\n"
        "# TYPE http_request_duration_seconds histogram\n"
        "http_request_duration_seconds_bucket{module=\"delivery_module\",le=\"0.1\"} 42\n"
        "http_request_duration_seconds_bucket{module=\"delivery_module\",le=\"+Inf\"} 50\n"
        "http_request_duration_seconds_sum{module=\"delivery_module\"} 4.25\n"
        "http_request_duration_seconds_count{module=\"delivery_module\"} 50\n"
        "# TYPE delivery_messages_sent counter\n"
        "delivery_messages_sent_total{module=\"delivery_module\",topic=\"/logos/1\"} 1234 # {trace_id=\"abc\"} 1.0\n"
        "# TYPE blockchain_tip_slot gauge\n"
        "blockchain_tip_slot{module=\"blockchain_module\"} 98765\n"
        "bad line without valid number xyz\n"
        "# EOF\n"
        "ignored_after_eof 1\n";

    const auto parsed = openmetrics_ui_backend::parse_openmetrics_text(doc);
    CHECK(parsed.saw_eof);
    CHECK(parsed.malformed_lines == 1u);
    CHECK(parsed.samples.size() == 7u);

    // 1. Gauge with escaped label quotes + help newline + OpenMetrics float-seconds timestamp
    const auto& s0 = parsed.samples[0];
    CHECK(s0.name == "storage_peers_connected");
    CHECK(s0.module_label == "storage_module");
    CHECK(s0.kind == "gauge");
    CHECK(s0.value_text == "14");
    CHECK(s0.help.find('\n') != std::string::npos);
    CHECK(s0.timestamp_ms.has_value() && *s0.timestamp_ms == 1700000000500u);
    bool found_escaped = false;
    for (const auto& lbl : s0.labels) {
        if (lbl.name == "region" && lbl.value == "eu-west\"1\"") found_escaped = true;
    }
    CHECK(found_escaped);

    // 2. Histogram buckets/sum/count inherit family TYPE & HELP
    const auto& h_bucket = parsed.samples[1];
    CHECK(h_bucket.name == "http_request_duration_seconds_bucket");
    CHECK(h_bucket.kind == "histogram");
    CHECK(h_bucket.help == "Latency histogram");
    CHECK(h_bucket.module_label == "delivery_module");

    // 3. Counter `_total` inherits counter type and strips exemplar suffix
    const auto& c_tot = parsed.samples[5];
    CHECK(c_tot.name == "delivery_messages_sent_total");
    CHECK(c_tot.kind == "counter");
    CHECK(c_tot.value_text == "1234");
}

class MockOpenmetricsClient final : public openmetrics_ui_backend::IOpenmetricsClient {
public:
    using Unit = openmetrics_ui_backend::Unit;
    template <class T>
    using R = openmetrics_ui_backend::ClientResult<T>;

    bool running = false;
    std::string host = "127.0.0.1";
    std::uint16_t port = 9464u;
    int scrape_calls = 0;

    R<openmetrics_ui_backend::ExporterStartInfo> start_exporter() override {
        running = true;
        return R<openmetrics_ui_backend::ExporterStartInfo>::success({host, port});
    }

    R<Unit> stop_exporter() override {
        running = false;
        return R<Unit>::success({});
    }

    R<openmetrics_ui_backend::ExporterInfo> get_info() override {
        openmetrics_ui_backend::ExporterInfo info;
        info.running = running;
        info.listen_host = host;
        info.port = port;
        info.targets = {
            {"storage_module", "storage_module", false},
            {"delivery_module", "delivery_module", true},
            {"blockchain_module", "blockchain_module", false},
        };
        return R<openmetrics_ui_backend::ExporterInfo>::success(std::move(info));
    }

    R<std::string> scrape() override {
        ++scrape_calls;
        const int peers_storage = 5 + scrape_calls;
        const int peers_delivery = 10 + scrape_calls * 2;
        const int slot = 1000 + scrape_calls * 10;
        std::string txt =
            "# TYPE storage_connected_peers gauge\n"
            "storage_connected_peers{module=\"storage_module\"} " + std::to_string(peers_storage) + "\n"
            "# TYPE storage_blocks_total counter\n"
            "storage_blocks_total{module=\"storage_module\"} 4096\n"
            "# TYPE delivery_connected_peers gauge\n"
            "delivery_connected_peers{module=\"delivery_module\"} " + std::to_string(peers_delivery) + "\n"
            "# TYPE blockchain_tip_slot gauge\n"
            "blockchain_tip_slot{module=\"blockchain_module\"} " + std::to_string(slot) + "\n"
            "# EOF\n";
        return R<std::string>::success(std::move(txt));
    }

    R<std::vector<openmetrics_ui_backend::CollectedMetric>> collect_target_data(const std::string& target) override {
        if (target == "unknown_target") {
            return R<std::vector<openmetrics_ui_backend::CollectedMetric>>::failure("unavailable", "target not found");
        }
        std::vector<openmetrics_ui_backend::CollectedMetric> out;
        out.push_back({"storage_connected_peers", "gauge", "Connected peers", "27", {{"net", "libp2p"}}});
        out.push_back({"storage_quota_used_bytes", "gauge", "Quota used", "65536", {}});
        return R<std::vector<openmetrics_ui_backend::CollectedMetric>>::success(std::move(out));
    }

    R<std::string> collect_target_text(const std::string& target) override {
        return R<std::string>::success(
            "# TYPE delivery_connected_peers gauge\n"
            "delivery_connected_peers{module=\"" + target + "\"} 33\n# EOF\n");
    }
};

void test_engine_ring_buffer_deltas_and_dispatch() {
    std::cout << "[2/3] Testing OpenmetricsUiEngine ring-buffer, CborListSource deltas, filters & dispatch...\n";
    auto mock = std::make_shared<MockOpenmetricsClient>();
    std::uint64_t fake_clock = 100000u;

    std::vector<::openmetrics_ui::View_state_changed_event> state_events;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> target_deltas;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> metric_deltas;

    openmetrics_ui_backend::EngineCallbacks cb;
    cb.on_view_state_changed = [&](const ::openmetrics_ui::View_state_changed_event& ev) {
        state_events.push_back(ev);
    };
    cb.on_targets_delta = [&](std::string_view id, std::span<const std::uint8_t> bytes) -> ::logos::sdk::Result<void> {
        target_deltas.emplace_back(std::string(id), std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
        return {};
    };
    cb.on_metrics_delta = [&](std::string_view id, std::span<const std::uint8_t> bytes) -> ::logos::sdk::Result<void> {
        metric_deltas.emplace_back(std::string(id), std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
        return {};
    };

    openmetrics_ui_backend::EngineLimits limits;
    limits.max_history_series = 32u;
    limits.max_points_per_series = 3u;  // Small ring cap to test wraparound!

    openmetrics_ui_backend::OpenmetricsUiEngine engine(
        mock, std::move(cb), [&]() { return fake_clock += 1000u; }, limits);

    // 1. Start exporter & refresh info
    with_ok(engine.start_exporter(), [](const auto& ok) {
        CHECK(ok.running);
        CHECK(ok.port == 9464u);
        CHECK(ok.scrape_url == "http://127.0.0.1:9464/metrics");
    });

    with_ok(engine.refresh_info(), [](const auto& ok) {
        CHECK(ok.running);
        CHECK(ok.targets_total == 3u);
    });
    CHECK(engine.targets_snapshot({}).total == 3u);
    CHECK(!target_deltas.empty());
    CHECK(target_deltas.back().first == "openmetrics_ui.targets_delta_event");

    // 2. Run 5 scrapes -> verify ring buffer stays bounded at max_points_per_series = 3!
    for (int i = 0; i < 5; ++i) {
        with_ok(engine.scrape_now(), [](const auto& ok) {
            CHECK(ok.samples_total == 4u);
            CHECK(ok.raw_bytes > 0u);
        });
    }

    auto vs = engine.get_view_state();
    CHECK(vs.running);
    CHECK(vs.samples_total == 4u);
    CHECK(vs.storage_series == 2u);
    CHECK(vs.delivery_series == 1u);
    CHECK(vs.blockchain_series == 1u);
    CHECK(vs.storage_peers == 10u);        // 5 + 5
    CHECK(vs.delivery_peers == 20u);       // 10 + 5*2
    CHECK(vs.blockchain_tip_slot == 1050u); // 1000 + 5*10

    // Verify bounded ring buffer kept the last 3 points (scrapes 3, 4, 5 -> values 1030, 1040, 1050)
    ::openmetrics_ui::Series_history_request sh_req;
    sh_req.series_id = "blockchain_tip_slot{module=\"blockchain_module\"}";
    with_ok(engine.series_history(sh_req), [](const auto& ok) {
        CHECK(ok.points.size() == 3u);
        CHECK(ok.points[0].value_text == "1030");
        CHECK(ok.points[1].value_text == "1040");
        CHECK(ok.points[2].value_text == "1050");
    });

    // Verify history_snapshot filtered by module
    ::openmetrics_ui::History_snapshot_request hs_req;
    hs_req.module_label = "storage_module";
    hs_req.max_points = 2u;
    auto hsnap = engine.history_snapshot(hs_req);
    CHECK(hsnap.series.size() == 2u);
    CHECK(hsnap.series[0].points.size() == 2u);

    // 3. Filtering updates `metrics` CborListSource and emits map-valued CBOR delta (BC-C3)
    ::openmetrics_ui::Set_filter_request flt;
    flt.module_label = "storage_module";
    flt.query = "peers";
    auto flt_resp = engine.set_filter(flt);
    CHECK(flt_resp.matched_total == 1u);
    auto msnap = engine.metrics_snapshot({});
    CHECK(msnap.total == 1u && msnap.rows[0].name == "storage_connected_peers");
    CHECK(!metric_deltas.empty());
    auto dec = ::logos::sdk::cbor::decode(metric_deltas.back().second);
    CHECK(dec && dec->kind() == ::logos::sdk::cbor::Kind::Map);

    // Clear filter
    ::openmetrics_ui::Set_filter_request clr_flt;
    clr_flt.module_label = "";
    clr_flt.query = "";
    CHECK(engine.set_filter(clr_flt).matched_total == 4u);

    // 4. Direct `collect_target_metrics` (both "data" and "text" formats)
    ::openmetrics_ui::Collect_target_metrics_request ct_data;
    ct_data.target_name = "storage_module";
    ct_data.format = ::openmetrics_ui::Target_format::Data;
    with_ok(engine.collect_target_metrics(ct_data), [](const auto& ok) { CHECK(ok.samples_total == 2u); });
    CHECK(engine.get_view_state().storage_peers == 27u);

    ::openmetrics_ui::Collect_target_metrics_request ct_text;
    ct_text.target_name = "delivery_module";
    ct_text.format = ::openmetrics_ui::Target_format::Text;
    with_ok(engine.collect_target_metrics(ct_text), [](const auto& ok) { CHECK(ok.samples_total == 1u); });
    CHECK(engine.get_view_state().delivery_peers == 33u);

    // 5. Poll interval validation & clear_history & stop_exporter
    ::openmetrics_ui::Set_poll_interval_request bad_pi;
    bad_pi.poll_interval_ms = 50u;
    CHECK(get_failure(engine.set_poll_interval(bad_pi)).code == "invalid-argument");

    ::openmetrics_ui::Set_poll_interval_request good_pi;
    good_pi.poll_interval_ms = 2000u;
    with_ok(engine.set_poll_interval(good_pi), [](const auto& ok) { CHECK(ok.poll_interval_ms == 2000u); });

    auto cleared = engine.clear_history();
    CHECK(cleared.cleared_series > 0u);
    CHECK(engine.history_snapshot({}).series.empty());

    with_ok(engine.stop_exporter(), [](const auto& ok) { CHECK(!ok.running); });
    CHECK(!engine.get_view_state().running);
}

struct CabiHarness {
    static inline std::vector<std::pair<std::string, std::vector<std::uint8_t>>> published_events;

    static logos_result_t stub_call(const logos_runtime_control_binding_t*, const char*,
                                    const std::uint8_t*, std::size_t, std::uint8_t**, std::size_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static void stub_release_resp(const logos_runtime_control_binding_t*, std::uint8_t*, std::size_t) {}
    static logos_result_t stub_sub(const logos_runtime_control_binding_t*, const char*,
                                   logos_event_handler_t, void*, logos_subscription_id_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static logos_result_t stub_unsub(const logos_runtime_control_binding_t*, logos_subscription_id_t) {
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static logos_result_t stub_mat(const logos_runtime_control_binding_t*, const char*,
                                   const std::uint8_t[32], const std::uint8_t*, std::size_t,
                                   logos_route_handle_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static logos_result_t stub_conn(const logos_runtime_control_binding_t*, const std::uint8_t*, std::size_t,
                                    const std::uint8_t[32], logos_runtime_control_binding_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static void stub_rel(logos_runtime_control_binding_t*) {}
    static logos_result_t stub_prep(const logos_runtime_control_binding_t*, const char*,
                                    const std::uint8_t*, std::size_t,
                                    const logos_async_options_t*, const logos_async_callbacks_t*,
                                    logos_async_call_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static logos_result_t stub_obs(const logos_runtime_control_binding_t*,
                                   logos_subscription_end_handler_t, void*) {
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static logos_result_t stub_caller(const logos_invocation_context_t*, logos_caller_view_t* out) {
        static const char kRt[] = "test-rt";
        static const char kMod[] = "basecamp_bridge";
        out->kind = LOGOS_CALLER_MODULE;
        out->runtime_instance_id = logos_utf8_view_t{reinterpret_cast<const std::uint8_t*>(kRt), sizeof(kRt) - 1u};
        out->module_instance_id = logos_utf8_view_t{reinterpret_cast<const std::uint8_t*>(kMod), sizeof(kMod) - 1u};
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static bool stub_is_cancelled(const logos_invocation_context_t*) { return false; }
    static logos_result_t stub_inv_pub(const logos_invocation_context_t*, const char*,
                                       const std::uint8_t*, std::size_t) {
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static const logos_invocation_context_t* stub_current(void* state) {
        return static_cast<const logos_invocation_context_t*>(state);
    }
    static logos_error_code_t stub_publish(void*, const char* ev_id,
                                           const std::uint8_t* data, std::size_t len) {
        published_events.emplace_back(std::string(ev_id), std::vector<std::uint8_t>(data, data + len));
        return LOGOS_OK;
    }
};

void test_route_requests_are_generated() {
    std::cout << "[routes] The route requests come from the generated clients...\n";
    using ::logos::client::LcnNSMetricsSourceClient;
    using ::logos::client::OpenmetricsModuleClient;
    const ::logos::sdk::RouteRequest om = OpenmetricsModuleClient::route_request();
    CHECK(om.contract_root == ::logos::sdk::gen::doc_openmetrics::document.root);
    CHECK(om.schema_cbor.size() == OpenmetricsModuleClient::schema_response.size());
    CHECK(std::equal(om.schema_cbor.begin(), om.schema_cbor.end(), OpenmetricsModuleClient::schema_response.begin()));
    CHECK(om.cardinality == ::logos::sdk::RouteCardinality::Single);
    CHECK(om.request_key.empty());  // `open_route` makes a fresh one (G339)
    const ::logos::sdk::RouteRequest ms =
        LcnNSMetricsSourceClient::route_request(::logos::sdk::RouteCardinality::AllRuntimeVisible);
    CHECK(ms.contract_root == ::logos::sdk::gen::doc_lcn_NS_metrics_source::document.root);
    CHECK(ms.schema_cbor.size() == LcnNSMetricsSourceClient::schema_response.size());
    CHECK(ms.cardinality == ::logos::sdk::RouteCardinality::AllRuntimeVisible);
}

// [DECISIONS G348] Scripted attempts: what `invoke_openmetrics` does with each first outcome.
int retry_attempts(openmetrics_ui_backend::CallStage stage, ::logos::sdk::ErrorCode code) {
    using namespace openmetrics_ui_backend;
    int n = 0;
    auto r = call_with_retry<int>([&]() -> CallAttempt<int> {
        ++n;
        if (n == 1) return {stage, ::logos::sdk::unexpected(::logos::sdk::Failure(code, "scripted"))};
        return {CallStage::Completed, 7};
    });
    CHECK(n == 1 || (r && *r == 7));
    return n;
}

void test_retry_rule() {
    std::cout << "[retry] A call is made again only when it did not run (G348)...\n";
    using openmetrics_ui_backend::CallStage;
    using ::logos::sdk::ErrorCode;
    // Never again once it may have run: a `start` ending in TRANSPORT_ERROR is not repeated.
    CHECK(retry_attempts(CallStage::Completed, ErrorCode::Transport) == 1);
    CHECK(retry_attempts(CallStage::Completed, ErrorCode::Timeout) == 1);
    CHECK(retry_attempts(CallStage::Completed, ErrorCode::Cancelled) == 1);
    CHECK(retry_attempts(CallStage::Completed, ErrorCode::Module) == 1);
    CHECK(retry_attempts(CallStage::Abandoned, ErrorCode::Timeout) == 1);
    CHECK(retry_attempts(CallStage::Abandoned, ErrorCode::NotReady) == 1);
    // Once more on a new route when it did not run.
    CHECK(retry_attempts(CallStage::Unsent, ErrorCode::NotReady) == 2);
    CHECK(retry_attempts(CallStage::Unsent, ErrorCode::NotAuthorised) == 2);
    CHECK(retry_attempts(CallStage::Unsent, ErrorCode::Transport) == 2);
    CHECK(retry_attempts(CallStage::Completed, ErrorCode::NotReady) == 2);
    CHECK(retry_attempts(CallStage::Completed, ErrorCode::NotAuthorised) == 2);
    CHECK(retry_attempts(CallStage::Unsent, ErrorCode::InvalidParams) == 1);
    int n = 0;
    auto r = openmetrics_ui_backend::call_with_retry<int>([&]() -> openmetrics_ui_backend::CallAttempt<int> {
        ++n;
        return {CallStage::Unsent, ::logos::sdk::unexpected(::logos::sdk::Failure(ErrorCode::NotReady, "scripted"))};
    });
    CHECK(n == 2 && !r && r.error().code == ErrorCode::NotReady);
}

void test_c_abi_dlopen_contract(const char* lib_path) {
    std::cout << "[3/3] Testing C ABI dlopen lifecycle & CBOR dispatch on " << lib_path << "...\n";
    CabiHarness::published_events.clear();
    void* handle = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::cerr << "dlopen failed: " << dlerror() << "\n";
        std::abort();
    }

    using InitFn = logos_result_t (*)(const logos_module_init_input_t*, void**);
    using DispatchFn = logos_result_t (*)(void*, const char*, const std::uint8_t*, std::size_t,
                                          std::uint8_t**, std::size_t*);
    using FreeFn = void (*)(void*, std::uint8_t*);
    using DestroyFn = void (*)(void*);

    auto fn_init = reinterpret_cast<InitFn>(dlsym(handle, "logos_openmetrics_ui_backend_MODULE_init"));
    auto fn_dispatch = reinterpret_cast<DispatchFn>(dlsym(handle, "logos_openmetrics_ui_backend_MODULE_dispatch"));
    auto fn_free = reinterpret_cast<FreeFn>(dlsym(handle, "logos_openmetrics_ui_backend_MODULE_free"));
    auto fn_destroy = reinterpret_cast<DestroyFn>(dlsym(handle, "logos_openmetrics_ui_backend_MODULE_destroy"));
    CHECK(fn_init && fn_dispatch && fn_free && fn_destroy);

    logos_runtime_control_vtable_t rc_vt{};
    rc_vt.abi_version = ::logos::sdk::kRuntimeControlVtableAbiVersion;
    rc_vt.struct_size = sizeof(rc_vt);
    rc_vt.call = &CabiHarness::stub_call;
    rc_vt.release_response = &CabiHarness::stub_release_resp;
    rc_vt.subscribe = &CabiHarness::stub_sub;
    rc_vt.unsubscribe = &CabiHarness::stub_unsub;
    rc_vt.materialize_route = &CabiHarness::stub_mat;
    rc_vt.connect_remote = &CabiHarness::stub_conn;
    rc_vt.release = &CabiHarness::stub_rel;
    rc_vt.prepare_call = &CabiHarness::stub_prep;
    rc_vt.observe_subscription_end = &CabiHarness::stub_obs;
    logos_runtime_control_binding_t rc_binding{&rc_vt, &rc_vt};

    logos_invocation_context_vtable_t inv_vt{};
    inv_vt.abi_version = ::logos::sdk::kInvocationContextAbiVersion;
    inv_vt.struct_size = sizeof(inv_vt);
    inv_vt.caller = &CabiHarness::stub_caller;
    inv_vt.is_cancelled = &CabiHarness::stub_is_cancelled;
    inv_vt.publish = &CabiHarness::stub_inv_pub;
    logos_invocation_context_t inv_ctx{&inv_vt, &inv_vt};

    logos_module_init_input_t init_in{};
    init_in.abi_version = ::logos::sdk::kModuleInitAbiVersion;
    init_in.struct_size = sizeof(init_in);
    init_in.runtime_control = &rc_binding;
    init_in.publish = &CabiHarness::stub_publish;
    init_in.publish_user_data = nullptr;
    init_in.state_dir = nullptr;
    init_in.invocation_access = logos_invocation_access_t{&inv_ctx, &CabiHarness::stub_current};

    void* inst = nullptr;
    CHECK(fn_init(&init_in, &inst).code == LOGOS_OK && inst != nullptr);

    const std::uint8_t empty_map[] = {0xa0};

    // 1. `get_view_state`
    {
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "get_view_state", empty_map, sizeof(empty_map), &out_ptr, &out_len).code == LOGOS_OK);
        auto dec = ::logos::sdk::decode<::openmetrics_ui::Get_view_state_response>(std::span(out_ptr, out_len));
        CHECK(dec.has_value() && !dec->running && dec->poll_interval_ms == 5000u);
        fn_free(inst, out_ptr);
    }

    // 2. `set_poll_interval` emits BC-C3 map-valued `openmetrics_ui.view_state_changed_event`
    {
        ::openmetrics_ui::Set_poll_interval_request req;
        req.poll_interval_ms = 2500u;
        auto enc = ::logos::sdk::encode(req);
        CHECK(enc.has_value());
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "set_poll_interval", enc->data(), enc->size(), &out_ptr, &out_len).code == LOGOS_OK);
        fn_free(inst, out_ptr);
        CHECK(!CabiHarness::published_events.empty());
        CHECK(CabiHarness::published_events.back().first == "openmetrics_ui.view_state_changed_event");
        auto ev = ::logos::sdk::decode<::openmetrics_ui::View_state_changed_event>(
            CabiHarness::published_events.back().second);
        CHECK(ev.has_value() && ev->poll_interval_ms.has_value() && *ev->poll_interval_ms == 2500u);
    }

    // 3. `targets_snapshot`, `metrics_snapshot`, `history_snapshot`
    {
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "targets_snapshot", empty_map, sizeof(empty_map), &out_ptr, &out_len).code == LOGOS_OK);
        fn_free(inst, out_ptr);
        CHECK(fn_dispatch(inst, "metrics_snapshot", empty_map, sizeof(empty_map), &out_ptr, &out_len).code == LOGOS_OK);
        fn_free(inst, out_ptr);
        CHECK(fn_dispatch(inst, "history_snapshot", empty_map, sizeof(empty_map), &out_ptr, &out_len).code == LOGOS_OK);
        fn_free(inst, out_ptr);
    }

    fn_destroy(inst);
    dlclose(handle);
}

}  // namespace

int main(int argc, char** argv) {
    test_openmetrics_parser();
    test_engine_ring_buffer_deltas_and_dispatch();
    test_route_requests_are_generated();
    test_retry_rule();
    if (argc >= 2) {
        test_c_abi_dlopen_contract(argv[1]);
    }
    std::cout << "OPENMETRICS_UI_BACKEND_TESTS_OK (" << g_checks << " checks passed)\n";
    return 0;
}
