#pragma once

// A small in-memory broker for BrokerAdapter tests. It keeps orders by
// client_order_id, an activity feed of fills, and a log of every call, and
// has knobs for the failures the adapter must survive: answers that never
// arrive, fills published late, a feed that is down.

#include "fulcrum/broker/broker_gateway.hpp"

#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace fulcrum::broker::testing {

class FakeBroker : public BrokerGateway {
public:
    enum class SubmitMode {
        Accept,
        Reject,
        AcceptButLoseAnswer, // the order is live at the broker, the caller hears nothing
        LoseRequest,         // the order never arrives, the caller hears nothing
    };

    std::string symbol = "SPY";
    std::deque<SubmitMode> submit_modes; // consumed per submit; Accept when empty
    bool lookup_down = false;
    bool feed_down = false;
    bool baseline_down = false;
    bool cancel_down = false;
    bool cancel_refused = false;       // answers 422 but leaves the order live
    std::size_t page_size = 100;
    bool ignore_cursor = false;        // a buggy feed that resends from the start
    std::int64_t extra_position = 0;   // position the broker holds from outside the adapter
    std::size_t extra_open_orders = 0;
    std::string hidden_open_order;                // left out of the baseline's open orders
    std::string baseline_id_suffix;               // added to broker ids in the baseline's open orders
    std::function<void()> before_baseline;        // runs once, at the next baseline
    std::vector<std::string> log;

    struct Order {
        OrderReport report;
        Price limit_price = 0;
        TimeInForce time_in_force = TimeInForce::GTC;
    };
    std::map<std::string, Order> orders;             // by client_order_id
    std::map<std::string, std::string> client_of;    // broker id -> client id
    std::vector<Fill> feed;                           // published fills, oldest first
    std::vector<Fill> unpublished;                    // fills that happened but aren't in the feed yet

    // --- broker-side events -------------------------------------------

    // Executes `qty` of the order at `price`. With publish=false the order's
    // status and filled_qty change now but the fill reaches the feed only
    // at publish_pending(): a status that runs ahead of its fills.
    void execute(const std::string& client_id, Quantity qty, Price price, bool publish = true) {
        Order& o = orders.at(client_id);
        o.report.filled_quantity += qty;
        o.report.status = o.report.filled_quantity >= o.report.quantity ? BrokerOrderStatus::Filled
                                                                        : BrokerOrderStatus::PartiallyFilled;
        Fill f{next_activity_id(), o.report.broker_order_id, o.report.symbol, o.report.side, price, qty, {}};
        (publish ? feed : unpublished).push_back(f);
    }
    void publish_pending() {
        for (const Fill& f : unpublished) feed.push_back(f);
        unpublished.clear();
    }
    // A fill the adapter never asked for.
    void foreign_fill(const std::string& sym, Side side, Quantity qty, Price price) {
        feed.push_back(Fill{next_activity_id(), "outside-" + std::to_string(++outside_), sym, side, price, qty, {}});
    }
    // A fill reported against one of the broker's orders, on any side.
    void fill_on(const std::string& broker_id, Side side, Quantity qty, Price price) {
        feed.push_back(Fill{next_activity_id(), broker_id, symbol, side, price, qty, {}});
    }
    // An activity the gateway could not read beyond its id and symbol.
    void unreadable_fill(const std::string& sym) {
        feed.push_back(Fill{next_activity_id(), "o", sym, Side::Buy, 0, 0, "fractional quantity"});
    }
    void set_status(const std::string& client_id, BrokerOrderStatus status) {
        orders.at(client_id).report.status = status;
    }

    // --- BrokerGateway ---------------------------------------------------

