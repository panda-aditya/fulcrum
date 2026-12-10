#pragma once

#include "fulcrum/venue.hpp"

#include <functional>
#include <optional>
#include <vector>

// Internal to the LOBSTER replayer; in its own header so it can be tested
// against real venue results.
namespace fulcrum::lobster::detail {

// An order a venue result took off the book. `early`: the venue removed it
// before the feed said so, so later feed events for it are stale.
struct Gone {
    OrderId id;
    bool early;
    std::optional<Quantity> quantity; // what left with it, when known
};

// Every resting order a result removed: self-trade cancels and kill-switch
// cancels first (always early), then filled orders once each, ascending id,
// with the total filled from them. A filled order left early unless it is
// `expected` or `named_all` says the feed's messages named at least what
// was filled from it.
std::vector<Gone> orders_gone(const Venue::Result& result, std::optional<OrderId> expected,
                              const std::function<bool(OrderId)>& named_all);

} // namespace fulcrum::lobster::detail
