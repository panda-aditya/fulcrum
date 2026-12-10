// fulcrum_paper: one smoke session against Alpaca's paper-trading API.
//
//   APCA_API_KEY_ID=... APCA_API_SECRET_KEY=... fulcrum_paper [SYMBOL] [JOURNAL]
//
// Checks the paper account holds no position or open orders in SYMBOL
// (default SPY), places a 1-share buy limit 5% below the bid, replaces it
// a cent lower, cancels it, and checks the journal replays to the same
// state. The journal is written to JOURNAL (default
// paper-journal-<time>.jsonl); an existing file is never overwritten, since
// after a failed run it is the record needed to recover. Each run uses its
// own client_order_id prefix, so Alpaca never sees one twice.
//
// The endpoint is fixed to paper-api.alpaca.markets. Keys are read from
// the environment, sent only as request headers, and never printed.

#include "fulcrum/broker/curl_transport.hpp"
#include "fulcrum/broker/smoke_session.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace {

std::string env(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || !value) return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

} // namespace

int main(int argc, char** argv) {
    using namespace fulcrum::broker;

    const std::int64_t start_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count();
    const std::string run_id = std::to_string(start_ns / 1'000'000'000);
    const std::string symbol = argc > 1 ? argv[1] : "SPY";
    const std::string journal_path = argc > 2 ? argv[2] : "paper-journal-" + run_id + ".jsonl";

    AlpacaConfig config; // paper endpoints
    config.key_id = env("APCA_API_KEY_ID");
    config.secret_key = env("APCA_API_SECRET_KEY");
    if (config.key_id.empty() || config.secret_key.empty()) {
        std::cerr << "set APCA_API_KEY_ID and APCA_API_SECRET_KEY to a paper account's keys\n";
        return 2;
    }

    std::ofstream journal;
    if (!open_new_journal(journal_path, journal)) {
        std::cerr << "cannot create " << journal_path << " (if it exists, it may be needed to recover an "
                  << "earlier run: pass a new path)\n";
        return 2;
    }

    try {
        CurlTransport transport;
        AlpacaGateway gateway(config, transport);

        SmokeOptions options;
        options.symbol = symbol;
        options.client_id_prefix = "fulcrum-" + run_id + "-";
        options.start = start_ns;
        options.wait = [] { std::this_thread::sleep_for(std::chrono::milliseconds(500)); };
        options.journal_sink = &journal;

        const SmokeReport report = run_smoke_session(gateway, options);
        for (const auto& step : report.steps) std::cout << step << '\n';
        std::cout << "journal: " << journal_path << '\n';
        if (!report.ok) {
            std::cerr << "smoke session failed: " << report.failure << '\n';
            return 1;
        }
        std::cout << "ok\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
