#pragma once

// A running FNV-1a hash over everything a replay produces. Golden tests use
// it to pin behaviour (the same input must give the same hash before and
// after any internal change), and the benchmark harness uses it to prove
// that two runs did identical work. Every variable-length list is prefixed
// with its length, so two different splits of the same values can't
// collide. Header-only, so tests can use it without the bench library.

#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_book.hpp"
#include "fulcrum/position_keeper.hpp"
#include "fulcrum/venue.hpp"

#include <cstdint>
#include <vector>

namespace fulcrum::replay {

class ReplayHash {
public:
    void mix(std::uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            hash_ ^= (v >> (8 * i)) & 0xff;
            hash_ *= 1099511628211ULL;
        }
    }
    void mix_signed(std::int64_t v) { mix(static_cast<std::uint64_t>(v)); }

    void trade(const Trade& t) {
        mix(t.seq);
        mix(t.buy_order_id);
        mix(t.sell_order_id);
        mix(t.buy_account);
        mix(t.sell_account);
        mix(t.aggressor_order_id);
        mix_signed(t.price);
        mix(t.quantity);
    }

    void trades(const std::vector<Trade>& ts) {
        mix(ts.size());
        for (const Trade& t : ts) trade(t);
    }

    void self_trade_cancels(const std::vector<MatchingEngine::SelfTradeCancel>& cs) {
        mix(cs.size());
        for (const auto& c : cs) {
            mix(c.order_id);
            mix(c.quantity);
        }
    }

    void order_ids(const std::vector<OrderId>& ids) {
        mix(ids.size());
        for (OrderId id : ids) mix(id);
    }

    void engine_result(const MatchingEngine::NewOrderResult& r) {
        mix(r.rejected ? 1 : 0);
        trades(r.trades);
        mix(r.resting_quantity);
        self_trade_cancels(r.self_trade_cancelled);
        mix(r.aggressor_cancelled_quantity);
    }

    void venue_result(const Venue::Result& r) {
        mix(static_cast<std::uint64_t>(r.status));
        mix(r.reject_reason ? static_cast<std::uint64_t>(*r.reject_reason) + 1 : 0);
        trades(r.trades);
        mix(r.resting_quantity);
        self_trade_cancels(r.self_trade_cancelled);
        mix(r.aggressor_cancelled_quantity);
        mix(r.killed_accounts.size());
        for (AccountId a : r.killed_accounts) mix(a);
        order_ids(r.kill_cancelled);
    }

    // Every resting order, in arrival order, with all of its fields.
    void book(const OrderBook& b) {
        const auto resting = b.resting_orders();
        mix(resting.size());
        for (const Order& o : resting) {
            mix(o.id);
            mix(o.account);
            mix(static_cast<std::uint64_t>(o.side));
            mix_signed(o.price);
            mix(o.quantity);
            mix(o.seq);
        }
    }

    // Every account the keeper knows, in ascending id order.
    void ledger(const PositionKeeper& p) {
        const auto ids = p.accounts();
        mix(ids.size());
        for (AccountId a : ids) {
            mix(a);
            mix_signed(p.position(a));
            mix_signed(p.cost_basis(a));
            mix_signed(p.realized_pnl(a));
        }
    }

    std::uint64_t value() const { return hash_; }

private:
    std::uint64_t hash_ = 14695981039346656037ULL;
};

} // namespace fulcrum::replay
