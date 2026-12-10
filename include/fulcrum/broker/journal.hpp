#pragma once

#include "fulcrum/broker/broker_gateway.hpp"
#include "fulcrum/broker/broker_adapter.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <vector>

namespace fulcrum::broker {

// An append-only record of everything a BrokerAdapter was told and every
// answer its gateway gave, one JSON object per line, each with an explicit
// sequence number:
//   {"seq":0,"kind":"config","config":{"version":1,"symbol":"SPY",...}}
//   {"seq":1,"kind":"input","op":"start","now":1000}
//   {"seq":2,"kind":"call","op":"baseline","symbol":"SPY"}
//   {"seq":3,"kind":"result","op":"baseline","response":{...}}
// The first entry is the adapter's configuration (risk limits included),
// so a replay under different limits is refused rather than silently
// making different decisions.
// A call is written before it goes to the broker and its result after, so
// a journal cut off by a crash ends with a call that has no result: the
// request may have reached the broker, and replay treats it as Ambiguous.
//
// Prices are integer ticks, so the journal holds no floating point. It
// never holds API keys: nothing the adapter sees contains them.
// A journal write failed. The adapter stops sending anything once this
// happens: an order whose intent is not on disk could not be recovered.
class JournalError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Journal {
public:
    explicit Journal(std::ostream* sink = nullptr) : sink_(sink) {}

    // Adds the next sequence number, writes the entry as one line to the
    // sink (flushed), if there is one, and keeps it. Throws JournalError if
    // the sink reports a failure, and on every call after that.
    void append(nlohmann::json entry);
    const std::vector<nlohmann::json>& entries() const { return entries_; }

    // Reads a journal written by append(). A last line with no newline that
    // doesn't parse is a write the crash cut off: it is left out (it was
    // never acted on, since append() writes before the call it records) and
    // *torn_tail is set. The file itself is not changed. Throws
    // std::invalid_argument for any other malformed line or a sequence
    // number out of order.
    static std::vector<nlohmann::json> load(std::istream& in, bool* torn_tail = nullptr);

private:
    std::ostream* sink_;
    std::vector<nlohmann::json> entries_;
    bool failed_ = false;
};

// The journal and the replay disagree: the adapter made a different
// gateway call than the one recorded at this point.
class ReplayMismatch : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Answers gateway calls from a journal, in order, checking each call
// against the one recorded. A recorded call with no result is answered as
// Ambiguous, and so is a call past the end of the journal: the crash cut
// it off before it was recorded, so it never reached the broker. Nothing
// reaches `live` until go_live(), which restore() calls only once the
// replay is over and the adapter is waiting for reconcile(); from then on
// calls past the end go to `live`.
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
    void go_live() { is_live_ = live_ != nullptr; }
    bool is_live() const { return is_live_; }

private:
    struct Recorded {
        nlohmann::json call;
        std::optional<nlohmann::json> result;
    };
    std::vector<Recorded> calls_;
    std::size_t next_ = 0;
    BrokerGateway* live_;
    bool is_live_ = false;

    // The recorded result for `call`, nullopt if the journal stops before
    // its result. Throws ReplayMismatch if the next recorded call differs.
    std::optional<nlohmann::json> take(const nlohmann::json& call);
};

// Feeds every input in `entries` to `adapter`, which must have been built
// with `gateway`, a ReplayGateway over the same entries that is not live
// yet. Throws ReplayMismatch if the journal's configuration differs from
// the adapter's, if the adapter's calls differ from the journal's, or if
// the replay ends with recorded calls it never made.
void replay_inputs(const std::vector<nlohmann::json>& entries, BrokerAdapter& adapter,
                   const ReplayGateway& gateway);

// Rebuilds an adapter after a restart: replay_inputs() with nothing sent to
// the broker, then require_reconcile(), then gateway.go_live(), so the
// adapter sends nothing new until reconcile() has checked the journal
// against the broker.
void restore(const std::vector<nlohmann::json>& entries, BrokerAdapter& adapter, ReplayGateway& gateway);

// JSON forms used in the journal.
nlohmann::json to_json(const AdapterConfig& config);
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
