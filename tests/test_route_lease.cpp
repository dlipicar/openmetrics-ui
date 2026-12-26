// tests/test_route_lease.cpp: `LogosOpenmetricsClient`'s route to `openmetrics_module` on the SDK's lease
// (logos-sdk-cpp `RouteLease`; logos-sdk-common docs/ROUTE-LEASE.md), against a Runtime Control whose routes end
// (route_lease_mock.hpp). Proves:
// - R2, R4: a call ahead of the route's expiry renews first and runs on the same handle, which lives on past its first
//   end; after the route's end the next call opens a new route. A call whose wait is longer than the handle has left
//   renews first (R8).
// - R7: a call refused with NOT_AUTHORISED or NOT_READY runs once more on another handle; a `start` answered
//   TRANSPORT_ERROR is never made again.
// - A closed client closes its route and calls nothing.
// The `lcn.metrics_source` target routes (every visible provider, kept by module name) are not leased.
#include "logos_openmetrics_client.hpp"
#include "openmetrics_module_client.hpp"
#include "route_lease_mock.hpp"

#include <iostream>

namespace {

using namespace route_lease_mock;
using openmetrics_ui_backend::LeaseSetup;
using openmetrics_ui_backend::LogosOpenmetricsClient;

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n"; \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

constexpr std::string_view kInfo = "get_info";
constexpr std::string_view kStart = "start";

LeaseSetup setupOn(Stage& st) { return LeaseSetup{[&st] { return st.route_set(); }, st.clock()}; }

Answer info() {
    ::openmetrics::Get_info_response r;
    r.listen_host = "127.0.0.1";
    r.port = 9464;
    r.running = true;
    return ok(r);
}

Answer infoOnly(std::string_view m, std::size_t) { return m == kInfo ? info() : fail(LOGOS_ERR_MODULE); }

std::vector<std::size_t> ranOn(Stage& st, std::string_view method) { return st.rc.handles_with(method); }

void test_calls_follow_the_lease() {
    std::cout << "[lease] Calls renew ahead of the expiry, and open a new route after its end (R2, R4, R8)...\n";
    {
        Stage st(60'000);
        st.rc.set_respond(infoOnly);
        LogosOpenmetricsClient client(::logos::sdk::Services{}, 1000u, setupOn(st));
        auto first = client.get_info();
        CHECK(first.ok && first.value.port == 9464);
        CHECK(st.rc.establishes.load() == 1);
        st.rc.advance(56'000);  // 4 s left: due
        CHECK(client.get_info().ok);
        CHECK(st.rc.renews.load() == 1);
        st.rc.advance(10'000);  // past the handle's first end, which the renewal has moved
        CHECK(client.get_info().ok);
        CHECK(st.rc.renews.load() == 1);
        CHECK(st.rc.handle_count() == 1);
        CHECK(st.rc.handle(0).count(kInfo) == 3);
        st.rc.advance(120'000);  // past the end, unused: a new route
        CHECK(client.get_info().ok);
        CHECK(st.rc.establishes.load() == 2);
        CHECK(ranOn(st, kInfo) == (std::vector<std::size_t>{0, 1}));
    }
    {
        Stage st(600'000);  // due at 60 s left
        st.rc.set_respond(infoOnly);
        LogosOpenmetricsClient client(::logos::sdk::Services{}, 100'000u, setupOn(st));
        CHECK(client.get_info().ok);
        st.rc.advance(500'000);  // 100 s left: less than the call's 100 s and the wait's 1.5 s more
        CHECK(client.get_info().ok);
        CHECK(st.rc.renews.load() == 1);
        CHECK(st.rc.handle_count() == 1);
        CHECK(st.rc.handle(0).count(kInfo) == 2);
    }
}

void test_retry_only_what_never_ran() {
    std::cout << "[lease] Once more on another handle only when the call never reached the provider (R7)...\n";
    {
        Stage st(60'000);
        std::atomic<int> asked{0};
        st.rc.set_respond([&asked](std::string_view m, std::size_t) {
            if (m != kInfo) return fail(LOGOS_ERR_MODULE);
            return asked.fetch_add(1) == 2 ? fail(LOGOS_ERR_NOT_READY) : info();
        });
        LogosOpenmetricsClient client(::logos::sdk::Services{}, 1000u, setupOn(st));
        CHECK(client.get_info().ok);
        st.rc.handle(0).code.store(LOGOS_ERR_NOT_AUTHORISED);  // refused at its preparation: once more, on 1
        CHECK(client.get_info().ok);
        st.rc.advance(56'000);  // renewed: 1 answers NOT_READY, then 2
        CHECK(client.get_info().ok);
        CHECK(ranOn(st, kInfo) == (std::vector<std::size_t>{0, 1, 2}));
        CHECK(st.rc.handle(1).count(kInfo) == 2);
        CHECK(st.rc.establishes.load() == 1);
    }
    {
        Stage st(60'000);
        st.rc.set_respond([](std::string_view, std::size_t) { return fail(LOGOS_ERR_TRANSPORT); });
        LogosOpenmetricsClient client(::logos::sdk::Services{}, 1000u, setupOn(st));
        auto r = client.start_exporter();
        CHECK(!r.ok);
        CHECK(st.rc.handle(0).count(kStart) == 1);
        CHECK(ranOn(st, kStart) == std::vector<std::size_t>{0});
    }
}

void test_closed() {
    std::cout << "[lease] A closed client closes its route and calls nothing...\n";
    Stage st(60'000);
    st.rc.set_respond(infoOnly);
    LogosOpenmetricsClient client(::logos::sdk::Services{}, 1000u, setupOn(st));
    CHECK(client.get_info().ok);
    client.close();
    CHECK(st.rc.closes.load() == 1);
    CHECK(!client.get_info().ok);
    CHECK(st.rc.handle(0).count(kInfo) == 1);
    CHECK(st.rc.establishes.load() == 1);
}

}  // namespace

int main() {
    test_calls_follow_the_lease();
    test_retry_only_what_never_ran();
    test_closed();
    if (g_failures != 0) {
        std::cerr << "OPENMETRICS_ROUTE_LEASE_TESTS_FAILED: " << g_failures << " of " << g_checks << " checks\n";
        return 1;
    }
    std::cout << "OPENMETRICS_ROUTE_LEASE_TESTS_OK (" << g_checks << " checks passed)\n";
    return 0;
}
