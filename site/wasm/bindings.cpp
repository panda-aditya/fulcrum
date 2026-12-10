// Browser bindings for Fulcrum's core: the venue (risk, matching, positions),
// the seeded order generator and the LOBSTER replayer.
//
// Every call returns a plain object with `ok`. The core throws on bad input
// (a zero quantity, limits that could overflow, a malformed file row); each
// binding catches that and returns { ok: false, message } instead, so the
// page never aborts on something a visitor typed.
//
// Integers: JavaScript numbers are only trusted to hold integers up to
// 2^53 − 1. Prices, quantities and ids cross the boundary as numbers only
// after a check that they are whole and within that range; anything else
// is refused, never rounded. The replay hash, which is a full 64-bit value,
// crosses as a BigInt and as a hex string.

#include "fulcrum/lobster.hpp"
#include "fulcrum/lobster_replay.hpp"
#include "fulcrum/order_generator.hpp"
#include "fulcrum/venue.hpp"

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using emscripten::val;
using namespace fulcrum;

namespace {

constexpr std::int64_t kMaxSafe = 9'007'199'254'740'991; // 2^53 − 1

std::int64_t to_i64(const val& v, const char* what) {
    if (!v.isNumber()) throw std::invalid_argument(std::string(what) + " must be a number");
    const double d = v.as<double>();
    if (!std::isfinite(d) || std::trunc(d) != d || std::fabs(d) > static_cast<double>(kMaxSafe)) {
        throw std::invalid_argument(std::string(what) + " must be a whole number below 2^53");
    }
    return static_cast<std::int64_t>(d);
}

std::uint64_t to_u64(const val& v, const char* what) {
    const std::int64_t x = to_i64(v, what);
    if (x < 0) throw std::invalid_argument(std::string(what) + " must not be negative");
    return static_cast<std::uint64_t>(x);
}

// Checked conversions: embind's own as<>() throws a JavaScript exception on a wrong type, which would escape the
// {ok:false} contract, so every value from JavaScript is type-checked here first.
std::string to_string(const val& v, const char* what) {
    if (!v.isString()) throw std::invalid_argument(std::string(what) + " must be a string");
    return v.as<std::string>();
}

double to_double(const val& v, const char* what) {
    if (!v.isNumber()) throw std::invalid_argument(std::string(what) + " must be a number");
    const double d = v.as<double>();
    if (!std::isfinite(d)) throw std::invalid_argument(std::string(what) + " must be finite");
    return d;
}

bool to_bool(const val& v, const char* what) {
    if (v.typeOf().as<std::string>() != "boolean") throw std::invalid_argument(std::string(what) + " must be true or false");
    return v.as<bool>();
}

bool is_object(const val& v) { return !v.isNull() && v.typeOf().as<std::string>() == "object"; }

val field(const val& object, const char* name) {
    if (!is_object(object)) throw std::invalid_argument("expected an object");
    return object[name];
}

val num(std::int64_t x) {
    if (x > kMaxSafe || x < -kMaxSafe) throw std::overflow_error("a result is beyond 2^53 and can't be shown exactly");
    return val(static_cast<double>(x));
}

val num(std::uint64_t x) {
    if (x > static_cast<std::uint64_t>(kMaxSafe)) throw std::overflow_error("a result is beyond 2^53 and can't be shown exactly");
    return val(static_cast<double>(x));
}

val opt(const std::optional<Price>& p) { return p ? num(*p) : val::null(); }

std::string hex(std::uint64_t x) {
    char buffer[19];
    std::snprintf(buffer, sizeof buffer, "0x%016llx", static_cast<unsigned long long>(x));
    return buffer;
}

template <class F>
val guarded(F&& f) {
    try {
        val result = f();
        result.set("ok", true);
        return result;
    } catch (const std::exception& e) {
        val result = val::object();
        result.set("ok", false);
        result.set("message", std::string(e.what()));
        return result;
    }
}

Side parse_side(const val& v) {
    const std::string s = to_string(v, "side");
    if (s == "buy") return Side::Buy;
    if (s == "sell") return Side::Sell;
    throw std::invalid_argument("side must be \"buy\" or \"sell\"");
}

const char* side_name(Side side) { return side == Side::Buy ? "buy" : "sell"; }

val trade_val(const Trade& t) {
    val o = val::object();
    o.set("seq", num(t.seq));
    o.set("buyOrder", num(t.buy_order_id));
    o.set("sellOrder", num(t.sell_order_id));
    o.set("buyAccount", t.buy_account);
    o.set("sellAccount", t.sell_account);
    o.set("aggressor", num(t.aggressor_order_id));
    o.set("price", num(t.price));
    o.set("quantity", num(t.quantity));
    return o;
}

template <class T, class F>
val array(const std::vector<T>& items, F&& convert) {
    val a = val::array();
    for (const T& item : items) a.call<void>("push", convert(item));
    return a;
}

val result_val(const Venue::Result& r) {
    val o = val::object();
    o.set("status", std::string(to_string(r.status)));
    o.set("reason", r.reject_reason ? val(std::string(to_string(*r.reject_reason))) : val::null());
    o.set("trades", array(r.trades, trade_val));
    o.set("resting", num(r.resting_quantity));
    o.set("selfTradeCancelled", array(r.self_trade_cancelled, [](const MatchingEngine::SelfTradeCancel& c) {
        val x = val::object();
        x.set("id", num(c.order_id));
        x.set("quantity", num(c.quantity));
        return x;
    }));
    o.set("aggressorCancelled", num(r.aggressor_cancelled_quantity));
    o.set("killedAccounts", array(r.killed_accounts, [](AccountId a) { return val(a); }));
    o.set("killCancelled", array(r.kill_cancelled, [](OrderId id) { return num(id); }));
    return o;
}

val levels_val(const std::vector<std::pair<Price, Quantity>>& levels) {
    return array(levels, [](const std::pair<Price, Quantity>& l) {
        val x = val::array();
        x.call<void>("push", num(l.first));
        x.call<void>("push", num(l.second));
        return x;
    });
}

// ---- Venue -------------------------------------------------------------

class Engine {
public:
    val init(val config) {
        return guarded([&] {
            VenueConfig c;
            c.reference_seed = to_i64(field(config, "referenceSeed"), "referenceSeed");
            c.max_abs_price = to_i64(field(config, "maxAbsPrice"), "maxAbsPrice");
            const val policy = field(config, "selfTradePolicy");
            if (!policy.isUndefined() && to_string(policy, "selfTradePolicy") == "CancelAggressor") {
                c.self_trade_policy = SelfTradePolicy::CancelAggressor;
            }
            const val symbol = field(config, "symbol");
            venue_.reset();
            venue_.emplace(symbol.isString() ? symbol.as<std::string>() : std::string("FULCRUM"), c);
            return val::object();
        });
    }

