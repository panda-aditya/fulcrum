#include "workloads.hpp"

#include "replay_hash.hpp"

#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_book.hpp"
#include "fulcrum/order_generator.hpp"
#include "fulcrum/venue.hpp"

#include <chrono>
#include <limits>
#include <random>
#include <stdexcept>

namespace fulcrum::bench {

const char* name(WorkloadKind kind) {
    switch (kind) {
    case WorkloadKind::Book: return "book";
    case WorkloadKind::Engine: return "engine";
    case WorkloadKind::EngineFok: return "engine-fok";
    case WorkloadKind::Venue: return "venue";
    case WorkloadKind::VenueStrict: return "venue-strict";
    }
    return "unknown";
}

const char* name(OpKind kind) {
    switch (kind) {
    case OpKind::Add: return "add / no trade";
    case OpKind::Trade: return "traded";
    case OpKind::Cancel: return "cancel";
    case OpKind::Rejected: return "rejected";
    }
    return "unknown";
}

bool PassOutcome::same_work_as(const PassOutcome& o) const {
    return calls == o.calls && skipped == o.skipped && trades == o.trades &&
           book_orders_start == o.book_orders_start && book_orders_end == o.book_orders_end &&
           outcomes == o.outcomes && result_hash == o.result_hash && state_hash == o.state_hash &&
           checksum == o.checksum;
}

Stream make_stream(WorkloadKind kind, std::uint64_t seed, std::size_t warmup, std::size_t events) {
    OrderGenerator::Config config;
    config.random_seed = seed;
    config.account_count = 8;
    if (kind == WorkloadKind::Book) {
        // The book never matches, so with the default 30% cancels it would
        // grow by 40% of all messages. At 50% its size does a random walk.
        config.cancel_probability = 0.5;
    }
    OrderGenerator generator(config);
    std::mt19937_64 tif_rng(seed ^ 0xF0C0F0C0ULL); // raw output only: the same on every platform

    Stream stream{kind, {}, warmup};
    stream.messages.reserve(warmup + events);
    for (std::size_t i = 0; i < warmup + events; ++i) {
        const auto e = generator.next();
        Message m{};
        m.type = (e.type == OrderGenerator::EventType::Add) ? Message::Type::Add : Message::Type::Cancel;
        m.side = e.side;
        m.time_in_force = TimeInForce::GTC;
        m.account = e.account;
        m.id = e.order_id;
        m.price = e.price;
        m.quantity = e.quantity;
        m.timestamp_ns = e.timestamp_ns;
        if (kind == WorkloadKind::EngineFok && m.type == Message::Type::Add && tif_rng() % 5 == 0) {
            m.time_in_force = TimeInForce::FOK;
        }
        stream.messages.push_back(m);
    }
    return stream;
}

namespace {

constexpr AccountId kAccounts = 8;

std::uint64_t mix_checksum(std::uint64_t checksum, std::uint64_t value) {
    return checksum * 1099511628211ULL + value;
}

// --- Book: OrderBook directly ---------------------------------------------

class BookTarget {
public:
    using Result = int;

    bool can_send(const Message&) const { return true; }

    Result call(const Message& m) {
        if (m.type == Message::Type::Add) {
            book_.add_order(m.id, m.account, m.side, m.price, m.quantity);
        } else {
            book_.cancel_order(m.id);
        }
        return 0;
    }

    static OpKind classify(const Message& m, const Result&) {
        return m.type == Message::Type::Add ? OpKind::Add : OpKind::Cancel;
    }
    static std::uint64_t summarize(const Message& m, const Result&) { return m.type == Message::Type::Add ? 1 : 2; }

    void absorb(const Message& m, const Result&, PassOutcome&, replay::ReplayHash& h) const {
        h.mix(m.type == Message::Type::Add ? 1 : 2);
        h.mix(m.id);
    }
    std::size_t resting() const { return book_.order_count(); }
    void hash_state(replay::ReplayHash& h) const { h.book(book_); }

private:
    OrderBook book_{"BENCH"};
};

// --- Engine: MatchingEngine, no risk --------------------------------------

class EngineTarget {
public:
    using Result = MatchingEngine::NewOrderResult;

    // The generator doesn't know about fills, so its cancel can name an
    // order that has already gone; such a cancel isn't sent.
    bool can_send(const Message& m) const {
        return m.type == Message::Type::Add || engine_.book().contains(m.id);
    }

    Result call(const Message& m) {
        if (m.type == Message::Type::Add) {
            return engine_.submit({m.id, m.account, m.side, OrderType::Limit, m.price, m.quantity, m.time_in_force});
        }
        engine_.cancel_order(m.id);
        return {};
    }

