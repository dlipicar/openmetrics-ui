// route_lease_mock.hpp: a Runtime Control and route binding that a test drives, so that a route client's lease
// (logos-sdk-cpp `RouteLease`; logos-sdk-common docs/ROUTE-LEASE.md) runs against routes that end.
//
// Adapted from logos-sdk-cpp tests/test_c5_lease.cpp at 7b55e84: the SDK ships no test support. The same file is in
// basecamp-installer-common, logos-storage-ui, logos-blockchain-ui, openmetrics-ui and logos-delivery-demo (tests
// only); a change goes to all five.
//
// - A route ends at its `expires_at`: the clock the test moves, plus `validity` at the open or the renewal. A renewal
//   after it is refused with NOT_AUTHORISED [SPEC RUNTIME l.3585, l.3594-3596]; so is a call on a handle past its end
//   [SPEC RUNTIME l.1271]. A renewal is applied to the route's live handles, whose end moves with it [SPEC RUNTIME
//   l.3588] (ROUTE-LEASE R2, R10).
// - After `replace_next(i)` one renewal of that handle's route answers as for a remote session that was not continued:
//   the live handles keep their end, now and at every later renewal, and the answer's descriptor makes a new one
//   [SPEC RUNTIME l.3590-3591].
// - Each materialization is a handle of its own, in order: `handle(i)`.
// - A call prepared on a handle is answered on the mock's own thread once submitted, from `respond(method, handle)`:
//   a status and the response bytes, or held until the test answers it (`answer_held`) or the caller cancels it.
// - Events: `deliver(event, bytes)` on a handle reaches the subscriptions made on it.
// - Two kinds of end, as in logos-sdk-cpp tests/lease_mock.hpp: `end(code)` is the handle's alone, as a lost invocation
//   path is, and no subscription's end is reported for it [SPEC INTERFACE l.1435, l.1477]; `end_subscriptions(code)` is
//   each subscription's own, and the handle lives on [SPEC RUNTIME l.961; SPEC INTERFACE l.1482-1483].
#ifndef ROUTE_LEASE_MOCK_HPP
#define ROUTE_LEASE_MOCK_HPP

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>
#include <logos/sdk/consumer.hpp>
#include <logos/sdk/payload.hpp>
#include <logos/sdk/runtime.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace route_lease_mock {

namespace sdk = ::logos::sdk;

inline constexpr std::uint64_t kT0 = 1'767'225'600'000u;  // 2026-01-01, Unix ms

inline logos_result_t answer_ok() { return logos_result_t{LOGOS_OK, nullptr, nullptr, 0}; }
inline logos_result_t answer_code(logos_error_code_t c) { return logos_result_t{c, nullptr, nullptr, 0}; }

