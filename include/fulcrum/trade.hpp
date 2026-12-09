#pragma once

#include "fulcrum/types.hpp"

namespace fulcrum {

// A single execution produced by MatchingEngine. One incoming order can
// produce several trades if it walks through multiple resting orders or
// price levels before it's fully filled (or runs out of crossing liquidity).
struct Trade {
    SequenceNumber seq;
    OrderId buy_order_id;
    OrderId sell_order_id;
    AccountId buy_account;
    AccountId sell_account;
    OrderId aggressor_order_id; // whichever side crossed the spread — the "taker"
    Price price;                 // always the resting (passive/"maker") order's price
    Quantity quantity;
};

} // namespace fulcrum
