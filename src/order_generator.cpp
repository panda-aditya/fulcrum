#include "fulcrum/order_generator.hpp"

#include "fulcrum/checked_math.hpp"

#include <cmath>

namespace fulcrum {

OrderGenerator::OrderGenerator(Config config)
    : config_(config),
      rng_(config.random_seed),
      interarrival_dist_(1.0 / config.mean_interarrival_seconds),
      price_offset_dist_(-config.price_band, config.price_band),
      quantity_dist_(config.min_quantity, config.max_quantity),
      side_dist_(0.5),
      cancel_dist_(config.cancel_probability),
      account_rng_(config.random_seed ^ 0x9E3779B97F4A7C15ULL),
      account_dist_(1, config.account_count == 0 ? 1 : config.account_count) {}

OrderGenerator::Event OrderGenerator::next() {
    const double interarrival = interarrival_dist_(rng_);
    // Accumulated as an integer so it is exactly non-decreasing. Both the
    // conversion and the running sum are checked: a wrapped clock would
    // break that guarantee.
    const double step_ns = interarrival * 1e9;
    if (!(step_ns < 9223372036854775808.0)) { // 2^63
        throw std::overflow_error("OrderGenerator: interarrival too large for a nanosecond timestamp");
    }
    const Timestamp next_ns = checked::add(current_time_ns_, static_cast<Timestamp>(std::llround(step_ns)));
    current_time_ += interarrival;
    current_time_ns_ = next_ns;

    const bool want_cancel = cancel_dist_(rng_) && !live_orders_.empty();

    if (want_cancel) {
        std::uniform_int_distribution<std::size_t> pick(0, live_orders_.size() - 1);
        const std::size_t index = pick(rng_);
        const auto [id, owner] = live_orders_[index];

        // Swap-and-pop: O(1) removal, order doesn't matter for this vector.
        live_orders_[index] = live_orders_.back();
        live_orders_.pop_back();

        return Event{EventType::Cancel, current_time_, id, Side::Buy, 0, 0, owner, current_time_ns_};
    }

    const OrderId id = next_order_id_++;
    const Side side = side_dist_(rng_) ? Side::Buy : Side::Sell;
    const Price price = config_.start_mid_price + price_offset_dist_(rng_);
    const Quantity quantity = quantity_dist_(rng_);

    const AccountId account = account_dist_(account_rng_);

    live_orders_.emplace_back(id, account);

    return Event{EventType::Add, current_time_, id, side, price, quantity, account, current_time_ns_};
}

} // namespace fulcrum