    val register_account(val account, val limits) {
        return guarded([&] {
            RiskLimits l;
            l.max_order_quantity = to_u64(field(limits, "maxOrderQuantity"), "maxOrderQuantity");
            l.max_order_notional = to_i64(field(limits, "maxOrderNotional"), "maxOrderNotional");
            l.max_long = to_i64(field(limits, "maxLong"), "maxLong");
            l.max_short = to_i64(field(limits, "maxShort"), "maxShort");
            l.price_band_ticks = to_i64(field(limits, "priceBandTicks"), "priceBandTicks");
            const std::int64_t per_window = to_i64(field(limits, "maxOrdersPerWindow"), "maxOrdersPerWindow");
            if (per_window < 0 || per_window > 0xFFFFFFFFLL) throw std::invalid_argument("maxOrdersPerWindow is out of range");
            l.max_orders_per_window = static_cast<std::uint32_t>(per_window);
            l.rate_window = to_i64(field(limits, "rateWindow"), "rateWindow");
            l.max_loss = to_i64(field(limits, "maxLoss"), "maxLoss");
            venue().register_account(account_id(account), l);
            return val::object();
        });
    }

    val submit(val order, val now) {
        return guarded([&] {
            Venue::NewOrder o{};
            o.id = to_u64(field(order, "id"), "id");
            o.account = account_id(field(order, "account"));
            o.side = parse_side(field(order, "side"));
            const std::string type = to_string(field(order, "type"), "type");
            if (type == "limit") {
                o.type = OrderType::Limit;
            } else if (type == "market") {
                o.type = OrderType::Market;
            } else {
                throw std::invalid_argument("type must be \"limit\" or \"market\"");
            }
            o.price = o.type == OrderType::Limit ? to_i64(field(order, "price"), "price") : 0;
            o.quantity = to_u64(field(order, "quantity"), "quantity");
            const val tif = field(order, "tif");
            const std::string t = tif.isUndefined() ? "GTC" : to_string(tif, "tif");
            if (t == "GTC") {
                o.time_in_force = TimeInForce::GTC;
            } else if (t == "IOC") {
                o.time_in_force = TimeInForce::IOC;
            } else if (t == "FOK") {
                o.time_in_force = TimeInForce::FOK;
            } else {
                throw std::invalid_argument("tif must be GTC, IOC or FOK");
            }
            return result_val(venue().submit(o, to_i64(now, "now")));
        });
    }

