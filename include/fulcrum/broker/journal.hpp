#pragma once

#include "fulcrum/broker/broker_gateway.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <vector>

namespace fulcrum::broker {

class BrokerAdapter;

// An append-only record of everything a BrokerAdapter was told and every
// answer its gateway gave, one JSON object per line, each with an explicit
// sequence number:
//   {"seq":0,"kind":"input","op":"start","now":1000}
//   {"seq":1,"kind":"call","op":"baseline","symbol":"SPY"}
//   {"seq":2,"kind":"result","op":"baseline","outcome":"ok",...}
// A call is written before it goes to the broker and its result after, so
// a journal cut off by a crash ends with a call that has no result: the
// request may have reached the broker, and replay treats it as Ambiguous.
//
// Prices are integer ticks, so the journal holds no floating point. It
// never holds API keys: nothing the adapter sees contains them.
class Journal {
public:
    explicit Journal(std::ostream* sink = nullptr) : sink_(sink) {}

    // Adds the next sequence number, keeps the entry, and writes it as one
    // line to the sink (flushed), if there is one.
    void append(nlohmann::json entry);
    const std::vector<nlohmann::json>& entries() const { return entries_; }

    // Reads a journal written by append(). Throws std::invalid_argument for
    // a malformed line or a sequence number out of order.
    static std::vector<nlohmann::json> load(std::istream& in);

private:
    std::ostream* sink_;
    std::vector<nlohmann::json> entries_;
};

// The journal and the replay disagree: the adapter made a different
// gateway call than the one recorded at this point.
class ReplayMismatch : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Answers gateway calls from a journal, in order, checking each call
// against the one recorded. A recorded call with no result is answered as
// Ambiguous. Past the end of the journal it forwards to `live` (to carry
// on after a restart), or throws ReplayMismatch if there is none.
class ReplayGateway : public BrokerGateway {
public:
    explicit ReplayGateway(const std::vector<nlohmann::json>& entries, BrokerGateway* live = nullptr);

    SubmitResponse submit(const OrderIntent& intent) override;
    CancelResponse cancel(const std::string& broker_order_id) override;
    LookupResponse lookup(const std::string& client_order_id) override;
    FillPage fills_after(const std::string& after_activity_id) override;
    Baseline baseline(const std::string& symbol) override;

    // True once every recorded call has been answered.
    bool exhausted() const { return next_ >= calls_.size(); }

private:
    struct Recorded {
        nlohmann::json call;
        std::optional<nlohmann::json> result;
    };
    std::vector<Recorded> calls_;
    std::size_t next_ = 0;
    BrokerGateway* live_;

    // The recorded result for `call`, nullopt if the journal stops before
    // its result. Throws ReplayMismatch if the next recorded call differs.
    std::optional<nlohmann::json> take(const nlohmann::json& call);
};

// Feeds every input in `entries` to `adapter`, which must have been built
// with `gateway`, a ReplayGateway over the same entries. Throws
// ReplayMismatch if the adapter's calls differ from the journal's, or if
// the replay ends with recorded calls it never made.
void replay_inputs(const std::vector<nlohmann::json>& entries, BrokerAdapter& adapter,
                   const ReplayGateway& gateway);

// Rebuilds an adapter after a restart: replay_inputs(), then
// require_reconcile(), so it sends nothing until reconcile() has checked
// the journal against the broker.
void restore(const std::vector<nlohmann::json>& entries, BrokerAdapter& adapter, const ReplayGateway& gateway);

// JSON forms used in the journal.
nlohmann::json to_json(const OrderIntent& intent);
nlohmann::json to_json(const SubmitResponse& response);
nlohmann::json to_json(const CancelResponse& response);
nlohmann::json to_json(const LookupResponse& response);
nlohmann::json to_json(const FillPage& page);
nlohmann::json to_json(const Baseline& baseline);
SubmitResponse submit_response_from(const nlohmann::json& j);
CancelResponse cancel_response_from(const nlohmann::json& j);
LookupResponse lookup_response_from(const nlohmann::json& j);
FillPage fill_page_from(const nlohmann::json& j);
Baseline baseline_from(const nlohmann::json& j);

// Entry builders shared by BrokerAdapter and ReplayGateway, so a recorded
// call and a replayed one are built the same way.
namespace journal_detail {
nlohmann::json input(const char* op, Timestamp now);
nlohmann::json call(const char* op);
nlohmann::json result(const char* op, nlohmann::json response);
const char* side(Side s);
const char* tif(TimeInForce t);
} // namespace journal_detail

} // namespace fulcrum::broker
