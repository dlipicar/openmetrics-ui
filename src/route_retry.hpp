// route_retry.hpp: when a call on a route is made once more (G348).
//
// The rule logosd's `lcn_call` follows (DECISIONS G348; logosd `logos_daemon/cli/commands.nim`
// `retryable`). A call is made once more, on a new route, only when it is known not to have run:
// nothing was submitted and the failure is NOT_READY, NOT_AUTHORISED or TRANSPORT_ERROR, or the
// completion is NOT_READY or NOT_AUTHORISED, which come before sending or from the provider's boundary
// before dispatch (provider code cannot answer them, INTERFACE l.3308-3311). A completion
// TRANSPORT_ERROR, TIMEOUT or CANCELLED may come after the provider ran the call (RUNTIME
// l.1271-1272), and so may a call this module stopped waiting for: those are never made again.
// `start` and `stop` change the exporter's state, so a second run is not harmless.
//
// Route lease renewal is not here: it comes with the SDK's `RouteLease`.
#ifndef LOGOS_OPENMETRICS_UI_ROUTE_RETRY_HPP
#define LOGOS_OPENMETRICS_UI_ROUTE_RETRY_HPP

#include <logos/sdk/failure.hpp>

#include <utility>

namespace openmetrics_ui_backend {

// Where a failed attempt stopped.
enum class CallStage {
    Unsent,     // `prepare_*` or `submit` failed: nothing was submitted
    Completed,  // the call's completion answered
    Abandoned,  // this module stopped waiting (its deadline, or shutdown) and cancelled the call
};

constexpr bool retry_on_new_route(CallStage stage, ::logos::sdk::ErrorCode code) noexcept {
    using ::logos::sdk::ErrorCode;
    switch (stage) {
        case CallStage::Unsent:
            return code == ErrorCode::NotReady || code == ErrorCode::NotAuthorised || code == ErrorCode::Transport;
        case CallStage::Completed:
            return code == ErrorCode::NotReady || code == ErrorCode::NotAuthorised;
        case CallStage::Abandoned:
            return false;
    }
    return false;
}

// Whether a failure leaves the route suspect, so that the next call opens a new one. Dropping a route
// runs nothing again; only `retry_on_new_route` decides that.
constexpr bool route_is_suspect(::logos::sdk::ErrorCode code) noexcept {
    using ::logos::sdk::ErrorCode;
    return code == ErrorCode::NotReady || code == ErrorCode::NotAuthorised || code == ErrorCode::Transport;
}

template <class T>
struct CallAttempt {
    CallStage stage = CallStage::Completed;
    ::logos::sdk::Result<T> result;
};

// Runs `attempt` once, and once more when the first failure shows the call did not run.
template <class T, class Attempt>
::logos::sdk::Result<T> call_with_retry(Attempt&& attempt) {
    CallAttempt<T> first = attempt();
    if (first.result || !retry_on_new_route(first.stage, first.result.error().code)) return std::move(first.result);
    return std::move(attempt().result);
}

}  // namespace openmetrics_ui_backend

#endif  // LOGOS_OPENMETRICS_UI_ROUTE_RETRY_HPP
