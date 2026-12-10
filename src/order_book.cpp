#include "fulcrum/order_book.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace fulcrum {

OrderBook::OrderBook(std::string symbol) : symbol_(std::move(symbol)) {}

void OrderBook::add_order(OrderId id, AccountId account, Side side, Price price, Quantity quantity) {
    if (quantity == 0) {
        throw std::invalid_argument("OrderBook::add_order: quantity must be positive");
    }
    if (orders_.find(id) != orders_.end()) {
        throw std::invalid_argument("OrderBook::add_order: duplicate order id");
    }
    if (!open_quantity_fits(account, side, quantity)) {
        throw std::overflow_error("OrderBook::add_order: account open quantity would overflow");
    }

    // Strong guarantee: every step that can allocate, and so throw, runs
    // before anything is committed, and is undone if a later one throws.
    // The open quantity and the sequence counter are committed last, by
    // steps that cannot throw.
    const SequenceNumber seq = next_seq_;
    std::list<OrderId> node{id}; // the level's list node, allocated up front
    auto [open_it, new_account] = open_quantity_.try_emplace(account);
    try {
        auto rest = [&](auto& levels) {
            auto [level_it, new_level] = levels.try_emplace(price);
            try {
                orders_.emplace(id, OrderLocation{Order{id, account, side, price, quantity, seq}, node.begin()});
            } catch (...) {
                if (new_level) levels.erase(level_it);
                throw;
            }
            // splice() moves the node without allocating, and node.begin()
            // stays valid, now pointing into the level.
            level_it->second.splice(level_it->second.end(), node);
        };
        if (side == Side::Buy) {
            rest(bids_);
        } else {
            rest(asks_);
        }
    } catch (...) {
        if (new_account) open_quantity_.erase(open_it);
        throw;
    }
    (side == Side::Buy ? open_it->second.buy : open_it->second.sell) += quantity;
    next_seq_ = seq + 1;
}

void OrderBook::cancel_order(OrderId id) {
    auto it = orders_.find(id);
    if (it == orders_.end()) {
        throw std::invalid_argument("OrderBook::cancel_order: order id not found");
    }
    const Order order = it->second.order; // copy: about to erase the map entry
    remove_from_level(order.side, order.price, it->second.list_it);
    orders_.erase(it);
    // `order.quantity` is what's still resting. After reduce_quantity has
    // filled an order down to zero it's 0 here, so nothing is subtracted twice.
    remove_open_quantity(order.account, order.side, order.quantity);
}

void OrderBook::modify_order(OrderId id, Price new_price, Quantity new_quantity) {
    auto it = orders_.find(id);
    if (it == orders_.end()) {
        throw std::invalid_argument("OrderBook::modify_order: order id not found");
    }
    if (new_quantity == 0) {
        throw std::invalid_argument("OrderBook::modify_order: quantity must be positive");
    }

    const Order existing = it->second.order; // copy: cancel_order below erases this entry

    if (new_price == existing.price && new_quantity <= existing.quantity) {
        it->second.order.quantity = new_quantity;
        remove_open_quantity(existing.account, existing.side, existing.quantity - new_quantity);
        return;
    }

    // Checked before the cancel, so a refused modify keeps the order and
    // its queue position.
    if (!open_quantity_fits(existing.account, existing.side, new_quantity, existing.quantity)) {
        throw std::overflow_error("OrderBook::modify_order: account open quantity would overflow");
    }

    // Loses priority: the order moves to the back of the new price level with
    // a new sequence number. It keeps its entry in orders_, so the only
    // allocations are the new list node and perhaps a new level. Both happen
    // before the old position is given up, and nothing after them can throw,
    // so a failed modify leaves the order where it was.
    const SequenceNumber seq = next_seq_;
    std::list<OrderId> node{id};
    auto requeue = [&](auto& levels) {
        auto new_level_it = levels.try_emplace(new_price).first;
        auto& new_level = new_level_it->second;
        new_level.splice(new_level.end(), node);
        // Remove the old node only after the splice: when the price is
        // unchanged the old and new levels are the same, and it must not be
        // erased as empty in between.
        auto old_level_it = levels.find(existing.price);
        old_level_it->second.erase(it->second.list_it);
        if (old_level_it->second.empty()) levels.erase(old_level_it);
        it->second.list_it = std::prev(new_level.end());
    };
    if (existing.side == Side::Buy) {
        requeue(bids_);
    } else {
        requeue(asks_);
    }

    Order& order = it->second.order;
    order.price = new_price;
    order.quantity = new_quantity;
    order.seq = seq;
    // The account's entry exists (it holds existing.quantity), and
    // open_quantity_fits above ruled out underflow and overflow.
    OpenQuantity& open = open_quantity_.find(existing.account)->second;
    Quantity& side_open = existing.side == Side::Buy ? open.buy : open.sell;
    side_open = side_open - existing.quantity + new_quantity;
    next_seq_ = seq + 1;
}

void OrderBook::reduce_quantity(OrderId id, Quantity fill_quantity) {
    auto it = orders_.find(id);
    if (it == orders_.end()) {
        throw std::invalid_argument("OrderBook::reduce_quantity: order id not found");
    }
    if (fill_quantity == 0 || fill_quantity > it->second.order.quantity) {
        throw std::invalid_argument("OrderBook::reduce_quantity: invalid fill quantity");
    }

    it->second.order.quantity -= fill_quantity;
    remove_open_quantity(it->second.order.account, it->second.order.side, fill_quantity);
    if (it->second.order.quantity == 0) {
        cancel_order(id);
    }
}

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::optional<Price> OrderBook::spread() const {
    auto bid = best_bid();
    auto ask = best_ask();
    if (!bid || !ask) return std::nullopt;
    return *ask - *bid;
}