    SubmitResponse submit(const OrderIntent& intent) override {
        log.push_back("submit " + intent.client_order_id + " " + (intent.side == Side::Buy ? "buy " : "sell ") +
                      std::to_string(intent.quantity) + " @" + std::to_string(intent.limit_price));
        SubmitMode mode = SubmitMode::Accept;
        if (!submit_modes.empty()) {
            mode = submit_modes.front();
            submit_modes.pop_front();
        }
        if (mode == SubmitMode::Reject) return SubmitResponse{Outcome::Rejected, "", "insufficient buying power"};
        if (mode == SubmitMode::LoseRequest) return SubmitResponse{Outcome::Ambiguous, "", ""};
        if (orders.count(intent.client_order_id) != 0) return SubmitResponse{Outcome::Ambiguous, "", ""}; // duplicate id
        const std::string broker_id = "b" + std::to_string(++next_order_);
        Order o;
        o.report = OrderReport{broker_id,       intent.client_order_id, intent.symbol, intent.side,
                               intent.quantity, 0,                      BrokerOrderStatus::New};
        o.limit_price = intent.limit_price;
        o.time_in_force = intent.time_in_force;
        orders[intent.client_order_id] = o;
        client_of[broker_id] = intent.client_order_id;
        if (mode == SubmitMode::AcceptButLoseAnswer) return SubmitResponse{Outcome::Ambiguous, "", ""};
        return SubmitResponse{Outcome::Ok, broker_id, ""};
    }

    CancelResponse cancel(const std::string& broker_order_id) override {
        log.push_back("cancel " + broker_order_id);
        if (cancel_down) return CancelResponse{Outcome::Ambiguous, ""};
        if (cancel_refused) return CancelResponse{Outcome::Rejected, "order is not cancelable"};
        auto it = client_of.find(broker_order_id);
        if (it == client_of.end()) return CancelResponse{Outcome::Rejected, "order not found"};
        Order& o = orders.at(it->second);
        if (is_terminal(o.report.status)) return CancelResponse{Outcome::Rejected, "order is not cancelable"};
        o.report.status = BrokerOrderStatus::Canceled; // this broker cancels at once
        return CancelResponse{Outcome::Ok, ""};
    }

    LookupResponse lookup(const std::string& client_order_id) override {
        log.push_back("lookup " + client_order_id);
        if (lookup_down) return LookupResponse{Outcome::Ambiguous, std::nullopt};
        auto it = orders.find(client_order_id);
        if (it == orders.end()) return LookupResponse{Outcome::Rejected, std::nullopt};
        return LookupResponse{Outcome::Ok, it->second.report};
    }

    FillPage fills_after(const std::string& after) override {
        log.push_back("fills_after " + (after.empty() ? std::string("-") : after));
        if (feed_down) return FillPage{Outcome::Ambiguous, {}, false};
        std::size_t start = 0;
        if (!after.empty() && !ignore_cursor) {
            while (start < feed.size() && feed[start].activity_id <= after) ++start;
        }
        FillPage page{Outcome::Ok, {}, false};
        for (std::size_t i = start; i < feed.size() && page.fills.size() < page_size; ++i) page.fills.push_back(feed[i]);
        page.more = page.fills.size() == page_size;
        return page;
    }

    Baseline baseline(const std::string& sym) override {
        log.push_back("baseline " + sym);
        if (baseline_down) return Baseline{};
        if (before_baseline) {
            auto hook = std::move(before_baseline);
            before_baseline = nullptr;
            hook();
        }
        Baseline b{Outcome::Ok, extra_position, {}, feed.empty() ? "" : feed.back().activity_id};
        for (std::size_t i = 0; i < extra_open_orders; ++i) {
            b.open_orders.push_back(OrderReport{"outside-order-" + std::to_string(i), "outside-" + std::to_string(i),
                                                sym, Side::Buy, 100, 0, BrokerOrderStatus::New});
        }
        for (const Fill& f : feed) {
            if (f.symbol != sym) continue;
            b.position += f.side == Side::Buy ? static_cast<std::int64_t>(f.quantity)
                                              : -static_cast<std::int64_t>(f.quantity);
        }
        for (const auto& [id, o] : orders) {
            if (o.report.symbol == sym && !is_terminal(o.report.status) && id != hidden_open_order) {
                b.open_orders.push_back(o.report);
                b.open_orders.back().broker_order_id += baseline_id_suffix;
            }
        }
        return b;
    }

    std::string next_activity_id() {
        char buf[32];
        std::snprintf(buf, sizeof buf, "a%06d", ++next_activity_);
        return buf;
    }

private:
    int next_order_ = 0;
    int next_activity_ = 0;
    int outside_ = 0;
};

} // namespace fulcrum::broker::testing