    static OpKind classify(const Message& m, const Result& r) {
        if (m.type == Message::Type::Cancel) return OpKind::Cancel;
        if (r.rejected) return OpKind::Rejected;
        return r.trades.empty() ? OpKind::Add : OpKind::Trade;
    }
    static std::uint64_t summarize(const Message&, const Result& r) {
        return (r.trades.size() << 40) ^ (r.self_trade_cancelled.size() << 32) ^ (r.rejected ? 1ULL << 31 : 0) ^
               r.resting_quantity;
    }

    void absorb(const Message& m, const Result& r, PassOutcome& out, replay::ReplayHash& h) const {
        h.mix(m.type == Message::Type::Add ? 1 : 2);
        h.mix(m.id);
        if (m.type == Message::Type::Add) {
            h.engine_result(r);
            out.trades += r.trades.size();
            if (r.rejected) ++out.outcomes["FOK unfilled"];
            if (!r.self_trade_cancelled.empty()) out.outcomes["self-trade cancels"] += r.self_trade_cancelled.size();
        }
    }
    std::size_t resting() const { return engine_.book().order_count(); }
    void hash_state(replay::ReplayHash& h) const { h.book(engine_.book()); }

private:
    MatchingEngine engine_{"BENCH"};
};

// --- Venue: risk, matching and positions ----------------------------------

RiskLimits generous_limits() {
    RiskLimits l;
    l.max_order_quantity = 1'000'000;
    l.max_order_notional = std::numeric_limits<std::int64_t>::max() / 4;
    l.max_long = 1'000'000'000;
    l.max_short = 1'000'000'000;
    l.price_band_ticks = 10'000;
    // Effectively off: a 1 ns window holds at most the current message.
    l.max_orders_per_window = std::numeric_limits<std::uint32_t>::max();
    l.rate_window = 1;
    l.max_loss = std::numeric_limits<std::int64_t>::max() / 4;
    return l;
}

// The stress test's limits: size, notional and position caps that bind,
// a slow rate limit on account 3, and tight loss limits on 1 and 2.
RiskLimits strict_limits(AccountId account) {
    RiskLimits l;
    l.max_order_quantity = (account == 8) ? 30 : 80;
    l.max_order_notional = 10'100 * 70;
    l.max_long = 100 + 25 * static_cast<std::int64_t>(account);
    l.max_short = 100 + 20 * static_cast<std::int64_t>(account);
    l.price_band_ticks = 60;
    l.max_orders_per_window = (account == 3) ? 1 : 1000;
    l.rate_window = 20'000'000;
    l.max_loss = (account <= 2) ? 2'000 : 1'000'000'000;
    return l;
}

class VenueTarget {
public:
    using Result = Venue::Result;

    explicit VenueTarget(bool strict) : venue_("BENCH", config()) {
        for (AccountId a = 1; a <= kAccounts; ++a) venue_.register_account(a, strict ? strict_limits(a) : generous_limits());
    }

    bool can_send(const Message&) const { return true; } // stale cancels are real venue traffic

    Result call(const Message& m) {
        if (m.type == Message::Type::Add) {
            return venue_.submit({m.id, m.account, m.side, OrderType::Limit, m.price, m.quantity, m.time_in_force},
                                 m.timestamp_ns);
        }
        return venue_.cancel(m.id, m.account, m.timestamp_ns);
    }

    static OpKind classify(const Message& m, const Result& r) {
        if (r.status != Venue::Status::Accepted) return OpKind::Rejected;
        if (m.type == Message::Type::Cancel) return OpKind::Cancel;
        return r.trades.empty() ? OpKind::Add : OpKind::Trade;
    }
    static std::uint64_t summarize(const Message&, const Result& r) {
        return (static_cast<std::uint64_t>(r.status) << 56) ^ (r.trades.size() << 40) ^
               (r.kill_cancelled.size() << 32) ^ r.resting_quantity;
    }

