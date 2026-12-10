// Checks that OrderBook calls which allocate leave the book unchanged when
// an allocation throws std::bad_alloc.
//
// This file replaces the global operator new, so it builds into its own test
// executable: the counter below must not affect the other tests. Each case
// rebuilds the same book and fails the 0th, 1st, 2nd... allocation of the
// call under test until the call goes through, comparing the whole book
// before and after every failure.

#include "fulcrum/order_book.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace {

// Allocations still allowed before one throws; negative means never throw.
long long g_allocations_left = -1;
// Allocations attempted while armed, whether or not they were allowed.
long long g_armed_attempts = 0;

void arm(long long allowed) {
    g_armed_attempts = 0;
    g_allocations_left = allowed;
}
void disarm() { g_allocations_left = -1; }

// Disarms on every way out of a scope, so an unexpected exception can't
// leave later allocations failing while gtest reports it.
struct DisarmOnExit {
    ~DisarmOnExit() { disarm(); }
};

// Counts this allocation; false when it is the one that must fail.
bool allocation_allowed() {
    if (g_allocations_left >= 0) ++g_armed_attempts;
    if (g_allocations_left == 0) return false;
    if (g_allocations_left > 0) --g_allocations_left;
    return true;
}

} // namespace

// GCC inlines these replaced forms into new-expressions in this file and
// then sees free() on memory from `new`. That pairing is exactly what the
// replacement defines (every new below is malloc), so its
// -Wmismatched-new-delete warning is a false positive here.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

// Every non-aligned form is replaced, the nothrow ones included, so all of
// them allocate with malloc and free with free. A form left to the runtime
// (libstdc++ uses nothrow new for stable_sort's buffer) would otherwise be
// freed by the replaced delete, which ASan reports as a mismatch.