std::optional<double> OrderBook::mid_price() const {
    auto bid = best_bid();
    auto ask = best_ask();
    if (!bid || !ask) return std::nullopt;
    return (static_cast<double>(*bid) + static_cast<double>(*ask)) / 2.0;
}

Quantity OrderBook::depth_at(Side side, Price price) const {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        if (it == bids_.end()) return 0;
        return sum_quantity(it->second);
    }
    auto it = asks_.find(price);
    if (it == asks_.end()) return 0;
    return sum_quantity(it->second);
}

Quantity OrderBook::total_depth(Side side) const {
    Quantity total = 0;
    if (side == Side::Buy) {
        for (const auto& [price, ids] : bids_) total += sum_quantity(ids);
    } else {
        for (const auto& [price, ids] : asks_) total += sum_quantity(ids);
    }
    return total;
}

Quantity OrderBook::open_quantity(AccountId account, Side side) const {
    auto it = open_quantity_.find(account);
    if (it == open_quantity_.end()) return 0;
    return side == Side::Buy ? it->second.buy : it->second.sell;
}

bool OrderBook::contains(OrderId id) const {
    return orders_.find(id) != orders_.end();
}

const Order& OrderBook::get_order(OrderId id) const {
    auto it = orders_.find(id);
    if (it == orders_.end()) {
        throw std::invalid_argument("OrderBook::get_order: order id not found");
    }
    return it->second.order;
}

std::vector<OrderId> OrderBook::orders_at(Side side, Price price) const {
    std::vector<OrderId> result;
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        if (it != bids_.end()) result.assign(it->second.begin(), it->second.end());
    } else {
        auto it = asks_.find(price);
        if (it != asks_.end()) result.assign(it->second.begin(), it->second.end());
    }
    return result;
}

std::optional<OrderId> OrderBook::front_at(Side side, Price price) const {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        if (it == bids_.end() || it->second.empty()) return std::nullopt;
        return it->second.front();
    }
    auto it = asks_.find(price);
    if (it == asks_.end() || it->second.empty()) return std::nullopt;
    return it->second.front();
}

std::vector<Order> OrderBook::resting_orders() const {
    std::vector<Order> result;
    result.reserve(orders_.size());
    for (const auto& [id, location] : orders_) result.push_back(location.order);
    std::sort(result.begin(), result.end(), [](const Order& a, const Order& b) { return a.seq < b.seq; });
    return result;
}

std::vector<OrderId> OrderBook::orders_of(AccountId account) const {
    std::vector<OrderId> ids;
    for (const Order& order : resting_orders()) {
        if (order.account == account) ids.push_back(order.id);
    }
    return ids;
}

std::vector<std::pair<Price, Quantity>> OrderBook::bid_levels(std::size_t max_levels) const {
    std::vector<std::pair<Price, Quantity>> result;
    for (const auto& [price, ids] : bids_) {
        if (result.size() >= max_levels) break;
        result.emplace_back(price, sum_quantity(ids));
    }
    return result;
}

std::vector<std::pair<Price, Quantity>> OrderBook::ask_levels(std::size_t max_levels) const {
    std::vector<std::pair<Price, Quantity>> result;
    for (const auto& [price, ids] : asks_) {
        if (result.size() >= max_levels) break;
        result.emplace_back(price, sum_quantity(ids));
    }
    return result;
}

void OrderBook::remove_from_level(Side side, Price price, std::list<OrderId>::iterator it) {
    if (side == Side::Buy) {
        auto level_it = bids_.find(price);
        level_it->second.erase(it);
        if (level_it->second.empty()) bids_.erase(level_it);
    } else {
        auto level_it = asks_.find(price);
        level_it->second.erase(it);
        if (level_it->second.empty()) asks_.erase(level_it);
    }
}

Quantity OrderBook::sum_quantity(const std::list<OrderId>& ids) const {
    Quantity total = 0;
    for (OrderId id : ids) {
        total += orders_.at(id).order.quantity;
    }
    return total;
}

bool OrderBook::open_quantity_fits(AccountId account, Side side, Quantity add, Quantity release) const {
    const Quantity current = open_quantity(account, side);
    if (release > current) return false;
    return add <= std::numeric_limits<Quantity>::max() - (current - release);
}

void OrderBook::remove_open_quantity(AccountId account, Side side, Quantity quantity) {
    if (quantity == 0) return;
    auto it = open_quantity_.find(account);
    // Every caller removes quantity it previously added, so the entry must
    // exist and hold at least `quantity`; anything else is a bookkeeping bug.
    if (it == open_quantity_.end()) {
        throw std::logic_error("OrderBook: open quantity missing for account");
    }
    Quantity& open = (side == Side::Buy) ? it->second.buy : it->second.sell;
    if (open < quantity) {
        throw std::logic_error("OrderBook: open quantity would go negative");
    }
    open -= quantity;
    if (it->second.buy == 0 && it->second.sell == 0) {
        open_quantity_.erase(it);
    }
}

} // namespace fulcrum