    void absorb(const Message& m, const Result& r, PassOutcome& out, replay::ReplayHash& h) const {
        h.mix(m.type == Message::Type::Add ? 1 : 2);
        h.mix(m.id);
        h.venue_result(r);
        out.trades += r.trades.size();
        ++out.outcomes[std::string("status: ") + to_string(r.status)];
        if (r.reject_reason) ++out.outcomes[std::string("reject: ") + to_string(*r.reject_reason)];
        if (!r.killed_accounts.empty()) out.outcomes["accounts killed"] += r.killed_accounts.size();
    }
    std::size_t resting() const { return venue_.book().order_count(); }
    void hash_state(replay::ReplayHash& h) const {
        h.book(venue_.book());
        h.ledger(venue_.positions());
    }

private:
    static VenueConfig config() {
        VenueConfig c;
        c.reference_seed = 10'000;
        c.max_abs_price = 1'000'000;
        return c;
    }
    Venue venue_;
};

// --- Drivers --------------------------------------------------------------

template <class Target>
void warm_up(Target& target, const Stream& stream) {
    for (std::size_t i = 0; i < stream.warmup; ++i) {
        const Message& m = stream.messages[i];
        if (target.can_send(m)) (void)target.call(m);
    }
}

template <class Target>
LatencyPass latency_pass(Target& target, const Stream& stream, const Stopwatch& sw) {
    warm_up(target, stream);

    LatencyPass pass;
    PassOutcome& out = pass.outcome;
    replay::ReplayHash hash;
    out.book_orders_start = target.resting();
    pass.sent.assign(stream.messages.size() - stream.warmup, false);

    for (std::size_t i = stream.warmup; i < stream.messages.size(); ++i) {
        const Message& m = stream.messages[i];
        if (!target.can_send(m)) {
            ++out.skipped;
            hash.mix(3);
            hash.mix(m.id);
            continue;
        }
        pass.sent[i - stream.warmup] = true;

        const auto mark = sw.start();
        const auto result = target.call(m);
        const auto ns = sw.stop(mark);

        ++out.calls;
        out.checksum = mix_checksum(out.checksum, Target::summarize(m, result));
        target.absorb(m, result, out, hash);
        if (!ns) {
            ++pass.migrated;
            continue;
        }
        pass.by_op[static_cast<std::size_t>(Target::classify(m, result))].record(*ns);
        pass.all.record(*ns);
    }

    out.book_orders_end = target.resting();
    replay::ReplayHash state;
    target.hash_state(state);
    out.state_hash = state.value();
    hash.mix(out.state_hash);
    out.result_hash = hash.value();
    return pass;
}

template <class Target>
ThroughputPass throughput_pass(Target& target, const Stream& stream, const std::vector<bool>& sent) {
    warm_up(target, stream);

    // Only the messages that are really sent, gathered before the clock
    // starts, so the timed loop makes calls and nothing else.
    std::vector<const Message*> work;
    work.reserve(stream.messages.size() - stream.warmup);
    for (std::size_t i = stream.warmup; i < stream.messages.size(); ++i) {
        if (sent[i - stream.warmup]) work.push_back(&stream.messages[i]);
    }

    ThroughputPass pass;
    std::uint64_t checksum = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (const Message* m : work) checksum = mix_checksum(checksum, Target::summarize(*m, target.call(*m)));
    const auto t1 = std::chrono::steady_clock::now();

    pass.calls = work.size();
    pass.checksum = checksum;
    pass.elapsed_ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    replay::ReplayHash state;
    target.hash_state(state);
    pass.state_hash = state.value();
    return pass;
}

} // namespace

LatencyPass run_latency_pass(const Stream& stream, const Stopwatch& stopwatch) {
    switch (stream.kind) {
    case WorkloadKind::Book: {
        BookTarget t;
        return latency_pass(t, stream, stopwatch);
    }
    case WorkloadKind::Engine:
    case WorkloadKind::EngineFok: {
        EngineTarget t;
        return latency_pass(t, stream, stopwatch);
    }
    case WorkloadKind::Venue:
    case WorkloadKind::VenueStrict: {
        VenueTarget t(stream.kind == WorkloadKind::VenueStrict);
        return latency_pass(t, stream, stopwatch);
    }
    }
    throw std::logic_error("run_latency_pass: unknown workload");
}

ThroughputPass run_throughput_pass(const Stream& stream, const std::vector<bool>& sent) {
    if (sent.size() != stream.messages.size() - stream.warmup) {
        throw std::invalid_argument("run_throughput_pass: `sent` doesn't match the stream");
    }
    switch (stream.kind) {
    case WorkloadKind::Book: {
        BookTarget t;
        return throughput_pass(t, stream, sent);
    }
    case WorkloadKind::Engine:
    case WorkloadKind::EngineFok: {
        EngineTarget t;
        return throughput_pass(t, stream, sent);
    }
    case WorkloadKind::Venue:
    case WorkloadKind::VenueStrict: {
        VenueTarget t(stream.kind == WorkloadKind::VenueStrict);
        return throughput_pass(t, stream, sent);
    }
    }
    throw std::logic_error("run_throughput_pass: unknown workload");
}

} // namespace fulcrum::bench
