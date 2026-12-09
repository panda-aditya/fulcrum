#pragma once

#include "fulcrum/types.hpp"

#include <cstdint>
#include <random>
#include <utility>
#include <vector>

namespace fulcrum {

// Produces a synthetic, seeded stream of Add/Cancel events for stress
// testing and, in later phases, latency benchmarking. Deterministic: the
// same seed always produces the same sequence of events, which is what
// lets you replay a "session" and compare results run to run.
class OrderGenerator {
public:
    struct Config {
        Price start_mid_price = 10000;     // integer ticks
        Price price_band = 50;             // generated prices fall within +/- this many ticks of mid
        Quantity min_quantity = 1;
        Quantity max_quantity = 100;
        double mean_interarrival_seconds = 0.001; // Poisson arrival rate = 1 / this
        double cancel_probability = 0.3;   // chance the next event cancels a live order instead of adding one
        std::uint64_t random_seed = 42;
        // Adds are spread over accounts 1..account_count. Drawn from a
        // separate stream seeded from random_seed, so changing this never
        // changes the rest of the sequence for a given seed.
        std::uint32_t account_count = 1;
    };

    enum class EventType { Add, Cancel };

    struct Event {
        EventType type;
        double timestamp_seconds;   // simulated time since generator construction
        OrderId order_id;
        Side side;                  // meaningful for Add only
        Price price;                // meaningful for Add only
        Quantity quantity;          // meaningful for Add only
        AccountId account;          // the order's owner (for a Cancel: the owner of the order it cancels)
        Timestamp timestamp_ns;     // the same simulated time as an integer count of nanoseconds
    };

    explicit OrderGenerator(Config config);

    // Produces the next event in the deterministic sequence. Cancel
    // events always reference an order emitted by a prior Add that
    // hasn't been cancelled yet by this generator. If no orders are
    // currently live, an Add is generated regardless of the coin flip.
    Event next();

    std::size_t live_order_count() const { return live_orders_.size(); }

private:
    Config config_;
    std::mt19937_64 rng_;
    std::exponential_distribution<double> interarrival_dist_;
    std::uniform_int_distribution<std::int64_t> price_offset_dist_;
    std::uniform_int_distribution<std::uint64_t> quantity_dist_;
    std::bernoulli_distribution side_dist_;
    std::bernoulli_distribution cancel_dist_;
    std::mt19937_64 account_rng_;
    std::uniform_int_distribution<std::uint32_t> account_dist_;

    OrderId next_order_id_ = 1;
    double current_time_ = 0.0;
    Timestamp current_time_ns_ = 0;
    std::vector<std::pair<OrderId, AccountId>> live_orders_;
};

} // namespace fulcrum