// Waits up to five seconds for `done`.
inline bool eventually(const std::function<bool()>& done) {
    for (int i = 0; i < 2500 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return done();
}

// What a call on a route is answered with.
struct Answer {
    logos_error_code_t code = LOGOS_OK;
    std::vector<std::uint8_t> bytes;
    bool hold = false;  // not answered until the test does (`Handle::answer_held`)
};

template <class T>
Answer ok(const T& response) {
    return Answer{LOGOS_OK, sdk::encode_unchecked(response), false};
}
inline Answer fail(logos_error_code_t code) { return Answer{code, {}, false}; }
inline Answer held() { return Answer{LOGOS_OK, {}, true}; }

struct Rc;

// One call prepared on a handle, or on the Runtime Control binding.
struct Call {
    Rc* rc = nullptr;
    std::size_t handle = 0;  // its index; the Runtime Control's own calls: SIZE_MAX
    logos_async_complete_fn complete = nullptr;
    void* user_data = nullptr;
    std::string method;
    std::vector<std::uint8_t> params;
    std::mutex mu;
    std::condition_variable cv;
    bool submitted = false;
    bool cancelled = false;
    bool released = false;
    bool answered = false;
    bool answering = false;
    std::thread::id answering_on;
};

struct Handle {
    Rc* rc = nullptr;
    std::size_t index = 0;
    std::string route_id;
    std::atomic<std::uint64_t> ends_at{UINT64_MAX};  // its route's end when it was made or last renewed
    std::atomic<bool> left_behind{false};            // on a session that was not continued: no renewal moves its end
    std::atomic<int> code{LOGOS_OK};                 // a status every preparation on it is refused with
    std::atomic<int> released{0};
    std::mutex mu;
    logos_route_end_handler_t end_cb = nullptr;
    void* end_ud = nullptr;
    logos_subscription_end_handler_t sub_end_cb = nullptr;
    void* sub_end_ud = nullptr;
    struct Sub {
        std::string event;
        logos_event_handler_t handler = nullptr;
        void* ud = nullptr;
    };
    std::map<logos_subscription_id_t, Sub> subs;
    logos_subscription_id_t next_sub = 1;
    std::deque<Call> calls;  // prepared on it, in order
    bool ended = false;
    int running = 0;  // event handlers and end callbacks, which the release waits for [SPEC INTERFACE l.1436]
    std::condition_variable returned;

    struct Running {
        Handle& h;
        explicit Running(Handle& handle) : h(handle) { ++h.running; }  // under `mu`
        Running(const Running&) = delete;
        Running& operator=(const Running&) = delete;
        ~Running() {
            std::lock_guard<std::mutex> lock(h.mu);
            --h.running;
            h.returned.notify_all();
        }
    };

    // The methods prepared on it, in order.
    std::vector<std::string> methods() {
        std::lock_guard<std::mutex> lock(mu);
        std::vector<std::string> out;
        for (const auto& c : calls) out.push_back(c.method);
        return out;
    }
    std::size_t count(std::string_view method) {
        std::lock_guard<std::mutex> lock(mu);
        std::size_t n = 0;
        for (const auto& c : calls) n += c.method == method ? 1u : 0u;
        return n;
    }
    std::size_t subscriptions(std::string_view event = {}) {
        std::lock_guard<std::mutex> lock(mu);
        std::size_t n = 0;
        for (const auto& [id, s] : subs) n += event.empty() || s.event == event ? 1u : 0u;
        return n;
    }
    // Whether a call to `method` on it is held, not answered, cancelled or released yet.
    bool holds(std::string_view method) {
        std::lock_guard<std::mutex> lock(mu);
        for (auto& c : calls) {
            std::lock_guard<std::mutex> cl(c.mu);
            if (c.method == method && c.submitted && !c.answered && !c.cancelled && !c.released) return true;
        }
        return false;
    }
    bool cancelled(std::string_view method) {
        std::lock_guard<std::mutex> lock(mu);
        for (auto& c : calls) {
            std::lock_guard<std::mutex> cl(c.mu);
            if (c.method == method && c.cancelled) return true;
        }
        return false;
    }
    // An event to each subscription to `event` on it (empty: to every one), as the binding delivers one.
    void deliver(std::string_view event, const std::vector<std::uint8_t>& bytes) {
        std::vector<Sub> to;
        std::optional<Running> run;
        {
            std::lock_guard<std::mutex> lock(mu);
            run.emplace(*this);
            for (const auto& [id, s] : subs) {
                if (event.empty() || s.event == event) to.push_back(s);
            }
        }
        for (const auto& s : to) s.handler(s.event.c_str(), bytes.data(), bytes.size(), s.ud);
    }
    // The handle's end, and only that: its subscriptions deliver no more, and nobody is told of their end.
    void end(logos_error_code_t reason) {
        logos_route_end_handler_t cb = nullptr;
        void* ud = nullptr;
        std::optional<Running> run;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (ended) return;
            ended = true;
            run.emplace(*this);
            cb = end_cb;
            ud = end_ud;
            subs.clear();
        }
        if (cb != nullptr) cb(reason, ud);
    }
    // Each subscription's own end. The handle lives on.
    void end_subscriptions(logos_error_code_t reason) {
        logos_subscription_end_handler_t cb = nullptr;
        void* ud = nullptr;
        std::vector<logos_subscription_id_t> ended_subs;
        std::optional<Running> run;
        {
            std::lock_guard<std::mutex> lock(mu);
            run.emplace(*this);
            cb = sub_end_cb;
            ud = sub_end_ud;
            for (const auto& [id, s] : subs) ended_subs.push_back(id);
            subs.clear();
        }
        if (cb == nullptr) return;
        for (logos_subscription_id_t id : ended_subs) cb(id, reason, ud);
    }
    // Answers the first held call to `method`.
    inline bool answer_held(std::string_view method, Answer a);
};