    val cancel(val id, val account, val now) {
        return guarded([&] {
            return result_val(venue().cancel(to_u64(id, "id"), account_id(account), to_i64(now, "now")));
        });
    }

    val reduce(val id, val account, val quantity, val now) {
        return guarded([&] {
            return result_val(venue().reduce(to_u64(id, "id"), account_id(account), to_u64(quantity, "quantity"),
                                             to_i64(now, "now")));
        });
    }

    val replace(val id, val account, val price, val quantity, val now) {
        return guarded([&] {
            return result_val(venue().replace(to_u64(id, "id"), account_id(account), to_i64(price, "price"),
                                              to_u64(quantity, "quantity"), to_i64(now, "now")));
        });
    }

    val kill(val account, val engage_value) {
        return guarded([&] {
            const bool engage = to_bool(engage_value, "engage");
            val o = val::object();
            if (engage) {
                o.set("cancelled", array(venue().engage_kill_switch(account_id(account)), [](OrderId id) { return num(id); }));
            } else {
                venue().disengage_kill_switch(account_id(account));
                o.set("cancelled", val::array());
            }
            return o;
        });
    }

    val kill_all(val engage_value) {
        return guarded([&] {
            const bool engage = to_bool(engage_value, "engage");
            val o = val::object();
            if (engage) {
                o.set("cancelled", array(venue().engage_global_kill_switch(), [](OrderId id) { return num(id); }));
            } else {
                venue().disengage_global_kill_switch();
                o.set("cancelled", val::array());
            }
            return o;
        });
    }

    // The top of the book and the venue's state, `levels` deep each side.
    val state(val levels) {
        return guarded([&] {
            const Venue& v = venue();
            const std::uint64_t depth = to_u64(levels, "levels");
            val o = val::object();
            o.set("bestBid", opt(v.book().best_bid()));
            o.set("bestAsk", opt(v.book().best_ask()));
            o.set("lastTrade", opt(v.last_trade_price()));
            o.set("reference", num(v.reference_price()));
            o.set("halted", v.is_halted());
            o.set("globalKill", v.risk().global_kill_switch_engaged());
            o.set("orders", num(static_cast<std::uint64_t>(v.book().order_count())));
            o.set("bids", levels_val(v.book().bid_levels(depth)));
            o.set("asks", levels_val(v.book().ask_levels(depth)));
            return o;
        });
    }

    // The orders resting at one price, front of the queue first.
    val queue(val side, val price) {
        return guarded([&] {
            const OrderBook& book = venue().book();
            const auto ids = book.orders_at(parse_side(side), to_i64(price, "price"));
            val o = val::object();
            o.set("orders", array(ids, [&](OrderId id) {
                const Order& order = book.get_order(id);
                val x = val::object();
                x.set("id", num(order.id));
                x.set("account", order.account);
                x.set("quantity", num(order.quantity));
                x.set("seq", num(order.seq));
                return x;
            }));
            return o;
        });
    }

    val order(val id) {
        return guarded([&] {
            const OrderBook& book = venue().book();
            const OrderId order_id = to_u64(id, "id");
            val o = val::object();
            o.set("resting", book.contains(order_id));
            if (book.contains(order_id)) {
                const Order& order = book.get_order(order_id);
                o.set("account", order.account);
                o.set("side", std::string(side_name(order.side)));
                o.set("price", num(order.price));
                o.set("quantity", num(order.quantity));
                o.set("seq", num(order.seq));
            }
            return o;
        });
    }

    // One account's position, P&L at `mark` (the reference price when
    // omitted), open quantity and kill switch.
    val account(val account, val mark) {
        return guarded([&] {
            const Venue& v = venue();
            const AccountId a = account_id(account);
            const Price m = mark.isUndefined() || mark.isNull() ? v.reference_price() : to_i64(mark, "mark");
            const PositionKeeper& p = v.positions();
            val o = val::object();
            o.set("position", num(p.position(a)));
            o.set("realized", num(p.realized_pnl(a)));
            o.set("unrealized", num(p.unrealized_pnl(a, m)));
            o.set("total", num(p.total_pnl(a, m)));
            o.set("openBuy", num(v.book().open_quantity(a, Side::Buy)));
            o.set("openSell", num(v.book().open_quantity(a, Side::Sell)));
            o.set("killed", v.risk().is_registered(a) && v.kill_switch_engaged(a));
            o.set("registered", v.risk().is_registered(a));
            return o;
        });
    }

private:
    std::optional<Venue> venue_;