void* operator new(std::size_t size) {
    if (!allocation_allowed()) throw std::bad_alloc();
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (!allocation_allowed()) return nullptr;
    return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept { return ::operator new(size, tag); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }

namespace fulcrum {
namespace {

using OrderFields = std::tuple<OrderId, AccountId, Side, Price, Quantity, SequenceNumber>;

struct Snapshot {
    std::vector<OrderFields> bids; // in matching order: best price, then time
    std::vector<OrderFields> asks;
    // Levels as the book stores them, so an empty level left behind shows
    // up as (price, 0) even though for_each_order would skip it.
    std::vector<std::pair<Price, Quantity>> bid_levels;
    std::vector<std::pair<Price, Quantity>> ask_levels;
    std::size_t order_count = 0;
    std::vector<Quantity> open; // buy and sell open quantity of accounts 1..3

    bool operator==(const Snapshot&) const = default;
};

Snapshot snapshot(const OrderBook& book) {
    Snapshot s;
    auto collect = [](std::vector<OrderFields>& out) {
        return [&out](const Order& o) {
            out.emplace_back(o.id, o.account, o.side, o.price, o.quantity, o.seq);
            return true;
        };
    };
    book.for_each_order(Side::Buy, collect(s.bids));
    book.for_each_order(Side::Sell, collect(s.asks));
    s.bid_levels = book.bid_levels(1000);
    s.ask_levels = book.ask_levels(1000);
    s.order_count = book.order_count();
    for (AccountId account = 1; account <= 3; ++account) {
        s.open.push_back(book.open_quantity(account, Side::Buy));
        s.open.push_back(book.open_quantity(account, Side::Sell));
    }
    return s;
}

// Two accounts, two bid levels, one ask level. Account 3 has no orders.
std::unique_ptr<OrderBook> make_book() {
    auto book = std::make_unique<OrderBook>("TEST");
    book->add_order(1, 1, Side::Buy, 100, 10);
    book->add_order(2, 2, Side::Buy, 100, 20);
    book->add_order(3, 1, Side::Buy, 99, 5);   // alone at its level
    book->add_order(4, 2, Side::Sell, 105, 7); // alone on its side
    return book;
}

constexpr OrderId kBookIds[] = {1, 2, 3, 4};

// The sequence number the next added order gets. A failed call must not
// consume one.
SequenceNumber next_seq(OrderBook& book) {
    book.add_order(999, 3, Side::Sell, 200, 1);
    const SequenceNumber seq = book.get_order(999).seq;
    book.cancel_order(999);
    return seq;
}

void expect_strong_guarantee(const char* what, const std::function<void(OrderBook&)>& op) {
    const SequenceNumber expected_seq = [] {
        auto fresh = make_book();
        return next_seq(*fresh);
    }();

    int failures = 0;
    for (long long allowed = 0;; ++allowed) {
        ASSERT_LT(allowed, 100) << what << ": never succeeded";
        auto book = make_book();
        const Snapshot before = snapshot(*book);
        try {
            DisarmOnExit guard;
            arm(allowed);
            op(*book);
            break;
        } catch (const std::bad_alloc&) {
        }
        ++failures;
        EXPECT_EQ(snapshot(*book), before) << what << ", allocation " << allowed << " failed";
        EXPECT_EQ(next_seq(*book), expected_seq) << what << ", allocation " << allowed << " failed";

        // Cancel every original order, one at a time, next to an untouched
        // book: a list iterator left dangling in orders_ would be used here.
        auto control = make_book();
        for (OrderId id : kBookIds) {
            book->cancel_order(id);
            control->cancel_order(id);
            EXPECT_EQ(snapshot(*book), snapshot(*control))
                << what << ", allocation " << allowed << " failed, after cancelling " << id;
        }
    }
    // Every case below allocates, so at least one failure must have been tried.
    EXPECT_GT(failures, 0) << what;
}

TEST(OrderBookFaultInjection, AddOrder_NewLevelAndNewAccount) {
    expect_strong_guarantee("add at a new level for a new account",
                            [](OrderBook& b) { b.add_order(10, 3, Side::Buy, 98, 4); });
}

TEST(OrderBookFaultInjection, AddOrder_ExistingLevelAndAccount) {
    expect_strong_guarantee("add at an existing level",
                            [](OrderBook& b) { b.add_order(10, 1, Side::Buy, 100, 4); });
}

TEST(OrderBookFaultInjection, AddOrder_NewSide) {
    expect_strong_guarantee("add the first order on a side for an account",
                            [](OrderBook& b) { b.add_order(10, 1, Side::Sell, 106, 4); });
}

TEST(OrderBookFaultInjection, ModifyOrder_ToNewPrice) {
    expect_strong_guarantee("modify a lone order to a new price",
                            [](OrderBook& b) { b.modify_order(3, 97, 5); });
}

TEST(OrderBookFaultInjection, ModifyOrder_ToExistingPrice) {
    expect_strong_guarantee("modify to a price that already has orders",
                            [](OrderBook& b) { b.modify_order(3, 100, 5); });
}

TEST(OrderBookFaultInjection, ModifyOrder_QuantityUpSamePrice) {
    expect_strong_guarantee("increase a lone order's quantity",
                            [](OrderBook& b) { b.modify_order(4, 105, 9); });
}

TEST(OrderBookFaultInjection, ModifyOrder_QuantityUpSharedLevel) {
    expect_strong_guarantee("increase the front order's quantity at a shared level",
                            [](OrderBook& b) { b.modify_order(1, 100, 11); });
}

// A partial cancel (same price, smaller quantity) is what Venue::reduce
// uses. It changes the order in place, so it must not allocate at all:
// with every allocation failing it still succeeds and keeps priority, and
// it doesn't even try one (a path that caught bad_alloc and fell back
// would still be caught here).
TEST(OrderBookFaultInjection, ModifyOrder_QuantityDownNeverAllocates) {
    auto book = make_book();
    {
        DisarmOnExit guard;
        arm(0);
        book->modify_order(1, 100, 4);
    }
    EXPECT_EQ(g_armed_attempts, 0);
    const Snapshot s = snapshot(*book);
    ASSERT_EQ(s.bids.size(), 3u);
    EXPECT_EQ(std::get<0>(s.bids[0]), 1u); // still first in line
    EXPECT_EQ(std::get<4>(s.bids[0]), 4u);
    EXPECT_EQ(std::get<5>(s.bids[0]), 0u); // same sequence number
    EXPECT_EQ(book->open_quantity(1, Side::Buy), 9u);
}

// The successful paths still do the right thing: these modifies give up
// priority, so the order moves to the back of its new level.
TEST(OrderBookFaultInjection, ModifyOrder_SucceedsWithLostPriority) {
    auto book = make_book();
    book->modify_order(1, 100, 11);
    const Snapshot s = snapshot(*book);
    ASSERT_EQ(s.bids.size(), 3u);
    EXPECT_EQ(std::get<0>(s.bids[0]), 2u);
    EXPECT_EQ(std::get<0>(s.bids[1]), 1u);
    EXPECT_EQ(std::get<4>(s.bids[1]), 11u);
    EXPECT_EQ(std::get<5>(s.bids[1]), 4u); // after seqs 0..3 from make_book
    EXPECT_EQ(book->open_quantity(1, Side::Buy), 16u);

    book->modify_order(3, 101, 5);
    EXPECT_EQ(book->best_bid(), 101);
    EXPECT_EQ(book->orders_at(Side::Buy, 99).size(), 0u);
    EXPECT_EQ(book->get_order(3).seq, 5u);
}

} // namespace
} // namespace fulcrum