inline void write_record(sdk::cbor::Writer& w, const std::string& id, std::optional<std::uint64_t> expires_at,
                         bool descriptor = false) {
    w.map(3u + (expires_at.has_value() ? 1u : 0u) + (descriptor ? 1u : 0u));  // deterministic order: shorter keys first
    w.text("route");
    w.text(id);
    w.text("state");
    w.text("ready");
    w.text("module");
    w.text("provider_module");
    if (expires_at.has_value()) {
        w.text("expires_at");
        w.uint(*expires_at);
    }
    if (descriptor) {
        w.text("invocation");
        w.map(0);
    }
}

inline std::string text_field(std::span<const std::uint8_t> params, std::string_view key) {
    auto v = sdk::decode_payload(params);
    if (!v || !v->is(sdk::cbor::Kind::Map)) return {};
    const sdk::cbor::Value* f = v->find(key);
    return f != nullptr && f->is(sdk::cbor::Kind::Text) ? std::string(f->text_view()) : std::string();
}

// Runs the answers to submitted calls on a thread of its own, as a binding answers on its own.
class Answerer {
public:
    Answerer() : thread_([this] { run(); }) {}
    ~Answerer() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    void post(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            queue_.push_back(std::move(fn));
        }
        cv_.notify_all();
    }

private:
    void run() {
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
                if (queue_.empty()) return;
                fn = std::move(queue_.front());
                queue_.pop_front();
            }
            fn();
        }
    }
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    bool stop_ = false;
    std::thread thread_;
};

// Calls `c`'s completion with `a`, unless it was released or cancelled meanwhile.
inline void answer_call(Call& c, Answer a) {
    {
        std::lock_guard<std::mutex> lock(c.mu);
        if (c.released || c.cancelled || c.answered) return;
        c.answered = true;
        c.answering = true;
        c.answering_on = std::this_thread::get_id();
    }
    c.complete(c.user_data, logos_result_t{a.code, nullptr, nullptr, 0}, a.bytes.empty() ? nullptr : a.bytes.data(),
               a.bytes.size(), logos_response_owner_t{});
    {
        std::lock_guard<std::mutex> lock(c.mu);
        c.answering = false;
    }
    c.cv.notify_all();
}

struct Rc {
    std::atomic<std::uint64_t> now{kT0};  // the Runtime's wall clock, Unix ms; the lease's too
    std::uint64_t validity;               // 0: routes without `expires_at`
    std::atomic<int> establish_code{LOGOS_OK};
    std::atomic<int> renew_code{LOGOS_OK};
    std::atomic<int> subscribe_code{LOGOS_OK};  // a status every handle's `subscribe` is refused with
    std::atomic<int> subscribes{0};             // each `subscribe` on a handle, a refused one too
    std::atomic<int> establishes{0};
    std::atomic<int> renews{0};
    std::atomic<int> closes{0};

    std::mutex mu;
    std::function<Answer(std::string_view method, std::size_t handle)> respond;  // under `mu`
    std::map<std::string, std::uint64_t> expiry;  // route id -> expires_at
    std::string replace;                          // `replace_next`: the route it is for
    std::map<std::string, bool> closed;
    std::deque<Handle> handles;  // every materialization, in order
    std::deque<Call> rc_calls;   // the prepared Runtime Control calls (a confined lease's), never answered here
    int next_route = 1;
    logos_runtime_control_binding_t binding{vtable(), this};
    Answerer answerer;  // last: joined first