    Venue& venue() {
        if (!venue_) throw std::logic_error("the venue isn't set up yet");
        return *venue_;
    }

    static AccountId account_id(const val& v) {
        const std::int64_t a = to_i64(v, "account");
        if (a < 0 || a > 0xFFFFFFFFLL) throw std::invalid_argument("account is out of range");
        return static_cast<AccountId>(a);
    }
};

// ---- Order generator ---------------------------------------------------

class Generator {
public:
    val init(val config) {
        return guarded([&] {
            OrderGenerator::Config c;
            c.start_mid_price = to_i64(field(config, "mid"), "mid");
            c.price_band = to_i64(field(config, "band"), "band");
            c.min_quantity = to_u64(field(config, "minQuantity"), "minQuantity");
            c.max_quantity = to_u64(field(config, "maxQuantity"), "maxQuantity");
            c.mean_interarrival_seconds = to_double(field(config, "meanInterarrival"), "meanInterarrival");
            c.cancel_probability = to_double(field(config, "cancelProbability"), "cancelProbability");
            c.random_seed = to_u64(field(config, "seed"), "seed");
            const std::int64_t accounts = to_i64(field(config, "accounts"), "accounts");
            if (c.price_band < 0 || c.min_quantity == 0 || c.min_quantity > c.max_quantity ||
                !(c.mean_interarrival_seconds > 0) || !(c.cancel_probability >= 0 && c.cancel_probability <= 1) ||
                accounts < 1 || accounts > 1000) {
                throw std::invalid_argument("generator config is out of range");
            }
            c.account_count = static_cast<std::uint32_t>(accounts);
            generator_ = std::make_unique<OrderGenerator>(c);
            return val::object();
        });
    }

    val next() {
        return guarded([&] {
            if (!generator_) throw std::logic_error("the generator isn't set up yet");
            const OrderGenerator::Event e = generator_->next();
            val o = val::object();
            o.set("type", std::string(e.type == OrderGenerator::EventType::Add ? "add" : "cancel"));
            o.set("id", num(e.order_id));
            o.set("side", std::string(side_name(e.side)));
            o.set("price", num(e.price));
            o.set("quantity", num(e.quantity));
            o.set("account", e.account);
            o.set("time", num(e.timestamp_ns));
            return o;
        });
    }

private:
    std::unique_ptr<OrderGenerator> generator_;
};

// ---- LOBSTER replay ----------------------------------------------------

val stats_val(const lobster::ReplayStats& s) {
    val o = val::object();
    o.set("messages", num(s.messages));
    val by_type = val::array();
    for (std::uint64_t n : s.by_type) by_type.call<void>("push", num(n));
    o.set("byType", by_type);
    o.set("rowsScored", num(s.rows_scored));
    o.set("rowsAgreed", num(s.rows_agreed));
    o.set("rowsTopAgreed", num(s.rows_top_agreed));
    o.set("executionsAgreed", num(s.executions_agreed));
    o.set("executionsWrong", num(s.executions_wrong));
    o.set("executionsUnverifiable", num(s.executions_unverifiable));
    o.set("executionsAfterResync", num(s.executions_after_resync));
    o.set("executionsUnobservable", num(s.executions_unobservable));
    o.set("executionsContradicted", num(s.executions_contradicted));
    o.set("executionsStale", num(s.executions_stale));
    o.set("executionsRejected", num(s.executions_rejected));
    o.set("executionsInFirstMessage", num(s.executions_in_first_message));
    o.set("venueRejects", num(s.venue_rejects));
    o.set("inconsistent", num(s.inconsistent));
    o.set("levelsResynced", num(s.levels_resynced));
    o.set("resyncAdded", num(s.resync_added));
    o.set("resyncTrimmed", num(s.resync_trimmed));
    o.set("resyncSwapped", num(s.resync_swapped));
    o.set("resyncRestored", num(s.resync_restored));
    o.set("rowsRepaired", num(s.rows_repaired));
    o.set("firstDivergentLine", s.first_divergent_line ? num(static_cast<std::uint64_t>(*s.first_divergent_line)) : val::null());
    o.set("fullyAgreed", lobster::fully_agreed(s));
    return o;
}

lobster::ReplayConfig replay_config(const val& config) {
    lobster::ReplayConfig c;
    if (is_object(config)) {
        if (config["repair"].isTrue()) c.repair = true;
        if (config["complete"].isTrue()) c.complete = true;
    }
    return c;
}

val report_val(std::uint64_t hash, std::size_t levels, const lobster::ReplayStats& stats) {
    val o = val::object();
    o.set("hash", val(hash)); // BigInt
    o.set("hashHex", hex(hash));
    o.set("levels", num(static_cast<std::uint64_t>(levels)));
    o.set("stats", stats_val(stats));
    return o;
}

// The whole file pair in one call: lobster::replay itself.
val replay(val messages, val orderbook, val config) {
    return guarded([&] {
        std::istringstream m(to_string(messages, "messages"));
        std::istringstream b(to_string(orderbook, "orderbook"));
        const lobster::ReplayReport r = lobster::replay(m, b, replay_config(config));
        return report_val(r.hash, r.levels, r.stats);
    });
}

// The same replay a few messages at a time, so the page can show it
// running. Follows lobster::replay step for step: the first pair
// initialises, each later pair is applied, and finish() runs once.
class ReplayRun {
public:
    val init(val messages, val orderbook, val config) {
        return guarded([&] {
            messages_ = std::make_unique<std::istringstream>(to_string(messages, "messages"));
            orderbook_ = std::make_unique<std::istringstream>(to_string(orderbook, "orderbook"));
            message_reader_ = std::make_unique<lobster::MessageReader>(*messages_);
            book_reader_ = std::make_unique<lobster::BookReader>(*orderbook_);
            replayer_ = std::make_unique<lobster::Replayer>(replay_config(config));
            done_ = false;
            if (!next_pair()) throw lobster::ReplayError(0, "empty files");
            replayer_->initialise(message_, row_, book_reader_->levels(), message_reader_->line());
            return progress();
        });
    }

