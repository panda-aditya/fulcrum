#include "fulcrum/position_keeper.hpp"

#include "fulcrum/checked_math.hpp"

#include <algorithm>
#include <stdexcept>

namespace fulcrum {

namespace {

std::int64_t signed_quantity(Side side, Quantity quantity) {
    const std::int64_t q = checked::to_signed(quantity);
    return side == Side::Buy ? q : checked::neg(q);
}

} // namespace

void PositionKeeper::apply(const Trade& trade) {
    if (trade.buy_account == trade.sell_account) {
        throw std::invalid_argument("PositionKeeper::apply: buyer and seller are the same account");
    }
    if (trade.quantity == 0) {
        throw std::invalid_argument("PositionKeeper::apply: quantity must be positive");
    }

    const std::int64_t q = checked::to_signed(trade.quantity);
    const Account* buyer = find(trade.buy_account);
    const Account* seller = find(trade.sell_account);

    // Compute both sides before touching either, so an overflow on the
    // second account can't leave the first one updated on its own.
    const Account next_buyer = after_fill(buyer ? *buyer : Account{}, q, trade.price);
    const Account next_seller = after_fill(seller ? *seller : Account{}, checked::neg(q), trade.price);

    accounts_[trade.buy_account] = next_buyer;
    accounts_[trade.sell_account] = next_seller;
}

void PositionKeeper::apply_fill(AccountId account, Side side, Price price, Quantity quantity) {
    if (quantity == 0) {
        throw std::invalid_argument("PositionKeeper::apply_fill: quantity must be positive");
    }
    const Account* current = find(account);
    const Account next = after_fill(current ? *current : Account{}, signed_quantity(side, quantity), price);
    accounts_[account] = next;
}

namespace {

// INT64_MIN has no positive counterpart, so a position there couldn't be
// reduced (|position| doesn't fit). Refused before anything is stored.
void refuse_int64_min(std::int64_t position) {
    if (position == checked::kMin) {
        throw std::overflow_error("PositionKeeper: position outside ±int64 max");
    }
}

} // namespace

PositionKeeper::Account PositionKeeper::after_fill(const Account& current, std::int64_t d, Price price) {
    Account next = current;

    // Flat, or adding in the same direction: just grow the position.
    if (current.position == 0 || (current.position > 0) == (d > 0)) {
        next.position = checked::add(current.position, d);
        next.cost_basis = checked::add(current.cost_basis, checked::mul(d, price));
        refuse_int64_min(next.position);
        return next;
    }

    // Reducing, closing or flipping.
    const std::int64_t s = current.position > 0 ? 1 : -1;
    const std::int64_t open = checked::mul(s, current.position); // |position|
    const std::int64_t incoming = checked::mul(-s, d);           // |d|, since d has the opposite sign
    const std::int64_t closed = std::min(open, incoming);

    const std::int64_t removed = (closed == open)
        ? current.cost_basis
        : checked::mul_div(current.cost_basis, closed, open);
    const std::int64_t proceeds = checked::mul(checked::mul(s, closed), price);

    next.realized = checked::add(current.realized, checked::sub(proceeds, removed));
    next.cost_basis = checked::sub(current.cost_basis, removed);
    next.position = checked::sub(current.position, checked::mul(s, closed));

    const std::int64_t reopened = incoming - closed; // > 0 only when the fill crosses zero
    if (reopened > 0) {
        // Flat at this point, with no basis left: open the rest at `price`.
        const std::int64_t new_position = checked::mul(-s, reopened);
        next.position = new_position;
        next.cost_basis = checked::mul(new_position, price);
    }
    refuse_int64_min(next.position);
    return next;
}

std::vector<AccountId> PositionKeeper::accounts() const {
    std::vector<AccountId> ids;
    ids.reserve(accounts_.size());
    for (const auto& [id, account] : accounts_) ids.push_back(id);
    return ids;
}

const PositionKeeper::Account* PositionKeeper::find(AccountId account) const {
    auto it = accounts_.find(account);
    return it == accounts_.end() ? nullptr : &it->second;
}

std::int64_t PositionKeeper::position(AccountId account) const {
    const Account* a = find(account);
    return a ? a->position : 0;
}

std::int64_t PositionKeeper::cost_basis(AccountId account) const {
    const Account* a = find(account);
    return a ? a->cost_basis : 0;
}

std::int64_t PositionKeeper::realized_pnl(AccountId account) const {
    const Account* a = find(account);
    return a ? a->realized : 0;
}

std::int64_t PositionKeeper::unrealized_pnl(AccountId account, Price mark) const {
    const Account* a = find(account);
    if (!a) return 0;
    return checked::sub(checked::mul(a->position, mark), a->cost_basis);
}

std::int64_t PositionKeeper::total_pnl(AccountId account, Price mark) const {
    return checked::add(realized_pnl(account), unrealized_pnl(account, mark));
}

std::optional<double> PositionKeeper::average_cost(AccountId account) const {
    const Account* a = find(account);
    if (!a || a->position == 0) return std::nullopt;
    return static_cast<double>(a->cost_basis) / static_cast<double>(a->position);
}

} // namespace fulcrum