    explicit Rc(std::uint64_t validity_ms = 60'000u) : validity(validity_ms) {}

    void advance(std::uint64_t ms) { now.fetch_add(ms); }
    // The next renewal of `handle(i)`'s route that succeeds makes a new handle beside the live one. When that route
    // ends first, nothing comes of it: another route's renewals are plain ones.
    void replace_next(std::size_t i) {
        std::lock_guard<std::mutex> lock(mu);
        if (i < handles.size()) replace = handles[i].route_id;
    }
    void set_respond(std::function<Answer(std::string_view, std::size_t)> fn) {
        std::lock_guard<std::mutex> lock(mu);
        respond = std::move(fn);
    }
    Answer answer_for(std::string_view method, std::size_t handle) {
        std::function<Answer(std::string_view, std::size_t)> fn;
        {
            std::lock_guard<std::mutex> lock(mu);
            fn = respond;
        }
        return fn ? fn(method, handle) : fail(LOGOS_ERR_METHOD_NOT_FOUND);
    }
    // A handle that was never made reads as a fresh one, so a check on it fails instead of the test crashing.
    Handle& handle(std::size_t i) {
        static Handle none;
        std::lock_guard<std::mutex> lock(mu);
        return i < handles.size() ? handles[i] : none;
    }
    std::size_t handle_count() {
        std::lock_guard<std::mutex> lock(mu);
        return handles.size();
    }
    // The handles a method was prepared on, by index.
    std::vector<std::size_t> handles_with(std::string_view method) {
        std::vector<std::size_t> out;
        const std::size_t n = handle_count();
        for (std::size_t i = 0; i < n; ++i) {
            if (handle(i).count(method) > 0) out.push_back(i);
        }
        return out;
    }

    // The answer to the Runtime Control's `method` now: a status and a response.
    std::pair<logos_error_code_t, std::vector<std::uint8_t>> rc_answer(std::string_view method,
                                                                        std::span<const std::uint8_t> params) {
        std::vector<std::uint8_t> out;
        sdk::cbor::Writer w(out);
        std::lock_guard<std::mutex> lock(mu);
        if (method == "establish_route") {
            establishes.fetch_add(1);
            if (establish_code.load() != LOGOS_OK) return {static_cast<logos_error_code_t>(establish_code.load()), {}};
            const std::string id = "route-" + std::to_string(next_route++);
            std::optional<std::uint64_t> exp;
            if (validity > 0) {
                exp = now.load() + validity;
                expiry[id] = *exp;
            }
            w.map(3);
            w.text("routes");
            w.array(1);
            write_record(w, id, exp);
            w.text("partial");
            w.boolean(false);
            w.text("continuations");
            w.array(0);
            return {LOGOS_OK, out};
        }
        if (method == "renew_route") {
            renews.fetch_add(1);
            const std::string id = text_field(params, "route");
            if (renew_code.load() != LOGOS_OK) return {static_cast<logos_error_code_t>(renew_code.load()), {}};
            // [SPEC RUNTIME l.3332, l.3585, l.3594-3596] An expired route is not renewed (NOT_AUTHORISED), nor a closed
            // one (NOT_READY), by cause (l.1271-1272).
            const auto e = expiry.find(id);
            if (e != expiry.end() && now.load() >= e->second) return {LOGOS_ERR_NOT_AUTHORISED, {}};
            if (closed[id]) return {LOGOS_ERR_NOT_READY, {}};
            std::optional<std::uint64_t> exp;
            if (validity > 0) {
                exp = now.load() + validity;
                expiry[id] = *exp;
            }
            const bool replaced = !replace.empty() && replace == id;
            if (replaced) replace.clear();
            for (Handle& h : handles) {
                if (h.route_id != id) continue;
                if (replaced) {
                    h.left_behind.store(true);
                } else if (exp.has_value() && !h.left_behind.load() && now.load() < h.ends_at.load()) {
                    h.ends_at.store(*exp);
                }
            }
            w.map(replaced ? 2u : 1u);
            w.text("route");
            write_record(w, id, exp, replaced);
            if (replaced) {
                w.text("session");
                w.map(1);
                w.text("outcome");
                w.text("not-continued");
            }
            return {LOGOS_OK, out};
        }
        if (method == "close_route") {
            closes.fetch_add(1);
            closed[text_field(params, "route")] = true;
            w.map(1);
            w.text("state");
            w.text("closed");
            return {LOGOS_OK, out};
        }
        return {LOGOS_ERR_METHOD_NOT_FOUND, {}};
    }

    static Handle& handle_of(logos_route_handle_t* r) { return *static_cast<Handle*>(r->state); }
    static Call& call_of(logos_async_call_t* c) { return *static_cast<Call*>(c->state); }

    static const logos_async_call_vtable_t* call_vtable() {
        static const logos_async_call_vtable_t v = {
            sdk::kAsyncCallAbiVersion,
            sizeof(logos_async_call_vtable_t),
            [](logos_async_call_t* c) {  // submit
                Call& call = call_of(c);
                {
                    std::lock_guard<std::mutex> lock(call.mu);
                    call.submitted = true;
                }
                if (call.handle == SIZE_MAX) return;
                Rc* rc = call.rc;
                Answer a = rc->answer_for(call.method, call.handle);
                if (a.hold) return;
                rc->answerer.post([&call, a = std::move(a)]() mutable { answer_call(call, std::move(a)); });
            },
            [](logos_async_call_t* c) {  // cancel: the binding drops it; the caller releases it
                Call& call = call_of(c);
                std::lock_guard<std::mutex> lock(call.mu);
                call.cancelled = true;
            },
            [](logos_async_call_t* c) {  // release: never while its answer runs on another thread
                Call& call = call_of(c);
                std::unique_lock<std::mutex> lock(call.mu);
                if (call.answering_on != std::this_thread::get_id()) {
                    call.cv.wait(lock, [&] { return !call.answering; });
                }
                call.released = true;
            },
        };
        return &v;
    }

    static const logos_route_vtable_t* route_vtable() {
        static const logos_route_vtable_t v = {
            sdk::kRouteVtableAbiVersion,
            sizeof(logos_route_vtable_t),
            [](logos_route_handle_t*, const char*, const std::uint8_t*, std::size_t, std::uint8_t**, std::size_t*) {
                return answer_code(LOGOS_ERR_NOT_READY);  // the clients here prepare their calls
            },
            [](logos_route_handle_t*, std::uint8_t* p, std::size_t) { delete[] p; },
            [](logos_route_handle_t* r, const char* event, logos_event_handler_t h, void* ud,
               logos_subscription_id_t* out) {
                Handle& m = handle_of(r);
                if (m.rc != nullptr) m.rc->subscribes.fetch_add(1);
                std::lock_guard<std::mutex> lock(m.mu);
                if (m.ended) return answer_code(LOGOS_ERR_TRANSPORT);
                if (m.code.load() != LOGOS_OK) return answer_code(static_cast<logos_error_code_t>(m.code.load()));
                if (m.rc != nullptr && m.rc->subscribe_code.load() != LOGOS_OK) {
                    return answer_code(static_cast<logos_error_code_t>(m.rc->subscribe_code.load()));
                }
                *out = m.next_sub++;
                m.subs.emplace(*out, Handle::Sub{event, h, ud});
                return answer_ok();
            },
            [](logos_route_handle_t* r, logos_subscription_id_t id) {
                Handle& m = handle_of(r);
                std::lock_guard<std::mutex> lock(m.mu);
                m.subs.erase(id);
                return answer_ok();
            },
            [](logos_route_handle_t* r) {  // release: not while one of its callbacks runs
                Handle& m = handle_of(r);
                {
                    std::unique_lock<std::mutex> lock(m.mu);
                    m.returned.wait(lock, [&] { return m.running == 0; });
                }
                m.released.fetch_add(1);
            },
            [](logos_route_handle_t* r, const char* method, const std::uint8_t* p, std::size_t n,
               const logos_async_options_t*, const logos_async_callbacks_t* cbs, logos_async_call_t* out) {
                Handle& h = handle_of(r);
                {
                    std::lock_guard<std::mutex> lock(h.mu);
                    if (h.ended) return answer_code(LOGOS_ERR_TRANSPORT);
                    if (h.code.load() != LOGOS_OK) return answer_code(static_cast<logos_error_code_t>(h.code.load()));
                }
                return answer_ok_or_expired(h, method, p, n, cbs, out);
            },
            [](logos_route_handle_t* r, logos_route_end_handler_t cb, void* ud) {
                Handle& m = handle_of(r);
                std::lock_guard<std::mutex> lock(m.mu);
                m.end_cb = cb;
                m.end_ud = ud;
                return answer_ok();
            },
            [](logos_route_handle_t* r, logos_subscription_end_handler_t cb, void* ud) {
                Handle& m = handle_of(r);
                std::lock_guard<std::mutex> lock(m.mu);
                m.sub_end_cb = cb;
                m.sub_end_ud = ud;
                return answer_ok();
            },
        };
        return &v;
    }

    // A preparation on `h`: refused with NOT_AUTHORISED past its end, else a call of its own.
    static logos_result_t answer_ok_or_expired(Handle& h, const char* method, const std::uint8_t* p, std::size_t n,
                                               const logos_async_callbacks_t* cbs, logos_async_call_t* out);

    static const logos_runtime_control_vtable_t* vtable() {
        static const logos_runtime_control_vtable_t v = {
            sdk::kRuntimeControlVtableAbiVersion,
            sizeof(logos_runtime_control_vtable_t),
            {},
            [](const logos_runtime_control_binding_t* b, const char* m, const std::uint8_t* p, std::size_t n,
               std::uint8_t** out, std::size_t* out_n) {
                auto* self = static_cast<Rc*>(b->state);
                auto [code, bytes] = self->rc_answer(m, {p, n});
                if (code != LOGOS_OK) return answer_code(code);
                *out_n = bytes.size();
                *out = new std::uint8_t[bytes.size()];
                std::memcpy(*out, bytes.data(), bytes.size());
                return answer_ok();
            },
            [](const logos_runtime_control_binding_t*, std::uint8_t* p, std::size_t) { delete[] p; },
            [](const logos_runtime_control_binding_t*, const char*, logos_event_handler_t, void*,
               logos_subscription_id_t*) { return answer_code(LOGOS_ERR_NOT_READY); },
            [](const logos_runtime_control_binding_t*, logos_subscription_id_t) { return answer_ok(); },
            [](const logos_runtime_control_binding_t* b, const char* route_id, const std::uint8_t[32],
               const std::uint8_t*, std::size_t, logos_route_handle_t* out) {  // materialize
                auto* self = static_cast<Rc*>(b->state);
                std::lock_guard<std::mutex> lock(self->mu);
                Handle& h = self->handles.emplace_back();
                h.rc = self;
                h.index = self->handles.size() - 1;
                h.route_id = route_id;
                if (auto e = self->expiry.find(route_id); e != self->expiry.end()) h.ends_at.store(e->second);
                *out = logos_route_handle_t{route_vtable(), &h};
                return answer_ok();
            },
            [](const logos_runtime_control_binding_t*, const std::uint8_t*, std::size_t, const std::uint8_t[32],
               logos_runtime_control_binding_t*, std::uint64_t*) { return answer_code(LOGOS_ERR_NOT_READY); },
            [](logos_runtime_control_binding_t*) {},
            [](const logos_runtime_control_binding_t* b, const char* m, const std::uint8_t* p, std::size_t n,
               const logos_async_options_t*, const logos_async_callbacks_t* cbs, logos_async_call_t* out) {
                auto* self = static_cast<Rc*>(b->state);
                std::lock_guard<std::mutex> lock(self->mu);
                Call& c = self->rc_calls.emplace_back();
                c.rc = self;
                c.handle = SIZE_MAX;
                c.complete = cbs->complete;
                c.user_data = cbs->user_data;
                c.method = m;
                c.params.assign(p, p + n);
                *out = logos_async_call_t{call_vtable(), &c};
                return answer_ok();
            },
            [](const logos_runtime_control_binding_t*, logos_subscription_end_handler_t, void*) {
                return answer_ok();
            },
        };
        return &v;
    }
};

inline logos_result_t Rc::answer_ok_or_expired(Handle& h, const char* method, const std::uint8_t* p, std::size_t n,
                                               const logos_async_callbacks_t* cbs, logos_async_call_t* out) {
    if (h.rc != nullptr && h.rc->now.load() >= h.ends_at.load()) {
        return answer_code(LOGOS_ERR_NOT_AUTHORISED);
    }
    std::lock_guard<std::mutex> lock(h.mu);
    Call& c = h.calls.emplace_back();
    c.rc = h.rc;
    c.handle = h.index;
    c.complete = cbs->complete;
    c.user_data = cbs->user_data;
    c.method = method;
    c.params.assign(p, p + n);
    *out = logos_async_call_t{call_vtable(), &c};
    return answer_ok();
}

inline bool Handle::answer_held(std::string_view method, Answer a) {
    Call* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu);
        for (auto& c : calls) {
            std::lock_guard<std::mutex> cl(c.mu);
            if (c.method == method && c.submitted && !c.answered && !c.cancelled && !c.released) {
                target = &c;
                break;
            }
        }
    }
    if (target == nullptr) return false;
    answer_call(*target, std::move(a));
    return true;
}

// A route set over the mock, shared (not confined), and the clock that the Runtime and the lease share. Make it
// before the client under test, so that it outlives it.
struct Stage {
    Rc rc;
    sdk::LazyServiceThread svc;
    std::shared_ptr<sdk::ReleaseSet> releases = std::make_shared<sdk::ReleaseSet>();

    explicit Stage(std::uint64_t validity_ms = 60'000u) : rc(validity_ms) {}
    ~Stage() {
        releases->sweep_all();
        svc.close();
        releases->sweep_all();
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    sdk::RouteSet route_set() { return sdk::RouteSet::from_raw(&rc.binding, releases, &svc, &svc); }
    sdk::WallClock clock() {
        return [this] { return rc.now.load(); };
    }
};

}  // namespace route_lease_mock

#endif  // ROUTE_LEASE_MOCK_HPP
