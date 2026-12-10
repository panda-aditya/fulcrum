#include "fulcrum/broker/smoke_session.hpp"

#include "fulcrum/broker/decimal.hpp"
#include "fulcrum/broker/journal.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>

namespace fulcrum::broker {

namespace {

constexpr Price kCent = 100;
constexpr Price kDollar = decimal::kTicksPerDollar;

const char* state_name(BrokerAdapter::OrderState s) {
    switch (s) {
        case BrokerAdapter::OrderState::AwaitingOriginal: return "awaiting original";
        case BrokerAdapter::OrderState::Unknown: return "unknown";
        case BrokerAdapter::OrderState::Working: return "working";
        case BrokerAdapter::OrderState::Done: return "done";
        case BrokerAdapter::OrderState::Rejected: return "rejected";
        case BrokerAdapter::OrderState::NotSent: return "not sent";
    }
    return "?";
}

} // namespace

bool open_new_journal(const std::string& path, std::ofstream& out) {
    // Created exclusively ("x"): if two runs race for the same path, one
    // of them fails here instead of both writing to it.
    std::FILE* created = nullptr;
#ifdef _MSC_VER
    if (fopen_s(&created, path.c_str(), "wx") != 0) created = nullptr;
#else
    created = std::fopen(path.c_str(), "wx");
#endif
    if (!created) return false;
    std::fclose(created);
    out.open(path, std::ios::out | std::ios::app); // the empty file this run just made
    return static_cast<bool>(out);
}

std::string new_run_id(Timestamp now) {
    // 64 random bits: std::random_device gives 32 at a time.
    std::random_device random;
    const std::uint64_t bits = (std::uint64_t{random()} << 32) ^ std::uint64_t{random()};
    char suffix[17];
    std::snprintf(suffix, sizeof suffix, "%016llx", static_cast<unsigned long long>(bits));
    return std::to_string(now / 1'000'000'000) + "-" + suffix;
}

Price legal_price_at_or_below(Price price) {
    if (price >= kDollar) return price - price % kCent;
    return price;
}

SmokeReport run_smoke_session(AlpacaGateway& gateway, const SmokeOptions& options) {
    SmokeReport report;
    Timestamp t = options.start;
    const auto next = [&] { return t += 1'000'000; };
    const auto fail = [&](std::string why) {
        report.failure = std::move(why);
        return report;
    };

    if (options.quantity == 0 || options.quantity > 1'000) return fail("quantity must be 1..1000");
    if (options.offset_bps <= 0 || options.offset_bps >= 1'000) return fail("offset must be 1..999 bps");

    const auto quote = gateway.latest_quote(options.symbol);
    if (!quote) return fail("could not read the latest quote for " + options.symbol);
    if (quote->bid <= 0 || quote->ask <= quote->bid) return fail("the quote is crossed or empty");
    report.steps.push_back("quote " + decimal::format_price(quote->bid) + " / " + decimal::format_price(quote->ask));

    if (quote->ask > 1'000'000 * kDollar) return fail("the quote is out of range");

    AdapterConfig config;
    config.symbol = options.symbol;
    config.client_id_prefix = options.client_id_prefix;
    config.max_abs_price = quote->ask * 10;
    const Price mid = quote->bid + (quote->ask - quote->bid) / 2;
    config.limits.max_order_quantity = options.quantity;
    config.limits.max_order_notional = config.max_abs_price * static_cast<std::int64_t>(options.quantity);
    config.limits.max_long = 2 * static_cast<std::int64_t>(options.quantity); // original + replacement
    config.limits.max_short = static_cast<std::int64_t>(options.quantity); // must be positive; it only buys
    config.limits.price_band_ticks = mid / 10;
    config.limits.max_orders_per_window = 10;
    config.limits.rate_window = std::numeric_limits<Timestamp>::max() / 2;
    config.limits.max_loss = config.limits.max_order_notional;

    Journal journal(options.journal_sink);
    BrokerAdapter adapter(config, gateway, &journal);
    if (!adapter.start(next())) return fail("start: " + adapter.start_failure());
    report.steps.push_back("broker shows " + options.symbol + " flat with no open orders");
    adapter.update_quote(quote->bid, quote->ask, next());

    const Price price = legal_price_at_or_below(quote->bid - (quote->bid * options.offset_bps + 9'999) / 10'000);
    const Price lower = legal_price_at_or_below(price >= kDollar ? price - kCent : price - 1);
    if (lower <= 0 || mid - lower > config.limits.price_band_ticks) {
        return fail("no price " + std::to_string(options.offset_bps) + " bps below the bid fits the band");
    }
    report.limit_price = price;

    const auto wait_for = [&](OrderId id, auto done) {
        for (int i = 0; i < options.max_polls; ++i) {
            const auto* order = adapter.find(id);
            if (order && done(*order)) return true;
            options.wait();
            adapter.poll(next());
        }
        const auto* order = adapter.find(id);
        return order && done(*order);
    };

    const auto placed = adapter.submit(1, Side::Buy, OrderType::Limit, price, options.quantity, TimeInForce::GTC,
                                       next());
    using Status = BrokerAdapter::SubmitOutcome::Status;
    if (placed.status != Status::Sent && placed.status != Status::Ambiguous) {
        return fail("submit was not sent: " + placed.broker_message);
    }
    if (!wait_for(1, [](const auto& o) { return o.state != BrokerAdapter::OrderState::Unknown; }) ||
        adapter.find(1)->state != BrokerAdapter::OrderState::Working) {
        return fail(std::string("order 1 is ") + state_name(adapter.find(1)->state));
    }
    report.steps.push_back("buy " + std::to_string(options.quantity) + " @ " + decimal::format_price(price) +
                           " working as " + adapter.find(1)->broker_order_id);

    const auto replaced = adapter.replace(1, 2, lower, options.quantity, next());
    if (replaced.status != Status::Queued) return fail("replace was refused");
    const auto settled = [](const BrokerAdapter::TrackedOrder& o) {
        return o.state != BrokerAdapter::OrderState::AwaitingOriginal &&
               o.state != BrokerAdapter::OrderState::Unknown;
    };
    if (!wait_for(2, settled) || adapter.find(2)->state != BrokerAdapter::OrderState::Working) {
        const auto* original = adapter.find(1);
        if (original->booked > 0) {
            report.final_state = adapter.state();
            return fail("the original order filled " + std::to_string(original->booked) +
                        " before the replace; check the paper account");
        }
        return fail(std::string("the replacement is ") + state_name(adapter.find(2)->state));
    }
    report.steps.push_back(std::string("replaced with @ ") + decimal::format_price(lower) + ": working as " +
                           adapter.find(2)->broker_order_id);

    adapter.cancel(2, next());
    if (!wait_for(2, [](const auto& o) { return o.state == BrokerAdapter::OrderState::Done; }) ||
        adapter.find(2)->broker_status != BrokerOrderStatus::Canceled) {
        return fail(std::string("the cancel did not complete: the replacement is ") +
                    state_name(adapter.find(2)->state));
    }
    report.steps.push_back("canceled");
    adapter.poll(next());
    report.final_state = adapter.state();
    if (report.final_state.fills_applied != 0 || !report.final_state.unbooked_fills.empty() ||
        !report.final_state.unexplained_fills.empty()) {
        return fail("orders filled during the session; check the paper account");
    }
    if (report.final_state.halted || report.final_state.fills_behind || report.final_state.kill_switch) {
        return fail("the session ended halted, behind on fills, or with the kill switch on");
    }
    report.steps.push_back("position " + std::to_string(report.final_state.position) + " after " +
                           std::to_string(report.final_state.fills_applied) + " fills");

    // Rebuild from the journal alone and compare.
    try {
        ReplayGateway replay_gateway(journal.entries());
        BrokerAdapter replayed(config, replay_gateway);
        replay_inputs(journal.entries(), replayed, replay_gateway);
        report.replay_matches = replayed.state() == report.final_state;
    } catch (const std::exception& e) {
        return fail(std::string("journal replay failed: ") + e.what());
    }
    if (!report.replay_matches) return fail("the journal replay reached a different state");
    report.steps.push_back("journal replay matches (" + std::to_string(journal.entries().size()) + " entries)");
    report.ok = true;
    return report;
}

} // namespace fulcrum::broker
