#pragma once

#include "fulcrum/trade.hpp"
#include "fulcrum/types.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace fulcrum {

// Tracks each account's position and P&L from fills, using the average
// cost method, entirely in integers.
//
// Units: positions are signed quantities (long > 0, short < 0). Money is
// in tick·quantity units — price ticks times quantity — so convert with
// the instrument's tick size and lot size only at the display layer.
//
// Per account it keeps:
//   position    — signed quantity
//   cost_basis  — Σ signed quantity × price of the open position
//   realized    — P&L locked in by closing trades
//
// Opening or adding to a position adds `signed_qty × price` to the cost
// basis. Closing `c` of a position `P` at price `p` removes the closed
// share of the basis, `cost_basis × c / |P|` truncated toward zero, and
// books `sign(P) × c × p − removed` as realized P&L. Going flat removes
// the whole basis, so any rounding stays inside the open position and
// disappears when it closes. A fill that crosses zero closes the old
// position and opens the rest at the fill price.
//
// The result is exact where it matters:
//   realized + unrealized(mark) == cash + position × mark
// for every account and mark, where cash = −Σ signed_qty × price.
//
// Not tied to MatchingEngine or the book: apply_fill takes one-sided
// fills from anywhere (a broker's fills, say), so the same keeper can sit
// behind an external venue.
//
// Every operation is all-or-nothing: if any intermediate value would
// overflow int64, or a position would leave ±int64 max (INT64_MIN itself
// is refused, since |INT64_MIN| doesn't fit), it throws
// std::overflow_error and no account changes.
class PositionKeeper {
public:
    // Applies both sides of a trade. Throws std::invalid_argument if the
    // buyer and seller are the same account (self-trade prevention makes
    // that impossible, so reaching it means a bug upstream) or the
    // quantity is zero.
    void apply(const Trade& trade);

    // Applies a one-sided fill to `account`. Throws std::invalid_argument
    // if `quantity` is zero.
    void apply_fill(AccountId account, Side side, Price price, Quantity quantity);

    // Accounts that have ever had a fill, in ascending id order.
    std::vector<AccountId> accounts() const;

    // All of these return 0 (or nullopt) for an account with no fills.
    std::int64_t position(AccountId account) const;
    std::int64_t cost_basis(AccountId account) const;
    std::int64_t realized_pnl(AccountId account) const;
    std::int64_t unrealized_pnl(AccountId account, Price mark) const; // position × mark − cost_basis
    std::int64_t total_pnl(AccountId account, Price mark) const;      // realized + unrealized

    // cost_basis / position, for display only — never used in a
    // calculation. nullopt when flat.
    std::optional<double> average_cost(AccountId account) const;

private:
    struct Account {
        std::int64_t position = 0;
        std::int64_t cost_basis = 0;
        std::int64_t realized = 0;
    };

    // Ordered, so accounts() and any later revaluation loop run in a
    // deterministic order.
    std::map<AccountId, Account> accounts_;

    const Account* find(AccountId account) const;
    static Account after_fill(const Account& current, std::int64_t signed_quantity, Price price);
};

} // namespace fulcrum
