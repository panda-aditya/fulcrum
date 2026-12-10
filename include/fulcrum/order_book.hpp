#pragma once

#include "fulcrum/order.hpp"

#include <list>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fulcrum {

// A price-time priority limit order book for a single instrument.
//
// This is a data structure, not a trading venue: it does not match orders
// against each other on its own. It will happily hold a "crossed" book
// (best bid >= best ask) if you insert crossing orders — resolving that
// is MatchingEngine's job, kept deliberately separate. See README.md.
class OrderBook {
public:
    explicit OrderBook(std::string symbol);

    // Not copyable: every resting order stores an iterator into its price
    // level's list, and a copy's iterators would still point into the
    // original. Moving keeps them valid (the lists' nodes don't move).
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&) noexcept = default;
    OrderBook& operator=(OrderBook&&) noexcept = default;

    // --- Mutators ---

    // Adds a new resting limit order owned by `account`. Throws
    // std::invalid_argument if `id` already exists on this book, or if
    // `quantity` is zero, and std::overflow_error if the account's open
    // quantity on that side would exceed the Quantity range. Nothing
    // changes when it throws, std::bad_alloc included.
    void add_order(OrderId id, AccountId account, Side side, Price price, Quantity quantity);

    // Removes a resting order entirely. Throws std::invalid_argument if
    // `id` is not on this book.
    void cancel_order(OrderId id);

    // Changes price and/or quantity of a resting order.
    //
    // Same price + quantity decrease (or equal): keeps time priority —
    // matches real exchange behavior, since shrinking your order doesn't
    // let you cut the queue.
    // Any price change, or a quantity increase: loses time priority
    // (moved to the back of the relevant level with a new sequence number).
    //
    // Throws std::invalid_argument if `id` is not on this book, or if
    // `new_quantity` is zero, and std::overflow_error if the account's open
    // quantity would exceed the Quantity range. Nothing changes when it
    // throws, std::bad_alloc included.
    void modify_order(OrderId id, Price new_price, Quantity new_quantity);

    // Reduces the resting quantity of an order by `fill_quantity` — e.g.
    // to represent a partial fill applied by a matching engine. If the
    // remaining quantity reaches zero, the order is removed from the book.
    // Throws std::invalid_argument if `id` is not found, or if
    // `fill_quantity` is zero or exceeds the order's resting quantity.
    void reduce_quantity(OrderId id, Quantity fill_quantity);

    // --- Queries ---

    const std::string& symbol() const { return symbol_; }

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    std::optional<Price> spread() const;      // best_ask - best_bid
    std::optional<double> mid_price() const;  // (best_bid + best_ask) / 2

    // Total resting quantity at an exact price. 0 if nothing rests there.
    Quantity depth_at(Side side, Price price) const;

    // Total resting quantity across every price level on one side.
    Quantity total_depth(Side side) const;

    // Total resting quantity `account` has on `side`, across all price
    // levels. O(1): kept up to date by every mutator, so risk checks can
    // read an account's open exposure without walking the book.
    Quantity open_quantity(AccountId account, Side side) const;

    // Whether `account`'s open quantity on `side`, less `release` (part of
    // what is open now) plus `add`, still fits in a Quantity.
    bool open_quantity_fits(AccountId account, Side side, Quantity add, Quantity release = 0) const;

    std::size_t order_count() const { return orders_.size(); }
    bool contains(OrderId id) const;
    const Order& get_order(OrderId id) const; // throws if not found

    // Order IDs resting at `price`, in time priority (front = earliest).
    std::vector<OrderId> orders_at(Side side, Price price) const;

    // The order at the front of `price`'s time-priority queue on `side` —
    // the next one that would be matched there. std::nullopt if nothing
    // rests at that price. Used by MatchingEngine's hot loop so it isn't
    // copying a whole level just to read its first element.
    std::optional<OrderId> front_at(Side side, Price price) const;

    // Calls `visit(const Order&)` for the resting orders on `side`, best
    // price first and in time priority within a price, until `visit`
    // returns false. Copies nothing, so a caller that needs only the front
    // of the book stops after the orders it looks at instead of paying for
    // the whole side. `visit` must not modify the book.
    template <class Visit>
    void for_each_order(Side side, Visit&& visit) const {
        auto walk = [&](const auto& levels) {
            for (const auto& [price, ids] : levels) {
                for (OrderId id : ids) {
                    // at(): a level never holds an id missing from orders_, but if
                    // it did, throw rather than read past the end.
                    if (!visit(orders_.at(id).order)) return;
                }
            }
        };
        if (side == Side::Buy) {
            walk(bids_);
        } else {
            walk(asks_);
        }
    }

    // Every resting order, in arrival (sequence) order. O(n log n): for
    // mass cancels and test invariants, not the hot path. Sorted by seq so
    // the result never depends on hash-map iteration order.
    std::vector<Order> resting_orders() const;

    // `account`'s resting order ids, in arrival (sequence) order.
    std::vector<OrderId> orders_of(AccountId account) const;

    // Up to `max_levels` price levels, best first, as (price, total qty).
    std::vector<std::pair<Price, Quantity>> bid_levels(std::size_t max_levels = 10) const;
    std::vector<std::pair<Price, Quantity>> ask_levels(std::size_t max_levels = 10) const;

private:
    struct OrderLocation {
        Order order;
        std::list<OrderId>::iterator list_it;
    };

    // Bids sorted best-first (highest price first); asks sorted best-first
    // (lowest price first). These are genuinely different C++ types because
    // of the comparator template argument, which is why several methods
    // below branch on `side` rather than sharing one generic code path.
    std::map<Price, std::list<OrderId>, std::greater<Price>> bids_;
    std::map<Price, std::list<OrderId>> asks_;
    std::unordered_map<OrderId, OrderLocation> orders_;

    // Resting quantity per account and side. An entry is erased once both
    // sides reach zero, so the map only holds accounts with open orders.
    // Only ever looked up by key, never iterated, so its unspecified
    // iteration order can't leak into any result.
    struct OpenQuantity {
        Quantity buy = 0;
        Quantity sell = 0;
    };
    std::unordered_map<AccountId, OpenQuantity> open_quantity_;

    std::string symbol_;
    SequenceNumber next_seq_ = 0;

    void remove_from_level(Side side, Price price, std::list<OrderId>::iterator it);
    Quantity sum_quantity(const std::list<OrderId>& ids) const;
    void remove_open_quantity(AccountId account, Side side, Quantity quantity);
};

} // namespace fulcrum