    val step(val count) {
        return guarded([&] {
            if (!replayer_) throw std::logic_error("the replay isn't set up yet");
            std::uint64_t n = to_u64(count, "count");
            while (!done_ && n-- > 0) {
                if (next_pair()) {
                    replayer_->apply(message_, row_, message_reader_->line());
                } else {
                    hash_ = replayer_->finish();
                    done_ = true;
                }
            }
            return progress();
        });
    }

private:
    std::unique_ptr<std::istringstream> messages_;
    std::unique_ptr<std::istringstream> orderbook_;
    std::unique_ptr<lobster::MessageReader> message_reader_;
    std::unique_ptr<lobster::BookReader> book_reader_;
    std::unique_ptr<lobster::Replayer> replayer_;
    lobster::Message message_;
    lobster::BookRow row_;
    std::uint64_t hash_ = 0;
    bool done_ = false;

    bool next_pair() {
        const bool has_message = message_reader_->next(message_);
        const bool has_row = book_reader_->next(row_);
        if (has_message != has_row) {
            const std::size_t line = std::max(message_reader_->line(), book_reader_->line());
            throw lobster::ReplayError(line, has_message ? "orderbook file ends before the message file"
                                                         : "message file ends before the orderbook file");
        }
        return has_message;
    }

    val progress() {
        val o = done_ ? report_val(hash_, book_reader_->levels(), replayer_->stats()) : val::object();
        if (!done_) o.set("stats", stats_val(replayer_->stats()));
        o.set("done", done_);
        o.set("line", num(static_cast<std::uint64_t>(message_reader_->line())));
        return o;
    }
};

} // namespace

EMSCRIPTEN_BINDINGS(fulcrum) {
    using namespace emscripten;
    class_<Engine>("Engine")
        .constructor<>()
        .function("init", &Engine::init)
        .function("registerAccount", &Engine::register_account)
        .function("submit", &Engine::submit)
        .function("cancel", &Engine::cancel)
        .function("reduce", &Engine::reduce)
        .function("replace", &Engine::replace)
        .function("kill", &Engine::kill)
        .function("killAll", &Engine::kill_all)
        .function("state", &Engine::state)
        .function("queue", &Engine::queue)
        .function("order", &Engine::order)
        .function("account", &Engine::account);
    class_<Generator>("Generator")
        .constructor<>()
        .function("init", &Generator::init)
        .function("next", &Generator::next);
    class_<ReplayRun>("ReplayRun")
        .constructor<>()
        .function("init", &ReplayRun::init)
        .function("step", &ReplayRun::step);
    function("replay", &replay);
}
