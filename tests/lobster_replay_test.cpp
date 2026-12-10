#include "fulcrum/lobster_replay.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <limits>
#include <sstream>
#include <string>

namespace fulcrum::lobster {
namespace {

std::string read_file(const std::string& name) {
    std::ifstream in(std::string(FULCRUM_TEST_DATA_DIR) + "/lobster/" + name, std::ios::binary);
    EXPECT_TRUE(in.good()) << name;
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

ReplayReport replay_strings(const std::string& messages, const std::string& orderbook, ReplayConfig config = {}) {
    std::istringstream m(messages);
    std::istringstream b(orderbook);
    return replay(m, b, config);
}

ReplayReport replay_handwritten() {
    return replay_strings(read_file("handwritten_message_2.csv"), read_file("handwritten_orderbook_2.csv"));
}

// The hand-written fixture: 21 messages of every type, pre-existing orders
// on both sides, a known order behind anonymous liquidity, a partial cancel
// that must keep priority, and levels emptying and refilling. Every row in
// its orderbook file was worked out by hand.
TEST(LobsterReplay, Handwritten_AgreesOnEveryRowAndExecution) {
    const ReplayReport r = replay_handwritten();
    const ReplayStats& s = r.stats;
    EXPECT_EQ(r.levels, 2u);
    EXPECT_EQ(s.messages, 21u);
    EXPECT_EQ(s.by_type[1], 5u);
    EXPECT_EQ(s.by_type[2], 3u);
    EXPECT_EQ(s.by_type[3], 2u);
    EXPECT_EQ(s.by_type[4], 7u);
    EXPECT_EQ(s.by_type[5], 1u);
    EXPECT_EQ(s.by_type[6], 1u);
    EXPECT_EQ(s.by_type[7], 2u);

    EXPECT_EQ(s.rows_scored, 20u);
    EXPECT_EQ(s.rows_agreed, 20u);
    EXPECT_EQ(s.rows_agreed_before_divergence, 20u);
    EXPECT_FALSE(s.first_divergent_line);

    EXPECT_EQ(s.executions_agreed, 4u);       // the known orders 101, 102 (twice), 104
    EXPECT_EQ(s.executions_unverifiable, 3u); // fills against orders from before the file
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_FALSE(s.first_wrong_fill_line);

    EXPECT_EQ(s.outside_known_depth, 0u);
    EXPECT_EQ(s.stale, 0u);
    EXPECT_EQ(s.inconsistent, 0u);
    EXPECT_EQ(s.crossing_submits_skipped, 0u);
    EXPECT_EQ(s.venue_rejects, 0u);
    EXPECT_EQ(s.hidden_volume, 60u);
    EXPECT_EQ(s.cross_volume, 1000u);
    EXPECT_EQ(s.halts, 2u);
    EXPECT_TRUE(fully_agreed(s));
}

std::uint64_t execution_total(const ReplayStats& s) {
    return s.executions_agreed + s.executions_wrong + s.executions_unverifiable + s.executions_unobservable +
           s.executions_contradicted + s.executions_stale + s.executions_rejected + s.executions_in_first_message;
}

TEST(LobsterReplay, EveryExecutionLandsInExactlyOneCategory) {
    const ReplayStats a = replay_handwritten().stats;
    EXPECT_EQ(execution_total(a), a.by_type[4]);
}

TEST(LobsterReplay, Handwritten_SameHashEveryRun) {
    EXPECT_EQ(replay_handwritten().hash, replay_handwritten().hash);
}

// 3000 messages from tools/gen_lobster_fixture.py, whose orderbook file
// comes from the generator's own Python book, not from this code.
TEST(LobsterReplay, Synthetic_AgreesWithAnIndependentBook) {
    const ReplayReport r =
        replay_strings(read_file("synthetic_message_5.csv"), read_file("synthetic_orderbook_5.csv"));
    const ReplayStats& s = r.stats;
    EXPECT_EQ(s.messages, 3000u);
    EXPECT_EQ(s.rows_scored, 2999u);
    EXPECT_EQ(s.rows_agreed, 2999u);
    EXPECT_EQ(s.executions_agreed, 639u);
    EXPECT_EQ(s.executions_unverifiable, 30u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.outside_known_depth, 0u);
    EXPECT_EQ(s.stale, 0u);
    EXPECT_EQ(s.inconsistent, 0u);
    EXPECT_EQ(s.crossing_submits_skipped, 0u);
    EXPECT_EQ(s.venue_rejects, 0u);
    EXPECT_EQ(execution_total(s), s.by_type[4]);
    EXPECT_TRUE(fully_agreed(s));

    // The hash uses an explicit byte encoding and no unordered iteration,
    // so this one value must hold on every compiler and platform; CI
    // checks it on Linux GCC, local runs on Windows MSVC.
    EXPECT_EQ(r.hash, 0x59665b4750cc5f43ULL);
}

TEST(LobsterReplay, CorruptedRow_IsTheFirstDivergence) {
    std::string book = read_file("handwritten_orderbook_2.csv");
    const std::string row10 = "1000100,250,999850,25,";
    const auto at = book.find(row10);
    ASSERT_NE(at, std::string::npos);
    book.replace(at, row10.size(), "1000100,251,999850,25,");

    const ReplayStats s = replay_strings(read_file("handwritten_message_2.csv"), book).stats;
    EXPECT_EQ(s.first_divergent_line, 10u);
    EXPECT_EQ(s.rows_agreed, 19u);
    EXPECT_EQ(s.rows_agreed_before_divergence, 8u); // rows 2..9
}

TEST(LobsterReplay, PartialCancelKeepsPriority) {
    // Two known orders at one price; the first is partly cancelled, then an
    // execution names it. If the cancel had sent it to the back, the fill
    // would hit order 2 and count as wrong.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,2,1,4,100,1\n"
        "1.3,4,1,6,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,16\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_agreed, 1u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.rows_agreed, 3u);
}

TEST(LobsterReplay, LevelLeavesViewAndComesBack) {
    // One-level file: order 1 at 100 drops out of view when order 2 bids
    // 101, and must be back once order 2 is deleted.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,5,101,1\n"
        "1.2,3,2,5,101,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,5\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 2u);
    EXPECT_EQ(s.inconsistent, 0u);
}

TEST(LobsterReplay, WrongFillIsRecordedAndLaterEventsForItsVictimAreStale) {
    // LOBSTER says order 2 executed, but order 1 is ahead of it, so our
    // engine fills order 1. That's a wrong fill, the book diverges from
    // then on, and a later delete of order 1 is stale, not applied.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,4,2,10,100,1\n"
        "1.3,3,1,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,10\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_wrong, 1u);
    EXPECT_EQ(s.first_wrong_fill_line, 3u);
    EXPECT_EQ(s.stale, 1u);
    EXPECT_EQ(s.first_divergent_line, 4u); // order 2 still rests in ours
    EXPECT_EQ(s.first_problem_line, 3u);
    EXPECT_EQ(s.rows_agreed_before_divergence, 1u); // row 2 only: the wrong fill ends the trusted prefix
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterReplay, WrongFillEndsTheTrustedPrefixEvenWhenDepthStillAgrees) {
    // Equal sizes: filling order 1 instead of order 2 leaves the same
    // aggregate depth, so every row agrees, but the prefix must still end.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,4,2,10,100,1\n"
        "1.3,1,3,5,99,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 3u);
    EXPECT_EQ(s.rows_agreed_before_divergence, 1u);
    EXPECT_EQ(s.first_wrong_fill_line, 3u);
    EXPECT_FALSE(s.first_divergent_line);
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterReplay, UnknownIdInsideTheFirstRowsViewIsAContradiction) {
    // Row 1 shows the whole bid side (one level of a one-level file is
    // full, so look at a two-level file with one bid): nothing unknown can
    // rest at 95, so a delete there contradicts the data.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,3,99,10,95,1\n"
        "1.2,4,98,10,95,1\n";
    const std::string book =
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.contradicted, 1u);
    EXPECT_EQ(s.executions_contradicted, 1u);
    EXPECT_EQ(s.outside_known_depth, 0u);
    EXPECT_EQ(s.first_problem_line, 2u);
}

TEST(LobsterReplay, KnownOrderOnTheWrongSideIsLeftAlone) {
    // The delete names order 1 as a sell; it's a buy. Don't cancel it.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,3,1,10,100,-1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.inconsistent, 1u);
    EXPECT_EQ(s.rows_agreed, 1u); // the bid is still there
}

TEST(LobsterReplay, FirstMessageIsCountedLikeAnyOther) {
    const ReplayStats halt =
        replay_strings("1.0,7,0,0,-1,-1\n", "9999999999,0,100,10\n").stats;
    EXPECT_EQ(halt.halts, 1u);
    const ReplayStats hidden =
        replay_strings("1.0,5,0,30,100,1\n", "9999999999,0,100,10\n").stats;
    EXPECT_EQ(hidden.hidden_volume, 30u);
    const ReplayStats exec =
        replay_strings("1.0,4,7,5,100,1\n", "9999999999,0,100,10\n").stats;
    EXPECT_EQ(exec.executions_in_first_message, 1u);
    EXPECT_EQ(execution_total(exec), 1u);
    EXPECT_FALSE(fully_agreed(exec)); // nothing was checked, so it can't count as agreeing
}

TEST(LobsterReplay, ExecutionBehindABetterRestingPriceIsAContradiction) {
    // A bid at 100 rests from before the file. An execution of an unknown
    // bid at 99, beyond the one-level view, would still have had to wait
    // for 100 to fill first.
    const std::string messages =
        "1.0,7,0,0,-1,-1\n"
        "1.1,4,55,5,99,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_contradicted, 1u);
    EXPECT_EQ(s.executions_unobservable, 0u);
    EXPECT_EQ(s.first_problem_line, 2u);
    EXPECT_EQ(s.rows_agreed_before_divergence, 0u);
}

TEST(LobsterReplay, StaleEntryIsRetiredWhenTheFeedExecutesTheRest) {
    // A wrong fill removes order 1. The feed then executes all 10 of it
    // (stale), after which nothing of order 1 is left: a later delete of
    // its id is no longer stale, it contradicts the data.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,4,2,10,100,1\n"
        "1.3,4,1,10,100,1\n"
        "1.4,3,1,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,10\n"
        "9999999999,0,-9999999999,0\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_wrong, 1u);
    EXPECT_EQ(s.executions_stale, 1u);
    EXPECT_EQ(s.stale, 0u);
    EXPECT_EQ(s.contradicted, 1u);
}

TEST(LobsterReplay, VolumeTotalsDoNotWrap) {
    const std::string max = std::to_string(std::numeric_limits<Quantity>::max());
    EXPECT_THROW(replay_strings("1.0,5,0," + max + ",100,1\n1.1,5,0,1,100,1\n",
                                "9999999999,0,100,10\n9999999999,0,100,10\n"),
                 ReplayError);
}

TEST(LobsterReplay, UnknownOrderOutsideKnownDepthIsCountedAndSkipped) {
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,3,99,10,90,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.outside_known_depth, 1u);
    EXPECT_EQ(s.rows_agreed, 1u);
}

TEST(LobsterReplay, FirstSubmitDeeperThanTheFileShowsStillRests) {
    // One-level file with a bid at 100 already resting; message 1 bids 98,
    // below the view. It must still rest, so its later delete applies.
    const std::string messages =
        "1.0,1,1,10,98,1\n"
        "1.1,3,1,10,98,1\n";
    const std::string book =
        "9999999999,0,100,5\n"
        "9999999999,0,100,5\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.inconsistent, 0u);
    EXPECT_EQ(s.outside_known_depth, 0u);
    EXPECT_EQ(s.rows_agreed, 1u);
}

TEST(LobsterReplay, AnonymousLiquidityTakesOnlyTheReportedSize) {
    // 300 shares rest before the file. Deleting an unknown 100-share order
    // there must leave 200, not empty the level.
    const std::string messages =
        "1.0,1,1,5,99,1\n"
        "1.1,3,77,100,100,-1\n";
    const std::string book =
        "100,300,99,5\n"
        "100,200,99,5\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 1u);
    EXPECT_EQ(s.inconsistent, 0u);
}

TEST(LobsterReplay, OneSidedFirstRowAndPriceAboveTheCap) {
    ReplayConfig config;
    config.max_abs_price = 1000;
    // Asks only at the start, so the reference is the best ask. Then an
    // ask above max_abs_price: a counted venue reject, not a crash.
    const std::string messages =
        "1.0,1,1,10,900,-1\n"
        "1.1,1,2,10,1001,-1\n";
    const std::string book =
        "900,10,-9999999999,0\n"
        "900,10,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book, config).stats;
    EXPECT_EQ(s.venue_rejects, 1u);
    EXPECT_EQ(s.rejects_by_reason.at(RejectReason::PriceOutOfRange), 1u);
    EXPECT_EQ(s.rows_agreed, 1u);     // the rejected ask is beyond the file's one level
    EXPECT_FALSE(fully_agreed(s));   // but a reject is never full agreement
}

TEST(LobsterReplay, FeedIdsNeverCollideWithInternalIds) {
    // Feed ids 1 and UINT64_MAX both work, including next to internal id 1.
    const std::string max_id = std::to_string(std::numeric_limits<OrderId>::max());
    const std::string messages =
        "1.0,1," + max_id + ",10,100,1\n"
        "1.1,1,1,5,101,1\n"
        "1.2,3," + max_id + ",10,100,1\n"
        "1.3,4,1,5,101,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,5\n"
        "9999999999,0,101,5\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 3u);
    EXPECT_EQ(s.executions_agreed, 1u);
    EXPECT_EQ(s.inconsistent, 0u);
}

TEST(LobsterReplay, FilesOfDifferentLengthsAreAnError) {
    EXPECT_THROW(replay_strings("1.0,1,1,10,100,1\n1.1,3,1,10,100,1\n", "9999999999,0,100,10\n"), ReplayError);
    EXPECT_THROW(replay_strings("1.0,1,1,10,100,1\n", "9999999999,0,100,10\n9999999999,0,100,10\n"), ReplayError);
    EXPECT_THROW(replay_strings("", ""), ReplayError);
}

TEST(LobsterReplay, TimeGoingBackwardsIsAnError) {
    // Message 2 is a halt, which never reaches the venue: the check is ours.
    try {
        replay_strings("2.0,1,1,10,100,1\n1.0,7,0,0,-1,-1\n", "9999999999,0,100,10\n9999999999,0,100,10\n");
        ADD_FAILURE() << "accepted";
    } catch (const ReplayError& e) {
        EXPECT_EQ(e.line(), 2u);
    }
}

} // namespace
} // namespace fulcrum::lobster
