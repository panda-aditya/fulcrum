#include "fulcrum/order_generator.hpp"

namespace fulcrum {

OrderGenerator::OrderGenerator(Config config)
    : config_(config),
      rng_(config.random_seed),
      interarrival_dist_(1.0 / config.mean_interarrival_seconds),
      price_offset_dist_(-config.price_band, config.price_band),
      quantity_dist_(config.min_quantity, config.max_quantity),
      side_dist_(0.5),
      cancel_dist_(config.cancel_probability) {}

OrderGenerator::Event OrderGenerator::next() {
    current_time_ += interarrival_dist_(rng_);

    const bool want_cancel = cancel_dist_(rng_) && !live_orders_.empty();

    if (want_cancel) {
        std::uniform_int_distribution<std::size_t> pick(0, live_orders_.size() - 1);
        const std::size_t index = pick(rng_);
        const OrderId id = live_orders_[index];

        // Swap-and-pop: O(1) removal, order doesn't matter for this vector.
        live_orders_[index] = live_orders_.back();
        live_orders_.pop_back();

        return Event{EventType::Cancel, current_time_, id, Side::Buy, 0, 0};
    }

    const OrderId id = next_order_id_++;
    const Side side = side_dist_(rng_) ? Side::Buy : Side::Sell;
    const Price price = config_.start_mid_price + price_offset_dist_(rng_);
    const Quantity quantity = quantity_dist_(rng_);

    live_orders_.push_back(id);

    return Event{EventType::Add, current_time_, id, side, price, quantity};
}

} // namespace fulcrum
