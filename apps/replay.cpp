// fulcrum_replay: replays a LOBSTER message file through the venue and
// checks the book against the matching orderbook file.
//
//   fulcrum_replay MESSAGE_FILE ORDERBOOK_FILE [--max-abs-price N] [--repair] [--complete] [--expect-full-agreement]
//
// Prints what happened and how much of it agreed with LOBSTER, plus the
// replay hash. --repair resets the book to each row that disagrees, so
// every message is judged from the real book. --complete is for a message
// file that holds every message, not only those within its levels (not
// LOBSTER's own files): nothing is then set from the rows. Exit codes: 0 done, 1 bad input or error, 4 with
// --expect-full-agreement when anything disagreed, was skipped or was
// refused (fills against orders from before the file are allowed).

#include "fulcrum/lobster_replay.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

using namespace fulcrum;
using namespace fulcrum::lobster;

namespace {

void usage() {
    std::cerr << "usage: fulcrum_replay MESSAGE_FILE ORDERBOOK_FILE [--max-abs-price N] [--repair] [--complete] [--expect-full-agreement]\n";
}

std::string percent(std::uint64_t part, std::uint64_t whole) {
    if (whole == 0) return "n/a";
    // Integer arithmetic: hundredths of a percent, rounded down.
    const std::uint64_t basis = part * 10000 / whole;
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%llu.%02llu%%", static_cast<unsigned long long>(basis / 100),
                  static_cast<unsigned long long>(basis % 100));
    return buffer;
}

} // namespace

int main(int argc, char** argv) {
    std::string message_path;
    std::string book_path;
    ReplayConfig config;
    bool expect_full = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--max-abs-price" && i + 1 < argc) {
            config.max_abs_price = std::strtoll(argv[++i], nullptr, 10);
        } else if (arg == "--repair") {
            config.repair = true;
        } else if (arg == "--complete") {
            config.complete = true;
        } else if (arg == "--expect-full-agreement") {
            expect_full = true;
        } else if (message_path.empty()) {
            message_path = arg;
        } else if (book_path.empty()) {
            book_path = arg;
        } else {
            usage();
            return 1;
        }
    }
    if (book_path.empty()) {
        usage();
        return 1;
    }

    std::ifstream messages(message_path, std::ios::binary);
    std::ifstream book(book_path, std::ios::binary);
    if (!messages || !book) {
        std::cerr << "cannot open " << (!messages ? message_path : book_path) << "\n";
        return 1;
    }

    ReplayReport report;
    const auto start = std::chrono::steady_clock::now(); // for the throughput line only
    try {
        report = replay(messages, book, config);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const ReplayStats& s = report.stats;

    std::cout << "messages              " << s.messages << " (" << report.levels << " levels)\n";
    std::cout << "  by type             submit " << s.by_type[1] << ", partial cancel " << s.by_type[2]
              << ", delete " << s.by_type[3] << ", execution " << s.by_type[4] << ", hidden " << s.by_type[5]
              << ", cross " << s.by_type[6] << ", halt " << s.by_type[7] << "\n";
    std::cout << "rows agreeing         " << s.rows_agreed << " / " << s.rows_scored << " ("
              << percent(s.rows_agreed, s.rows_scored) << ")\n";
    std::cout << "  best bid and ask    " << s.rows_top_agreed << " (" << percent(s.rows_top_agreed, s.rows_scored)
              << ")\n";
    std::cout << "  agreeing after a resync " << s.rows_agreed_after_resync << " (a price entering view was set from that row)\n";
    std::cout << "  before any problem  " << s.rows_agreed_before_divergence;
    if (s.first_problem_line) std::cout << " (first problem on line " << *s.first_problem_line << ")";
    if (s.first_divergent_line) std::cout << ", first row disagreeing on line " << *s.first_divergent_line;
    std::cout << "\n";
    const std::uint64_t verifiable = s.executions_agreed + s.executions_wrong;
    std::cout << "executions agreeing   " << s.executions_agreed << " / " << verifiable << " ("
              << percent(s.executions_agreed, verifiable) << ")";
    if (s.first_wrong_fill_line) std::cout << ", first wrong fill on line " << *s.first_wrong_fill_line;
    std::cout << "\n";
    std::cout << "  unverifiable        " << s.executions_unverifiable << " (anonymous orders)\n";
    std::cout << "  after a resync      " << s.executions_after_resync << " (a guess at what the file left out decided the fill)\n";
    std::cout << "  not checked         no history " << s.executions_unobservable << ", contradicted "
              << s.executions_contradicted << ", stale " << s.executions_stale << ", refused "
              << s.executions_rejected << ", in message 1 " << s.executions_in_first_message << "\n";
    std::cout << "cancels skipped       no history " << s.outside_known_depth << ", contradicted " << s.contradicted
              << ", stale " << s.stale << "\n";
    std::cout << "entering view         " << s.levels_resynced << " levels resynced: added " << s.resync_added
              << ", trimmed " << s.resync_trimmed << " (" << s.orders_trimmed << " known orders removed), swapped "
              << s.resync_swapped << ", restored " << s.resync_restored << ", would cross " << s.resync_would_cross << "\n";
    if (s.rows_repaired != 0) {
        std::cout << "repaired              " << s.rows_repaired << " rows, " << s.levels_repaired
                  << " levels: added " << s.repair_added << ", trimmed " << s.repair_trimmed << "\n";
    }
    std::cout << "crossing submits      " << s.crossing_submits_skipped << " skipped\n";
    std::cout << "submits requeued      " << s.submits_requeued << " (ahead of orders with higher reference numbers)\n";
    std::cout << "given back            " << s.feed_size_corrected
              << " (to orders a guess cut, from orders held beyond what their messages left)\n";
    std::cout << "inconsistent sizes    " << s.inconsistent << "\n";
    std::cout << "venue rejects         " << s.venue_rejects;
    for (const auto& [reason, n] : s.rejects_by_reason) std::cout << ", " << to_string(reason) << " " << n;
    std::cout << "\n";
    std::cout << "hidden / cross volume " << s.hidden_volume << " / " << s.cross_volume << ", halts " << s.halts
              << "\n";
    char hash[19];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(report.hash));
    std::cout << "replay hash           " << hash << "\n";
    if (elapsed > 0) {
        std::cout << "throughput            " << static_cast<long long>(static_cast<double>(s.messages) / elapsed)
                  << " messages/s (wall clock, parsing and checking included)\n";
    }

    if (expect_full && !fully_agreed(s)) return 4;
    return 0;
}
