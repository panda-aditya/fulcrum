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
    return s.executions_agreed + s.executions_wrong + s.executions_unverifiable + s.executions_after_resync +
           s.executions_unobservable +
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
// comes from the generator's own Python book, not from this code. The file
// holds every message, so nothing is taken from the rows.
TEST(LobsterReplay, Synthetic_AgreesWithAnIndependentBook) {
    ReplayConfig complete;
    complete.complete = true;
    const ReplayReport r =
        replay_strings(read_file("synthetic_message_5.csv"), read_file("synthetic_orderbook_5.csv"), complete);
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

// ---- The moving window -------------------------------------------------
// LOBSTER leaves out every message priced beyond the file's N levels at
// the time. Rows below use "ask price,ask size,bid price,bid size" per
// level; 9999999999,0 and -9999999999,0 are empty levels.

TEST(LobsterWindow, PriceEnteringViewGetsAnonymousLiquidity) {
    // One level. 99 is out of view until the order at 100 goes; whatever
    // rests there was placed out of view, so the file never showed it.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,3,1,10,100,1\n"
        "1.2,4,7,5,99,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,99,30\n"
        "9999999999,0,99,25\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 2u);
    EXPECT_EQ(s.levels_resynced, 1u);
    EXPECT_EQ(s.resync_added, 30u);
    EXPECT_EQ(s.rows_agreed_after_resync, 1u);
    EXPECT_EQ(s.executions_unverifiable, 1u); // unknown id 7, against the anonymous order
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterWindow, CompleteFileTakesNothingFromTheRows) {
    // The same input read as a complete file: then nothing can rest unseen
    // at 99, row 2 contradicts the messages, and that must show.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,3,1,10,100,1\n"
        "1.2,4,7,5,99,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,99,30\n"
        "9999999999,0,99,25\n";
    ReplayConfig complete;
    complete.complete = true;
    const ReplayStats s = replay_strings(messages, book, complete).stats;
    EXPECT_EQ(s.levels_resynced, 0u);
    EXPECT_EQ(s.rows_agreed, 0u);
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterWindow, ExecutionBeyondWhatAnOrderHeldIsWrong) {
    // One level. Order 10 rests at 100, out of view while 101 is best; 100
    // comes back holding 15, so 5 unknown rest behind it. Nothing ever cut
    // order 10, so an execution of 12 from it can't be right.
    const std::string messages =
        "1.0,1,10,10,100,1\n"
        "1.1,1,20,10,101,1\n"
        "1.2,3,20,10,101,1\n"
        "1.3,4,10,12,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,15\n"
        "9999999999,0,100,3\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_wrong, 1u);
    EXPECT_EQ(s.executions_after_resync, 0u);
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterWindow, ShortDeleteOfAnOrderThatStayedInViewIsInconsistent) {
    // Order 30 arrives after 100 came back and never leaves view, so no
    // cancel of it can have been left out: a delete for 7 of its 10 is
    // inconsistent.
    const std::string messages =
        "1.0,1,10,10,100,1\n"
        "1.1,1,20,10,101,1\n"
        "1.2,3,20,10,101,1\n"
        "1.3,1,30,10,100,1\n"
        "1.4,3,30,7,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,15\n"
        "9999999999,0,100,25\n"
        "9999999999,0,100,15\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.inconsistent, 1u);
    EXPECT_EQ(s.resync_restored, 0u);
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterWindow, FillOfAnOrderThatWasOutOfViewCantBeJudged) {
    // One level. Order 1 rests at 100 and goes out of view; unseen, it is
    // cancelled and order 9 rests 15 there. When 100 comes back the replay
    // still holds order 1 and adds 5 behind it, so the fill naming order 9
    // takes order 1, which may be gone: counted apart, not as wrong.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,101,1\n"
        "1.2,3,2,10,101,1\n"
        "1.3,4,9,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,15\n"
        "9999999999,0,100,5\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_after_resync, 1u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.rows_agreed, s.rows_scored);
}

TEST(LobsterWindow, UnknownOrderWhereAnOrderWasOutOfViewComesOffTheBack) {
    // One level. Order 1 goes out of view; unseen, it is cancelled and
    // order 9 rests 10 at 100. The row shows 10 again, so no resync; a
    // delete of order 9 then takes the 10 from the back.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,101,1\n"
        "1.2,3,2,10,101,1\n"
        "1.3,3,9,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,10\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.levels_resynced, 0u);
    EXPECT_EQ(s.resync_swapped, 10u);
    EXPECT_EQ(s.contradicted, 0u);
    EXPECT_EQ(s.rows_agreed, s.rows_scored);
}

TEST(LobsterWindow, UnknownOrderWhereNothingWasOutOfViewIsContradicted) {
    // One level. 100 is resynced (+5 unknown), then everything that was
    // out of view there goes. Order 30 arrives in view; a cancel from
    // unknown order 99 can't be explained, and nothing is taken for it.
    const std::string messages =
        "1.0,1,10,10,100,1\n"
        "1.1,1,20,10,101,1\n"
        "1.2,3,20,10,101,1\n"
        "1.3,3,10,10,100,1\n"
        "1.4,3,77,5,100,1\n"
        "1.5,1,30,10,100,1\n"
        "1.6,3,99,4,100,1\n"
        "1.7,3,30,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,15\n"
        "9999999999,0,100,5\n"
        "9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10\n"
        "9999999999,0,100,6\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.contradicted, 1u);
    EXPECT_EQ(s.resync_swapped, 0u);
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterWindow, FillsAGuessDecidedAreNotFullAgreement) {
    // One level. Orders 1 and 2 rest at 100 and leave view while 101 is
    // best; nothing is left out. The fill naming order 2 takes order 1,
    // which might have gone unseen: not judged, and so not full agreement.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,1,3,10,101,1\n"
        "1.3,3,3,10,101,1\n"
        "1.4,4,2,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_after_resync, 1u);
    EXPECT_EQ(s.rows_agreed, s.rows_scored);
    EXPECT_FALSE(fully_agreed(s));
    ReplayConfig complete;
    complete.complete = true;
    EXPECT_EQ(replay_strings(messages, book, complete).stats.executions_wrong, 1u);
}

TEST(LobsterWindow, FeedSizesGiveACutOrderBackWhatAnotherHeld) {
    // One level. Orders 1, 2 and 3 (10, 10, 20) rest at 100; while 101 is
    // best, order 1 is deleted unseen. 100 comes back holding 30, so the
    // trim takes 10 from the back: order 3, wrongly. The fill naming order 2
    // then takes order 1 (not judged: it rested out of view). The feed's
    // messages leave order 2 nothing, but we still hold 10 of it; order 3
    // was cut by 10. So those 10 go back to order 3, and its fill agrees.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,1,3,20,100,1\n"
        "1.3,1,4,10,101,1\n"
        "1.4,3,4,10,101,1\n"
        "1.5,4,2,10,100,1\n"
        "1.6,4,3,20,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,40\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,30\n"
        "9999999999,0,100,20\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.resync_trimmed, 10u);
    EXPECT_EQ(s.executions_after_resync, 1u);
    EXPECT_EQ(s.feed_size_corrected, 10u);
    EXPECT_EQ(s.executions_agreed, 1u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.rows_agreed, s.rows_scored);
}

namespace {
// One level. Orders 1, 2 and 3 (10, 10, 20) rest at 100; while 101 is best,
// order 1 is deleted and an order of 5 added at 100, both unseen. 100 comes
// back holding 35, so the trim takes 5 from the back: from order 3, wrongly.
// The fill naming order 2 takes order 1 (not judged). Order 2 now holds 10
// the feed leaves it none of, but order 3 was cut by only 5.
const std::string kSurplusMessages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,100,1\n"
        "1.2,1,3,20,100,1\n"
        "1.3,1,4,10,101,1\n"
        "1.4,3,4,10,101,1\n"
        "1.5,4,2,10,100,1\n"
        "1.6,4,3,20,100,1\n";
const std::string kSurplusBook =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,40\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,35\n"
        "9999999999,0,100,25\n"
        "9999999999,0,100,5\n";
} // namespace

TEST(LobsterWindow, SurplusBeyondWhatCutOrdersTakeGoesToTheBack) {
    // Order 3 gets its 5 back and the other 5 of order 2 goes to the back as
    // unknown liquidity (the unseen order). Left on order 2, at the front,
    // the next fill would take it ahead of order 3.
    const ReplayStats s = replay_strings(kSurplusMessages, kSurplusBook).stats;
    EXPECT_EQ(s.resync_trimmed, 5u);
    EXPECT_EQ(s.feed_size_corrected, 5u);
    EXPECT_EQ(s.executions_after_resync, 1u);
    EXPECT_EQ(s.executions_agreed, 1u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.inconsistent, 0u);
    EXPECT_EQ(s.rows_agreed, s.rows_scored);
}

TEST(LobsterWindow, CompleteFilesAreNeverRealigned) {
    // Read as a complete file (with repair), the same messages have nothing
    // to guess: whatever the rows show, sizes are never moved between orders.
    ReplayConfig config;
    config.complete = true;
    config.repair = true;
    EXPECT_EQ(replay_strings(kSurplusMessages, kSurplusBook, config).stats.feed_size_corrected, 0u);
}

TEST(LobsterWindow, OrderCancelledOutOfViewIsTrimmedFromTheBack) {
    // Two levels. B then C rest at 99; an order at 101 pushes 99 out of
    // view, C is cancelled unseen, 99 comes back holding 10.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,99,1\n"
        "1.2,1,3,10,99,1\n"
        "1.3,1,4,10,101,1\n"
        "1.4,3,4,10,101,1\n"
        "1.5,3,2,10,99,1\n";
    const std::string book =
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10,9999999999,0,99,10\n"
        "9999999999,0,100,10,9999999999,0,99,20\n"
        "9999999999,0,101,10,9999999999,0,100,10\n"
        "9999999999,0,100,10,9999999999,0,99,10\n"
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 5u);
    EXPECT_EQ(s.resync_trimmed, 10u);
    EXPECT_EQ(s.orders_trimmed, 1u); // C, the last in line
    EXPECT_EQ(s.resync_swapped, 0u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterWindow, WrongTrimIsRepairedWhenTheTrimmedOrderReappears) {
    // As above, but B was the one cancelled unseen. The trim took C; when
    // the feed deletes C, that comes off the back of the queue (B) instead.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,99,1\n"
        "1.2,1,3,10,99,1\n"
        "1.3,1,4,10,101,1\n"
        "1.4,3,4,10,101,1\n"
        "1.5,3,3,10,99,1\n";
    const std::string book =
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10,9999999999,0,99,10\n"
        "9999999999,0,100,10,9999999999,0,99,20\n"
        "9999999999,0,101,10,9999999999,0,100,10\n"
        "9999999999,0,100,10,9999999999,0,99,10\n"
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 5u);
    EXPECT_EQ(s.resync_swapped, 10u);
    EXPECT_EQ(s.stale, 0u);
    EXPECT_EQ(s.inconsistent, 0u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterWindow, DeleteOfAPartlyTrimmedOrderCountsWhatTheTrimTook) {
    // C loses 5 to a trim; the feed then deletes C at its full 10.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,99,1\n"
        "1.2,1,3,10,99,1\n"
        "1.3,1,4,10,101,1\n"
        "1.4,3,4,10,101,1\n"
        "1.5,3,3,10,99,1\n";
    const std::string book =
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10,9999999999,0,99,10\n"
        "9999999999,0,100,10,9999999999,0,99,20\n"
        "9999999999,0,101,10,9999999999,0,100,10\n"
        "9999999999,0,100,10,9999999999,0,99,15\n"
        "9999999999,0,100,10,9999999999,0,99,5\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.resync_trimmed, 5u);
    EXPECT_EQ(s.orders_trimmed, 0u);
    EXPECT_EQ(s.resync_swapped, 5u); // C was whole, so the 5 belonged to B
    EXPECT_EQ(s.inconsistent, 0u);
    EXPECT_EQ(s.rows_agreed, 5u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterWindow, SideNoLongerFullDropsEverythingBeyondIt) {
    // B rests at 99, goes out of view, is cancelled unseen. When the side
    // has fewer than N levels the row shows all of it, so B must go.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,99,1\n"
        "1.2,1,3,10,101,1\n"
        "1.3,3,3,10,101,1\n";
    const std::string book =
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n"
        "9999999999,0,100,10,9999999999,0,99,10\n"
        "9999999999,0,101,10,9999999999,0,100,10\n"
        "9999999999,0,100,10,9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 3u);
    EXPECT_EQ(s.orders_trimmed, 1u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterWindow, UnknownOrderPricedOutOfViewIsUnobservable) {
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,2,9,5,98,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.outside_known_depth, 1u);
    EXPECT_EQ(s.contradicted, 0u);
    EXPECT_FALSE(s.first_problem_line);
}

TEST(LobsterWindow, EnteringPriceThatWouldCrossIsNotAdded) {
    // Only once our book has diverged inside the view, so rows 2 and 3 are
    // wrong on purpose: they hide that A is gone and that ask Y rests at 96.
    // A bid at 97 entering view would then trade with Y, so nothing is added.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,3,1,10,100,1\n"
        "1.2,1,2,10,96,-1\n"
        "1.3,3,9,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n"
        "9999999999,0,97,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.resync_would_cross, 1u);
    EXPECT_EQ(s.resync_added, 0u);
    EXPECT_FALSE(fully_agreed(s));
}

TEST(LobsterWindow, EnteringPricesFoundBehindManyLevelsOfOurOwn) {
    // One level. Rows 2 and 3 are wrong on purpose, so our book holds two
    // better bids the row doesn't; the scan must still reach 99.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,103,1\n"
        "1.2,1,3,10,102,1\n"
        "1.3,3,1,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n"
        "9999999999,0,100,10\n"
        "9999999999,0,99,30\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.resync_added, 30u);
}

// The generated stream again, with every message LOBSTER would leave out
// left out (tools/gen_lobster_fixture.py --windowed). Each mechanism has to
// take part for every row to agree.
TEST(LobsterWindow, WindowedFixtureAgreesOnEveryRowAndExecution) {
    const ReplayReport r = replay_strings(read_file("synthetic_message_5_windowed.csv"),
                                          read_file("synthetic_orderbook_5_windowed.csv"));
    const ReplayStats& s = r.stats;
    EXPECT_EQ(s.messages, 2191u);
    EXPECT_EQ(s.rows_agreed, s.rows_scored);
    EXPECT_EQ(s.executions_agreed, 639u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.executions_after_resync, 0u);
    EXPECT_EQ(s.levels_resynced, 8u);
    EXPECT_EQ(s.resync_added, 996u);
    EXPECT_EQ(s.resync_trimmed, 60u);
    EXPECT_EQ(s.resync_swapped, 288u);
    EXPECT_EQ(s.resync_restored, 93u);
    EXPECT_TRUE(fully_agreed(s));
    EXPECT_EQ(r.hash, 0x226924e5571d68c1ULL);
}

TEST(LobsterWindow, CompleteFileNeedsNoResync) {
    const ReplayStats s = replay_handwritten().stats;
    EXPECT_EQ(s.levels_resynced, 0u);
    EXPECT_EQ(s.submits_requeued, 0u);
    const ReplayStats g =
        replay_strings(read_file("synthetic_message_5.csv"), read_file("synthetic_orderbook_5.csv")).stats;
    EXPECT_EQ(g.levels_resynced, 0u);
}

// ---- Sweeps and queue order --------------------------------------------

TEST(LobsterSweep, FillsOfOneSweepAgreeInAnyOrder) {
    // A then B rest at 200; one marketable order takes both, and LOBSTER
    // lists B's fill first.
    const std::string messages =
        "1.0,1,1,10,200,-1\n"
        "1.1,1,2,10,200,-1\n"
        "1.2,4,2,10,200,-1\n"
        "1.2,4,1,10,200,-1\n";
    const std::string book =
        "200,10,-9999999999,0\n"
        "200,20,-9999999999,0\n"
        "200,10,-9999999999,0\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_agreed, 2u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_EQ(s.rows_agreed, 3u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterSweep, FillsAtDifferentTimesAreJudgedOneByOne) {
    const std::string messages =
        "1.0,1,1,10,200,-1\n"
        "1.1,1,2,10,200,-1\n"
        "1.2,4,2,10,200,-1\n"
        "1.3,4,1,10,200,-1\n";
    const std::string book =
        "200,10,-9999999999,0\n"
        "200,20,-9999999999,0\n"
        "200,10,-9999999999,0\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.executions_wrong, 1u);
    EXPECT_EQ(s.first_wrong_fill_line, 3u);
    EXPECT_EQ(s.first_problem_line, 3u);
}

TEST(LobsterSweep, WrongSweepEndsTheTrustedPrefixAtItsFirstFill) {
    // The sweep names order 2 for more than it has; its rows still agree
    // on depth, but they no longer count as before any problem.
    const std::string messages =
        "1.0,1,1,10,200,-1\n"
        "1.1,1,2,10,200,-1\n"
        "1.2,4,2,15,200,-1\n"
        "1.2,4,1,5,200,-1\n";
    const std::string book =
        "200,10,-9999999999,0\n"
        "200,20,-9999999999,0\n"
        "200,5,-9999999999,0\n"
        "9999999999,0,-9999999999,0\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.rows_agreed, 3u);
    EXPECT_EQ(s.executions_wrong, 2u);
    EXPECT_EQ(s.first_problem_line, 3u);
    EXPECT_EQ(s.rows_agreed_before_divergence, 1u); // row 2 only
}

TEST(LobsterQueue, LowerReferenceNumberGoesAhead) {
    // Order 5 reaches the file after order 20 but was entered first.
    const std::string messages =
        "1.0,1,20,10,100,1\n"
        "1.1,1,5,10,100,1\n"
        "1.2,4,5,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,100,20\n"
        "9999999999,0,100,10\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.submits_requeued, 1u);
    EXPECT_EQ(s.executions_agreed, 1u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterQueue, AnonymousLiquidityBehindMovesBackToo) {
    // One level. Order 10 rests at 100 and goes out of view; when 100 comes
    // back, 5 unknown rest behind it. Order 8 was entered before order 10,
    // so it goes ahead of both, and the unknown 5 stay last.
    const std::string messages =
        "1.0,1,10,10,100,1\n"
        "1.1,1,20,10,101,1\n"
        "1.2,3,20,10,101,1\n"
        "1.3,1,8,10,100,1\n"
        "1.4,4,8,10,100,1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "9999999999,0,101,10\n"
        "9999999999,0,100,15\n"
        "9999999999,0,100,25\n"
        "9999999999,0,100,15\n";
    const ReplayStats s = replay_strings(messages, book).stats;
    EXPECT_EQ(s.submits_requeued, 1u);
    EXPECT_EQ(s.executions_agreed, 1u);
    EXPECT_EQ(s.executions_wrong, 0u);
    EXPECT_TRUE(fully_agreed(s));
}

TEST(LobsterRepair, RepairStopsOneDisagreementSpreading) {
    // Row 2 says the order at 100 holds 12, not 10. Without repair every
    // later row disagrees too; with it, only row 2.
    const std::string messages =
        "1.0,1,1,10,100,1\n"
        "1.1,1,2,10,102,-1\n"
        "1.2,1,3,10,101,-1\n"
        "1.3,3,3,10,101,-1\n";
    const std::string book =
        "9999999999,0,100,10\n"
        "102,10,100,12\n"
        "101,10,100,12\n"
        "102,10,100,12\n";
    ReplayConfig repair;
    repair.repair = true;
    const ReplayStats plain = replay_strings(messages, book).stats;
    const ReplayStats fixed = replay_strings(messages, book, repair).stats;
    EXPECT_EQ(plain.rows_agreed, 0u);
    EXPECT_EQ(fixed.rows_agreed, 2u); // rows 3 and 4
    EXPECT_EQ(fixed.rows_repaired, 1u);
    EXPECT_EQ(fixed.repair_added, 2u);
    EXPECT_EQ(fixed.first_divergent_line, 2u);
}

} // namespace
} // namespace fulcrum::lobster
