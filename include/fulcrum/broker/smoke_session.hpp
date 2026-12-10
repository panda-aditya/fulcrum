#pragma once

#include "fulcrum/broker/alpaca_gateway.hpp"
#include "fulcrum/broker/broker_adapter.hpp"

#include <fstream>
#include <functional>
#include <ostream>
#include <string>
#include <vector>

namespace fulcrum::broker {

struct SmokeOptions {
    std::string symbol = "SPY";
    Quantity quantity = 1; // 1..1000
    // Alpaca refuses a client_order_id it has seen before, so each session
    // needs its own prefix (the CLI uses the start time).
    std::string client_id_prefix = "fulcrum-";
    // The buy is placed this many basis points below the bid, so it rests
    // instead of trading. Must leave the price inside the risk band (10%
    // of the reference price).
    std::int64_t offset_bps = 500;
    // Simulated time of the first input; each later input is 1 ms later.
    Timestamp start = 1;
    // Polls to wait for each step before giving up.
    int max_polls = 20;
    // Called between polls (the CLI sleeps; tests don't).
    std::function<void()> wait = [] {};
    // Where the journal is written as it grows; may be null.
    std::ostream* journal_sink = nullptr;
};

struct SmokeReport {
    bool ok = false;
    std::string failure;            // why it stopped, if !ok
    std::vector<std::string> steps; // what happened, one line each
    Price limit_price = 0;          // the first order's price
    BrokerAdapter::State final_state;
    bool replay_matches = false;
};

// One short paper session through BrokerAdapter: check the account is flat,
// read the latest quote and give it to the adapter as the reference price,
// place a buy limit well below the bid, replace it one tick lower, cancel
// it, and finally rebuild a second adapter from the journal and check the
// two states are equal. It succeeds only if every step happened as
// scripted: a rejected or filled order is reported as a failure.
//
// It places orders on whatever account `gateway` points at, so the CLI only
// runs it against the paper endpoint.
SmokeReport run_smoke_session(AlpacaGateway& gateway, const SmokeOptions& options);

// Creates `path` for a new journal, atomically: refuses (false, `out`
// untouched) if the file already exists, even if another run creates it at
// the same moment. After a failed run it is the record needed to recover,
// so it is never overwritten.
bool open_new_journal(const std::string& path, std::ofstream& out);

// A per-run id, "<seconds>-<16 random hex digits>", for journal names and
// client_order_id prefixes: unique even for runs started the same second
// (64 random bits, so a collision is not a practical concern).
// It is kept in the journal's configuration entry.
std::string new_run_id(Timestamp now);

// The largest legal Alpaca limit price at or below `price` ($0.01 steps at
// or above $1, $0.0001 below).
Price legal_price_at_or_below(Price price);

} // namespace fulcrum::broker
