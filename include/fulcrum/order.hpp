#pragma once

#include "fulcrum/types.hpp"

namespace fulcrum {

struct Order {
    OrderId id;
    AccountId account;
    Side side;
    Price price;
    Quantity quantity;   // remaining resting quantity
    SequenceNumber seq;  // assigned at insertion; lower seq = earlier at this price
};

} // namespace fulcrum
